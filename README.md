# STM32F413 기반 ECU 진단 및 DTC 관리 펌웨어

STM32F413ZH에서 **PMIC 고장 상태 읽기 → DTC 생성·저장 → CAN 진단 요청 응답** 흐름을 구현한 개인 임베디드 펌웨어 학습 프로젝트입니다. 코멘토 직무부트캠프의 제공 코드를 출발점으로, 데이터시트에 근거한 IC 통신 로직과 진단 처리 코드를 작성하고 Super Loop에서 FreeRTOS 기반 태스크 구조로 확장했습니다.

> **구현 범위:** 차량 ECU의 일부 진단 기능을 모사한 교육용 프로토타입입니다. 양산 ECU 소프트웨어나 완전한 UDS/ISO-TP 스택은 아닙니다. 아래 내용은 브랜치별 소스 코드 기준이며, 실제 하드웨어 시험 완료를 의미하지 않습니다.

## 기술 구성

| 구분 | 사용 기술 및 부품 |
| --- | --- |
| MCU | STM32F413ZH (Arm Cortex-M4) |
| 언어 / 개발 환경 | C, STM32CubeIDE, STM32CubeMX, STM32 HAL |
| RTOS | FreeRTOS, CMSIS-RTOS2 (`RTOS`, `bts7008` 브랜치) |
| 인터페이스 | I2C, SPI, CAN (bxCAN), UART, ADC, DMA, GPIO |
| 전원 관리 | MP5475 Quad-Buck PMIC (I2C) |
| 비휘발성 저장 | 25LC256 EEPROM (SPI) |
| 차량 통신 | TJA1051 CAN 트랜시버 (회로용 부품) |
| 추가 실습 | BTS7008-2EPA 스마트 하이사이드 스위치 (`bts7008` 브랜치) |

## 시스템 개요

```mermaid
flowchart LR
    P[MP5475 PMIC] -->|I2C Fault / Power Status| M[STM32F413ZH]
    M -->|Fault 판정| D[DTC 상태 관리]
    D <-->|SPI 읽기·쓰기| E[25LC256 EEPROM]
    C[진단 요청 CAN 0x6A0] -->|RX FIFO0 인터럽트| M
    M -->|CAN 응답 0x6A8| R[진단 클라이언트]
    M -->|UART| U[상태 메시지]
```

위 그림은 프로젝트의 논리적 데이터 흐름입니다. `main`은 Super Loop로 처리하며, `RTOS` 브랜치는 업무를 1ms/5ms 태스크에 분리합니다.

## 핵심 구현

### 1. MP5475 제어 및 Fault 해석 — I2C

- `PMIC_Vref_Change()`에서 VREF 상위/하위 레지스터를 읽고 수정하는 방식으로 설정값 변경
- `PMIC_Read_Fault()`에서 전압 Fault(`0x07`), 전류 Fault(`0x08`) 레지스터를 I2C DMA 방식으로 읽기
- `PMIC_Read_Power_Status()`에서 전원 상태(`0x05`) 레지스터를 조회하는 로직 구성
- 읽은 비트 필드에서 UV(저전압), OV(과전압), OC(과전류) 상태를 판별하여 DTC 처리에 전달
- `main` 브랜치의 DMA 완료 대기는 콜백이 갱신하는 플래그를 폴링하는 방식이며, `RTOS` 브랜치는 DMA 완료 세마포어를 사용

### 2. DTC 처리 및 25LC256 기록 — SPI

- `DTCProcessFault()`에서 PMIC Fault 비트를 DTC 상태로 변환
- 코드에 정의된 고장 항목: UV `0x056216`, OV `0x056317`, OC `0x310119`
- 각 항목의 상태 비트 `0x08` (`confirmedDTC`)를 세트하는 로직 구현
- SPI EEPROM에 DTC 배열을 저장하고 시작 시 읽어 복원하도록 구성
- EEPROM 쓰기 전에 `WREN(0x06)`을 전송하고, `WRITE(0x02)` / `READ(0x03)` 명령 사용
- `0x14` DTC 삭제 요청을 처리하면 RAM의 DTC 상태를 갱신하고 EEPROM에도 쓰기 요청

### 3. CAN 진단 서비스 일부 — UDS

