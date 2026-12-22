# STM32F413 기반 FreeRTOS ECU 고장 진단 펌웨어

[English](README.md) | **한국어**

MP5475의 저전압·과전압·과전류 정보를 고장 코드(DTC)로 변환하고, 25LC256 EEPROM에 이력을 저장합니다. 외부 진단기는 CAN으로 저장된 고장을 조회하거나 삭제할 수 있습니다.

코멘토 직무부트캠프 제공 코드를 바탕으로 [main의 Super Loop](https://github.com/qwerasdfuiop/comento/tree/main)에서 처리하던 작업을 **FreeRTOS 태스크 두 개로 분리**했습니다. 고장 판정과 CAN 요청 처리는 1 ms, 전압 확인과 UART 출력은 5 ms를 목표로 구성했습니다.

> 이 문서는 [RTOS 브랜치](https://github.com/qwerasdfuiop/comento/tree/RTOS)를 기준으로 합니다. 기본 설정인 `TEST_CASE=1`에서는 CAN 응답을 메모리에 저장합니다. 실제 CAN 송신과 고장 상태 변화에 따른 EEPROM 기록을 확인하려면 [TestCase.h](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Inc/TestCase.h)에서 `TEST_CASE`를 `0`으로 변경한 뒤 다시 빌드하세요.

## 프로젝트 목표 및 개발 역량

코멘토 직무부트캠프 교육 제공 코드를 출발점으로, 주변장치 데이터시트를 읽고 필요한 제어 로직을 구성하며 이를 진단 펌웨어와 통합하는 역량을 기르는 것을 목표로 했습니다. 아래 내용은 교육 제공 코드와 이를 바탕으로 수행한 개발·검증 활동을 포함합니다.

| 핵심 역량 | 수행 내용 |
| --- | --- |
| 데이터시트 기반 드라이버 개발 | MP5475 전원·고장 레지스터 해석, 25LC256 SPI 명령 및 메모리 접근 로직 구성 |
| RTOS 펌웨어 설계 | 슈퍼루프에서 1 ms / 5 ms 목표 주기의 태스크로 분리, 뮤텍스 및 DMA 완료 세마포어 적용 |
| CAN/UDS 진단 기능 구현 | CAN 수신 필터, DTC 상태 마스크 기반 조회, DTC 삭제 및 부정 응답 처리 |
| 소프트웨어 검증 | 가상 레지스터 입력과 예상 CAN 응답 바이트 배열을 이용한 White-box / Black-box 테스트 코드 작성 |

## 태스크와 인터럽트의 역할

```mermaid
flowchart TD
    CAN["CAN1 수신 인터럽트"] -->|"요청 데이터와 수신 플래그"| T1["Task_1ms"]
    PMIC["MP5475"] -->|"I2C1 DMA"| T1
    T1 -->|"고장 기록 및 삭제"| D["DTC 배열"]
    D <-->|"SPI1 DMA"| E["25LC256 EEPROM"]
    T1 -->|"진단 응답 0x6A8"| Tester["CAN 진단기"]
    A["ADC1 채널 2"] --> T5["Task_5ms"]
    T5 -->|"PG_volt 갱신"| T1
    D -->|"상태 확인"| T5
    T5 --> U["UART4 상태 출력"]
```

[main.c](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/main.c)에서 CMSIS-RTOS2로 태스크와 동기화 객체를 생성합니다. 두 태스크는 `vTaskDelayUntil()`로 다음 실행 시점을 정합니다.

| 태스크 | 목표 주기 | 우선순위 | 한 주기에 수행하는 작업 |
| --- | --- | --- | --- |
| `Task_1ms` | 1 ms | AboveNormal | PMIC 고장 확인 → DTC 갱신 → 수신한 CAN 요청 처리 |
| `Task_5ms` | 5 ms | Normal | ADC로 전압 확인 → `PG_volt` 갱신 → DTC 상태에 따라 UART 메시지 출력 |

- **공유 데이터 보호** — 두 태스크는 `CommMutex`를 획득한 뒤 `PG_volt`와 `dtclst`에 접근합니다. 각각 1 ms, 5 ms 안에 획득하지 못하면 해당 주기의 처리를 건너뜁니다.
- **DMA 완료 대기** — I2C1 메모리 읽기와 SPI1 송수신을 시작한 태스크는 이진 세마포어를 기다립니다. HAL 완료 콜백이 각각 `i2cDone`, `spiDone`을 반환합니다.
- **CAN 수신과 진단 처리 분리** — FIFO0 수신 콜백은 프레임을 `data.raw`에 복사하고 `can_rx_flag`를 설정합니다. `Task_1ms`가 플래그를 확인한 뒤 `Process_CAN_Response()`에서 요청을 해석합니다.

## 고장 감지부터 이력 저장까지

### 1. 전원 상태와 고장 비트 확인

부팅 시 `Check_Power_On()`은 12비트 ADC 값이 `1117`을 넘을 때까지 기다립니다. 이후 `Task_5ms`가 같은 기준으로 `PG_volt`를 갱신합니다. 이 값은 ADC로 판단한 전압 상태이며, MP5475 내부의 `pwr_good` 비트는 I2C로 별도 확인합니다.

일반 모드에서 [PMIC_Read_Fault()](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/PMIC.c)는 `PG_volt == 1`일 때 다음 순서로 [MP5475 레지스터](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Inc/PMIC.h)를 읽습니다.

| 주소 | 읽는 값 | 코드에서의 사용 |
| --- | --- | --- |
| `0x05` | `fsm_state`, `pwr_good` | `fsm_state == 1`이고 `pwr_good == 0`일 때만 상세 고장 조회 |
| `0x06` | `buckx_filter` | 필터 비트가 1인 BUCK을 고장 판정에서 제외 |
| `0x07` | `buckx_uv`, `buckx_ov` | 채널별 저전압·과전압 비트 확인 |
| `0x08` | `buckx_oc` | 채널별 과전류 비트 확인 |

### 2. 고장 상태 유지와 EEPROM 기록

[DTCProcessFault()](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/DTC.c)는 필터링 후 남은 고장 비트를 종류별로 묶어 `confirmedDTC` 비트(`0x08`)를 설정합니다. 여러 BUCK에서 같은 종류의 고장이 발생해도 DTC 한 항목으로 관리합니다.

| 고장 | DTC 코드 | 배열 인덱스 |
| --- | --- | --- |
| 저전압(UV) | `05 62 16` | `UVinDTC` |
| 과전압(OV) | `05 63 17` | `OVinDTC` |
| 과전류(OC) | `31 01 19` | `OCinDTC` |

고장 비트가 사라져도 기록한 DTC 상태는 유지됩니다. [EEPROM 드라이버](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/EEPROM.c)는 다음 세 시점에 사용됩니다.

- **태스크 시작 시** `EEPROM_ReadDTC()`로 DTC 배열을 읽고, 이어서 `PMIC_Vref_Change()`로 BUCK A의 기준 전압을 설정합니다.
- **고장 판정 시** 현재 상태를 `prev_dtclst`와 비교해 달라진 항목이 있을 때만 배열 전체를 기록합니다. 같은 고장이 지속될 때 매 주기 쓰는 일을 줄입니다.
- **삭제 요청 시** 지정한 항목 또는 전체의 상태를 0으로 바꾸고 `EEPROM_WriteDTC()`를 호출합니다. 고장 조건이 지속되면 다음 판정에서 다시 기록될 수 있습니다.

## CAN 진단 요청과 응답

CAN1은 표준 ID `0x6A0`의 데이터 프레임을 FIFO0로 전달하도록 32비트 ID 마스크 필터를 설정합니다. 수신 콜백과 요청 처리 태스크를 분리해 수신 인터럽트에서 진단 응답을 직접 생성하지 않도록 구성했습니다.

[OBD2UDS.c](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/OBD2UDS.c)에서 UDS의 고장 조회(`0x19`)와 삭제(`0x14`) 기능을 구현했습니다. 요청 ID는 `0x6A0`, 응답 ID는 `0x6A8`이며, 아래 값은 표준 CAN 데이터 프레임의 8바이트를 16진수로 표시한 예시입니다.

| 시나리오 | 요청 데이터 | 예상 응답 데이터 |
| --- | --- | --- |
| 저전압 DTC 조회 | `03 19 02 FF 00 00 00 00` | `07 59 02 08 05 62 16 08` |
| 조건에 맞는 DTC 없음 | `03 19 02 FF 00 00 00 00` | `03 59 02 08 00 00 00 00` |
| 미지원 하위 기능 | `03 19 FF 01 00 00 00 00` | `03 7F 19 12 00 00 00 00` |
| 저전압 DTC 삭제 | `04 14 05 62 16 00 00 00` | `01 54 00 00 00 00 00 00` |
| 전체 DTC 삭제 | `04 14 FF FF FF 00 00 00` | `01 54 00 00 00 00 00 00` |

첫 번째 응답에서 `59 02`는 조회 성공, 첫 번째 `08`은 지원 상태 마스크, `05 62 16`은 저전압 코드, 마지막 `08`은 해당 고장의 상태입니다. 여러 항목이 일치하면 **저전압 → 과전압 → 과전류** 순으로 첫 항목만 반환합니다. ISO-TP 분할 전송과 다중 DTC 응답은 구현 범위에서 제외했습니다. 지원하지 않는 전체 서비스 ID에 대한 일반적인 부정 응답 처리도 완성된 상태가 아닙니다. 따라서 완전한 UDS/ISO-TP 구현 또는 표준 적합성 검증으로 표현하지 않습니다.

## 빌드와 테스트

개발 환경은 STM32F413ZHT3, C, STM32 HAL, FreeRTOS, CMSIS-RTOS2, STM32CubeIDE입니다.

```bash
git clone --branch RTOS https://github.com/qwerasdfuiop/comento.git
cd comento/RTOS_DTC_Comento
```

1. STM32CubeIDE에서 **Existing Projects into Workspace**로 `RTOS_DTC_Comento`를 가져옵니다. 핀과 주변장치 설정은 [CubeMX 프로젝트](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/RTOS_DTC_Comento.ioc)에서 확인할 수 있습니다.
2. [TestCase.h](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Inc/TestCase.h)에서 실행 모드를 선택하고 빌드한 뒤 보드에 다운로드합니다.
3. UART4를 **115200 bps, 8N1**로 연결합니다. 테스트 모드에서도 ADC 전압 확인을 통과해야 테스트가 시작됩니다.

`TEST_CASE=1`이면 스케줄러 시작 전에 [TestCase_RunAll()](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/TestCase.c)이 아래 네 항목의 `PASS` 또는 `FAIL`을 UART로 출력합니다. 테스트가 끝나면 스케줄러가 시작됩니다.

| 테스트 | 확인 내용 |
| --- | --- |
| WB-01 | 가상 레지스터 값에서 UV·OV·OC 비트 해석 |
| WB-02 | 고장 종류별 DTC 코드와 상태 비트 확인 |
| BB-01 | 저전압 고장 조회 응답을 예상 바이트 배열과 비교 |
| BB-02 | 미지원 하위 기능에 대한 부정 응답을 예상 바이트 배열과 비교 |

예를 들어 WB-01은 전압 레지스터 버퍼에 `0x01`, 전류 레지스터 버퍼에 `0x10`을 입력하여 UV=0, OV=1, OC=1인지 확인합니다. BB-01 및 BB-02는 실제 CAN 송신 대신 응답 버퍼를 사용하여 8바이트 예상값과 `memcmp()`로 비교합니다. 결과를 UART로 출력하는 테스트 코드이며, 이 문서에서는 실제 보드에서의 PASS 결과를 별도로 제시하지 않습니다.

## 추가 검증 항목

- **주기 준수** — 두 태스크가 뮤텍스를 보유한 채 DMA 완료를 기다리거나 UART를 동기 송신합니다. 실제 실행 주기와 뮤텍스 대기 시간, 처리 누락 횟수는 계측이 필요합니다.
- **연속 CAN 수신** — 단일 버퍼와 플래그를 사용하므로 태스크가 처리하기 전에 다음 요청이 도착하면 이전 요청이 덮어써질 수 있습니다.
- **저장 신뢰성** — SPI DMA 완료 후 EEPROM 내부 쓰기 완료 여부와 전원 재인가 후 복원 결과를 확인해야 합니다. DMA 시작 실패와 세마포어 타임아웃 처리도 보완할 부분입니다. 테스트 모드가 모든 하드웨어 접근을 차단하는 것은 아니며, 삭제 요청은 테스트 모드에서도 EEPROM 쓰기 함수를 호출할 수 있습니다.

이 문서의 프레임 예시는 소스 코드에서 도출한 예상값입니다. 실제 CAN 버스에서의 송수신 결과와 보드 시험 결과는 별도 검증이 필요합니다.

## 참고 자료

- STMicroelectronics STM32F413xG/H 데이터시트 및 RM0430 참조 매뉴얼
- Monolithic Power Systems MP5475 데이터시트
- Microchip 25LC256 데이터시트
- ISO 14229-1:2013 Unified Diagnostic Services

교육 제공 코드, 제조사 코드와 참고 문서에는 각 저작권자의 배포 조건이 적용됩니다.
