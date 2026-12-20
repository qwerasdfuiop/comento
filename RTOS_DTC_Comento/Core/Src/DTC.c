#include <stdint.h>
#include "DTC.h"
#include "PMIC.h"
#include "EEPROM.h"
#include "TestCase.h"

// DTC_t 구조체들의 배열
DTC_t dtclst[MAX_DTC_NUM] = {
	{{0x05, 0x62, 0x16}, 0},
	{{0x05, 0x63, 0x17}, 0},
	{{0x31, 0x01, 0x19}, 0},
};

uint8_t prev_dtclst[3] = {0,};

uint8_t is_there_diff_in_DTC = 0;

//PMIC 레지스터 버퍼로부터 DTC로 변환하는 함수
void DTCProcessFault(void){
#if TEST_CASE
#else
	if(PG_volt == 1){
#endif

		//레지스터 값이 0이 아니면 confirmedDTC = 1
		if (voltage_reg_buff.bit.buckx_uv) {
			dtclst[UVinDTC].DTCStatus |= 0x08;
		}
		if (voltage_reg_buff.bit.buckx_ov) {
			dtclst[OVinDTC].DTCStatus |= 0x08;
		}
		if (current_reg_buff.bit.buckx_oc) {
			dtclst[OCinDTC].DTCStatus |= 0x08;
		}
#if TEST_CASE
#else
    }
#endif
#if TEST_CASE
#else
	if(prev_dtclst[UVinDTC] != dtclst[UVinDTC].DTCStatus){
		is_there_diff_in_DTC = 1;
	}
	else if(prev_dtclst[OVinDTC] != dtclst[OVinDTC].DTCStatus){
		is_there_diff_in_DTC = 1;
	}
	else if(prev_dtclst[OCinDTC] != dtclst[OCinDTC].DTCStatus){
		is_there_diff_in_DTC = 1;
	}
	else{
		is_there_diff_in_DTC = 0;
	}
	prev_dtclst[UVinDTC] = dtclst[UVinDTC].DTCStatus;
	prev_dtclst[OVinDTC] = dtclst[OVinDTC].DTCStatus;
	prev_dtclst[OCinDTC] = dtclst[OCinDTC].DTCStatus;
	if(is_there_diff_in_DTC == 1){
		EEPROM_WriteDTC();
	}
#endif


}