CAN1 RX FIFO0 인터럽트 콜백에서 8바이트 요청을 수신한 뒤, 메인 흐름 또는 태스크에서 `Process_CAN_Response()`를 호출합니다.

| 항목 | 구현 내용 |
| --- | --- |
| 요청 CAN ID | `0x6A0` (11-bit standard ID) |
| 응답 CAN ID | `0x6A8` (11-bit standard ID) |
| `0x19 / 0x02` | DTC 상태 마스크에 맞는 DTC 조회 (`0x59 0x02 ...` 응답) |
| `0x19` 미지원 Sub-function | `0x7F 0x19 0x12` 부정 응답 |
| `0x14` | 전체(`0xFFFFFF`) 또는 코드가 일치하는 DTC 상태를 삭제하고 EEPROM 반영; `0x54` 응답 |

**현재 구현 제약:** `0x19/0x02`는 조건에 맞는 DTC를 최대 **한 개만** 응답에 담습니다(`if`/`else if` 구조). 단일 CAN 데이터 프레임을 직접 구성하며, ISO-TP 분할 전송·재조립, 다중 DTC 응답, UDS 전 서비스 및 표준 전반의 예외 처리까지 구현한 것은 아닙니다. `0x14` 역시 학습용 단순화 로직입니다.

### 4. FreeRTOS 태스크 분리 — `RTOS` 브랜치

| 태스크 | 설정 주기 | 주요 역할 |
| --- | --- | --- |
| `StartTask_1ms` (`Task_1ms`) | 1ms | PMIC Fault 읽기, DTC 처리, CAN 진단 요청 처리 |
| `StartTask_5ms` (`Task_5ms`) | 5ms | ADC로 전압 기준 조건 확인, DTC 상태에 따른 UART 메시지 출력 |

- `vTaskDelayUntil()` 기반 주기 실행 및 `CommMutex`를 이용한 공유 처리 구간 보호
- I2C/SPI DMA 완료 시 콜백에서 세마포어를 반환하고 태스크에서 대기
- CAN 수신 콜백이 플래그를 설정하고 태스크가 진단 요청을 처리하도록 ISR과 업무 로직 분리
- `Task_5ms`의 ADC 판정은 기준값 초과 시 `PG_volt`를 세트하는 로직입니다. **ADC 저전압·과전압을 직접 DTC로 생성하는 기능은 이 브랜치의 해당 태스크에 없습니다.**

> 1ms/5ms는 코드에 **설정한 목표 주기**입니다. 실제 WCET, 지터, 마감시간 충족을 측정하여 검증한 수치는 제공되지 않았습니다.

### 5. BTS7008-2EPA 추가 실습 — `bts7008` 브랜치

- GPIO를 통해 Channel 0 출력, 진단 채널 선택(`DSEL`) 및 진단 활성화(`DEN`) 제어
- ADC 측정값을 진단 신호 전압·전류로 환산해 임계값과 비교하는 `BTS7008_CheckFault()` 작성
- 고장 감지 시 DTC를 갱신하고 EEPROM 기록 및 `BTS7008_SetOutput(0)`으로 출력 차단 시도
- 별도 실습 브랜치로 관리되며, 전기적 조건 및 하드웨어 동작 결과는 추가 확인 필요

## 테스트 코드

`main` 브랜치의 `TestCase.c`에는 다음 네 가지 검증 함수가 있습니다.

| 구분 | 함수 | 검사 대상 |
| --- | --- | --- |
| White Box | `WB_TC01_FaultBitDecode()` | 가상 PMIC 레지스터 값의 비트 필드 해석 |
| White Box | `WB_TC02_FaultToDTC()` | Fault 값에서 DTC 코드·상태로의 변환 |
| Black Box | `BB_TC01_ReadDtcResponse()` | `0x19/0x02` 요청에 대한 8바이트 응답 버퍼 |
| Black Box | `BB_TC02_UnsupportedSubFunction()` | 미지원 Sub-function의 `0x7F 0x19 0x12` 응답 |

`Core/Inc/TestCase.h`의 `TEST_CASE`를 `1`로 변경하면 `TestCase_RunAll()`을 실행하고 UART에 `PASS`/`FAIL`을 출력하도록 작성했습니다. 기본값은 **`0`(테스트 비활성화)** 입니다. 테스트 함수가 소스에 포함된 것과 실제 환경에서 모든 항목이 통과한 것은 구분해야 합니다.

