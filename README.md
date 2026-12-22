# STM32F413 · FreeRTOS ECU Diagnostic Firmware

**English** | [한국어](README.ko.md)

Embedded firmware for detecting undervoltage (UV), overvoltage (OV), and overcurrent (OC) conditions on an MP5475 PMIC, converting them into diagnostic trouble codes (DTCs), and storing them in a 25LC256 EEPROM. An external diagnostic tester can read or clear stored DTCs over CAN.

This project builds on code supplied by the Comento career bootcamp. I migrated the tasks previously handled by the [main branch superloop](https://github.com/qwerasdfuiop/comento/tree/main) into two FreeRTOS tasks: fault detection and CAN request processing at a target period of 1 ms, and voltage monitoring and UART reporting at 5 ms.

> This README describes the [RTOS branch](https://github.com/qwerasdfuiop/comento/tree/RTOS). With the default setting `TEST_CASE=1`, CAN responses are captured in memory. To exercise actual CAN transmission and EEPROM recording on fault-state changes, set `TEST_CASE=0` in [TestCase.h](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Inc/TestCase.h) and rebuild.

## Project objective and engineering work

My goal was to develop the ability to interpret peripheral datasheets, implement device-control logic, and integrate it into diagnostic firmware. The following describes work developed and explored using the bootcamp-provided code as a starting point, rather than claiming authorship of the entire codebase.

| Engineering skill | Work |
| --- | --- |
| Datasheet-based driver development | Interpret MP5475 power and fault registers; work with 25LC256 SPI commands and memory access |
| RTOS firmware design | Migrate from a superloop to tasks with 1 ms and 5 ms target periods; use a mutex and DMA completion semaphores |
| CAN/UDS diagnostic processing | Configure CAN reception filtering, implement DTC reads with status masks, clearing, and negative responses |
| Software verification | Write white-box and black-box tests using simulated register values and expected CAN response bytes |

## Task and interrupt responsibilities

```mermaid
flowchart TD
    CAN["CAN1 receive interrupt"] -->|"Request payload and receive flag"| T1["Task_1ms"]
    PMIC["MP5475"] -->|"I2C1 DMA"| T1
    T1 -->|"Record and clear faults"| D["DTC array"]
    D <-->|"SPI1 DMA"| E["25LC256 EEPROM"]
    T1 -->|"Diagnostic response 0x6A8"| Tester["CAN diagnostic tester"]
    A["ADC1 channel 2"] --> T5["Task_5ms"]
    T5 -->|"Update PG_volt"| T1
    D -->|"Inspect status"| T5
    T5 --> U["UART4 status output"]
```

[main.c](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/main.c) creates the tasks and synchronization objects using CMSIS-RTOS2. Both tasks use `vTaskDelayUntil()` to schedule their next execution.

| Task | Target period | Priority | Work per iteration |
| --- | --- | --- | --- |
| `Task_1ms` | 1 ms | AboveNormal | Check PMIC faults → update DTCs → process received CAN request |
| `Task_5ms` | 5 ms | Normal | Check voltage using ADC → update `PG_volt` → report DTC status over UART |

- **Shared-data protection:** both tasks acquire `CommMutex` before accessing `PG_volt` and `dtclst`. If mutex acquisition fails within the configured 1 ms or 5 ms wait, the task skips that iteration's processing.
- **DMA completion synchronization:** a task requesting an I2C1 memory read or SPI1 transfer waits on a binary semaphore. HAL completion callbacks release `i2cDone` or `spiDone`, respectively.
- **Separation of reception and diagnostic processing:** the CAN FIFO0 receive callback copies the request into `data.raw` and sets `can_rx_flag`. `Task_1ms` checks the flag and calls `Process_CAN_Response()` to interpret the request.

## From fault detection to persistent storage

### 1. Reading power status and fault bits

At startup, `Check_Power_On()` waits until the 12-bit ADC reading exceeds `1117`. `Task_5ms` subsequently updates `PG_volt` using the same threshold. This variable represents a voltage condition inferred from the ADC, while the MP5475 internal `pwr_good` bit is checked independently over I2C.

In normal mode, [PMIC_Read_Fault()](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/PMIC.c) reads the following [MP5475 registers](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Inc/PMIC.h) in sequence when `PG_volt == 1`:

| Address | Fields read | Use in firmware |
| --- | --- | --- |
| `0x05` | `fsm_state`, `pwr_good` | Read detailed faults only when `fsm_state == 1` and `pwr_good == 0` |
| `0x06` | `buckx_filter` | Exclude BUCK channels whose filter bit is set |
| `0x07` | `buckx_uv`, `buckx_ov` | Inspect channel-specific undervoltage and overvoltage bits |
| `0x08` | `buckx_oc` | Inspect channel-specific overcurrent bits |

### 2. Retaining fault status and writing EEPROM

[DTCProcessFault()](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/DTC.c) groups the remaining fault bits by type and sets the `confirmedDTC` status bit (`0x08`). Even when several BUCK channels have the same fault type, the firmware manages them as a single DTC entry.

| Fault | DTC code | Array index |
| --- | --- | --- |
| Undervoltage (UV) | `05 62 16` | `UVinDTC` |
| Overvoltage (OV) | `05 63 17` | `OVinDTC` |
| Overcurrent (OC) | `31 01 19` | `OCinDTC` |

Recorded DTC status is retained even after the original fault bits clear. The [EEPROM driver](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/EEPROM.c) is used at three points:

- **Task startup:** read the DTC array with `EEPROM_ReadDTC()`, then configure the BUCK A reference voltage with `PMIC_Vref_Change()`.
- **Fault evaluation:** compare current DTC status against `prev_dtclst`; write the entire array only when a status changes. This avoids repeated writes on every iteration for a persistent fault.
- **Clear request:** set the selected or all DTC status values to zero and call `EEPROM_WriteDTC()`. If the original fault remains, a subsequent evaluation may record it again.

## CAN diagnostic requests and responses

CAN1 uses a 32-bit ID-mask filter to direct standard data frames with ID `0x6A0` to FIFO0. The receive callback and diagnostic-processing task are separate so the interrupt handler does not construct the diagnostic response itself.

[OBD2UDS.c](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/OBD2UDS.c) implements selected UDS functionality: ReadDTCInformation (`0x19`) and ClearDiagnosticInformation (`0x14`). The request ID is `0x6A0` and the response ID is `0x6A8`. The examples below show the eight CAN data bytes in hexadecimal.

| Scenario | Request data | Expected response data |
| --- | --- | --- |
| Read undervoltage DTC | `03 19 02 FF 00 00 00 00` | `07 59 02 08 05 62 16 08` |
| No matching DTC | `03 19 02 FF 00 00 00 00` | `03 59 02 08 00 00 00 00` |
| Unsupported subfunction | `03 19 FF 01 00 00 00 00` | `03 7F 19 12 00 00 00 00` |
| Clear undervoltage DTC | `04 14 05 62 16 00 00 00` | `01 54 00 00 00 00 00 00` |
| Clear all DTCs | `04 14 FF FF FF 00 00 00` | `01 54 00 00 00 00 00 00` |

In the first response, `59 02` indicates a successful read, the first `08` is the status availability mask, `05 62 16` is the undervoltage DTC, and the final `08` is that DTC's status.

If multiple entries match, the firmware returns only the first in UV → OV → OC order. ISO-TP segmented transport and multi-DTC responses are outside the implementation scope. General negative-response handling for unsupported service IDs is also incomplete. This is a partial implementation, not a complete or conformance-tested UDS/ISO-TP stack.

## Build and test

Development environment: STM32F413ZHT3, C, STM32 HAL, FreeRTOS, CMSIS-RTOS2, STM32CubeIDE.

```bash
git clone --branch RTOS https://github.com/qwerasdfuiop/comento.git
cd comento/RTOS_DTC_Comento
```

1. In STM32CubeIDE, import `RTOS_DTC_Comento` through **Existing Projects into Workspace**. See the [CubeMX project](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/RTOS_DTC_Comento.ioc) for pin and peripheral configuration.
2. Select the operating mode in [TestCase.h](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Inc/TestCase.h), build the firmware, and flash the board.
3. Connect UART4 at **115200 bps, 8N1**. The startup ADC voltage check must pass before tests can begin, including in test mode.

With `TEST_CASE=1`, [TestCase_RunAll()](https://github.com/qwerasdfuiop/comento/blob/RTOS/RTOS_DTC_Comento/Core/Src/TestCase.c) runs the following four cases before the scheduler starts and reports each result as `PASS` or `FAIL` over UART. The scheduler starts after the test suite completes.

| Test | Verification |
| --- | --- |
| WB-01 | Decode UV, OV and OC bits from simulated register values |
| WB-02 | Check DTC codes and status bits for each fault type |
| BB-01 | Compare the undervoltage DTC read response against the expected eight-byte array |
| BB-02 | Compare the negative response for an unsupported subfunction against the expected eight-byte array |

For example, WB-01 sets the voltage register buffer to `0x01` and the current register buffer to `0x10`, then checks UV=0, OV=1 and OC=1. BB-01 and BB-02 capture the response buffer rather than transmitting it on the physical CAN bus and use `memcmp()` against the expected eight bytes.

The repository contains the automated test code and UART reporting logic. Actual hardware PASS logs are not included in this README.

## Further verification and limitations

- **Scheduling:** both tasks may hold the mutex while waiting for DMA completion or transmitting UART data synchronously. Actual task periods, mutex wait times and skipped iterations need to be measured.
- **Consecutive CAN messages:** a single receive buffer and flag are used, so a new request may overwrite the previous one before the task processes it.
- **Storage reliability:** EEPROM internal write completion after SPI DMA completion and DTC restoration after power cycling need to be verified. DMA start failure and semaphore timeout handling need improvement. Test mode does not isolate every hardware access: a clear request can still invoke the EEPROM write function.

The frame examples in this README are expected values derived from the source code. Physical CAN communication and board-level test results require separate verification.

## References

- STMicroelectronics STM32F413xG/H datasheet and RM0430 reference manual
- Monolithic Power Systems MP5475 datasheet
- Microchip 25LC256 datasheet
- ISO 14229-1:2013 Unified Diagnostic Services

The supplied educational code, manufacturer code and reference documents remain subject to their respective copyright holders' distribution terms.