## 브랜치 안내

| 브랜치 | 주요 차이 |
| --- | --- |
| [`main`](https://github.com/qwerasdfuiop/comento/tree/main) | Super Loop, PMIC / EEPROM / DTC / CAN 진단 및 테스트 코드 |
| [`RTOS`](https://github.com/qwerasdfuiop/comento/tree/RTOS) | FreeRTOS 1ms·5ms 태스크, Mutex, DMA 완료 Semaphore |
| [`bts7008`](https://github.com/qwerasdfuiop/comento/tree/bts7008) | RTOS 버전을 바탕으로 BTS7008 출력·진단 코드 실습 |

README가 위치하는 기본 브랜치는 `main`입니다. RTOS 기능은 `main`의 실행 코드가 아니라 별도 브랜치에서 확인할 수 있습니다.

## 주요 코드 위치

```text
RTOS_DTC_Comento/
├── Core/
│   ├── Inc/
│   │   ├── PMIC.h, EEPROM.h, DTC.h
│   │   ├── OBD2UDS.h, TestCase.h
│   │   └── ...
│   └── Src/
│       ├── main.c          # 초기화, Super Loop 또는 RTOS 태스크 (브랜치별 상이)
│       ├── PMIC.c          # I2C PMIC 설정 / Fault·전원 상태 읽기
│       ├── EEPROM.c        # SPI EEPROM 읽기·쓰기
│       ├── DTC.c           # Fault → DTC 상태 변환
│       ├── OBD2UDS.c       # CAN 진단 요청·응답
│       └── TestCase.c      # White / Black Box 시나리오
├── RTOS_DTC_Comento.ioc
└── ...
```

`RTOS` 브랜치는 RTOS 관련 코드가, `bts7008` 브랜치는 `BTS7008.c/.h`가 추가됩니다. 저장소에는 제공 예제인 `Sample_Code/`와 참고 데이터시트도 있습니다.

## 빌드 및 코드 확인

```bash
git clone https://github.com/qwerasdfuiop/comento.git
cd comento

# FreeRTOS 구현을 볼 경우
git switch RTOS

# BTS7008 실습을 볼 경우
git switch bts7008
```

STM32CubeIDE에서 `RTOS_DTC_Comento`를 **Existing Projects into Workspace**로 가져와 프로젝트를 빌드합니다. MCU 설정은 `RTOS_DTC_Comento.ioc`에서 확인할 수 있습니다. 주변 IC, 전원, CAN 버스 및 디버깅 환경이 구성되지 않은 상태에서는 빌드와 실제 동작 검증이 동일하지 않습니다.

## 남은 검증 및 개선 사항

- **DMA 오류·타임아웃:** `main`의 플래그 폴링에는 HAL 호출 실패 시 무기한 대기 가능성이 있어 반환값 및 복구 로직 보강 필요
- **EEPROM 쓰기 완료:** 25LC256의 내부 쓰기 사이클을 고려한 WIP 상태 확인, 페이지 경계 및 데이터 무결성 검증 필요
- **CAN 수신 큐:** 단일 전역 버퍼/플래그 방식은 연속 프레임 수신 시 덮어쓰기 가능성이 있어 큐 도입 검토
- **UDS 규격 완성도:** DLC·요청 형식 검증, NRC, 여러 DTC 응답, ISO-TP 도입 필요
- **RTOS 정량 계측:** 태스크 실행 시간, 블로킹 시간, 주기·지터 및 데드라인 확인 필요
- **하드웨어 검증:** PMIC Fault 주입, EEPROM 전원 재인가, CAN 진단 프레임, BTS7008 ADC·출력 차단에 대한 계측 로그 확보 필요

## 참고 자료 및 출처

- STMicroelectronics: STM32F413xG/H Datasheet, RM0430 Reference Manual
- Monolithic Power Systems: MP5475 Datasheet
- Microchip: 25LC256 Datasheet
- NXP: TJA1051 Datasheet
- Infineon: BTS7008-2EPA Datasheet
- ISO 14229-1:2013 — Unified Diagnostic Services

이 저장소는 코멘토 교육 제공 코드를 기반으로 확장한 **개인 학습 프로젝트**입니다. 제조사 코드·데이터시트 및 표준 문서에는 해당 저작권자와 라이선스의 배포 조건이 적용됩니다.
