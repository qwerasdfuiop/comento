#include <main.h>
#include "TestCase.h"
#include "PMIC.h"
// UV, OV 고장 정보 레지스터로부터 읽은 값을 저장하는 변수
voltage_fault_reg voltage_reg_buff;
// OC 고장 정보 레지스터로부터 읽은 값을 저장하는 변수
current_fault_reg current_reg_buff;

power_status_reg power_reg_buff;

filter_status_reg filter_reg_buff;

// 임의로 V_REF 단계 설정 가능.
uint16_t v_ref_set = V_REF_SET;

uint8_t PG_volt = 0;

void Check_Power_On(void){
	  // ADC 시작
	  while(!PG_volt){
		  HAL_ADC_Start(&hadc1);
		  // PMIC 레지스터 버퍼로부터 DTC로 변환
		  if (HAL_ADC_PollForConversion(&hadc1, 1) == HAL_OK) {
			  uint16_t adc_val = HAL_ADC_GetValue(&hadc1);
			  // UVLO 혹은 OV 고장이 있다면 EEPROM에 DTC를 WRITE
			  if (adc_val > PMIC_CH1_ADC_LOW) {
				  PG_volt = 1;
			  }
			  else{
				PG_volt = 0;
			  }
		  }
		  // ADC 중지
		  HAL_ADC_Stop(&hadc1);
	  }
}


// 각각의 fault register로부터 고장 정보 읽기
void PMIC_Read_Fault(void){
#if TEST_CASE
#else
	if(PG_volt == 1){
#endif
		// UV, OV 고장 정보 레지스터로부터 고장 정보 읽기
		HAL_I2C_Mem_Read_DMA(&hi2c1, PMIC_I2C_ADDR, POWER_STATUS_ADDR, I2C_MEMADD_SIZE_8BIT, &power_reg_buff.raw, 1);
		osSemaphoreAcquire(i2cDoneHandle, 100);
		// power on 상태이고 power good이 아니라면{
		if(power_reg_buff.bit.fsm_state == 0x01){
		    if(power_reg_buff.bit.pwr_good == 0x00){
				// A,B,C,D 중 고장난 BUCK 찾기
				HAL_I2C_Mem_Read_DMA(&hi2c1, PMIC_I2C_ADDR, POWER_FILTER_ADDR, I2C_MEMADD_SIZE_8BIT, &filter_reg_buff.raw, 1);
				osSemaphoreAcquire(i2cDoneHandle, 100);
				// UV, OV 고장 정보 레지스터로부터 고장 정보 읽기
				HAL_I2C_Mem_Read_DMA(&hi2c1, PMIC_I2C_ADDR, VOLTAGE_FAULT_ADDR, I2C_MEMADD_SIZE_8BIT, &voltage_reg_buff.raw, 1);
				osSemaphoreAcquire(i2cDoneHandle, 100);
				voltage_reg_buff.raw &= (~((filter_reg_buff.bit.buckx_filter << 4) | (filter_reg_buff.bit.buckx_filter)));
				// OC 고장 정보 레지스터로부터 고장 정보 읽기
				HAL_I2C_Mem_Read_DMA(&hi2c1, PMIC_I2C_ADDR, CURRENT_FAULT_ADDR, I2C_MEMADD_SIZE_8BIT, &current_reg_buff.raw, 1);
				osSemaphoreAcquire(i2cDoneHandle, 100);
				current_reg_buff.raw &= (~(filter_reg_buff.bit.buckx_filter << 4));
			}
			else{
				voltage_reg_buff.raw = 0x00;
				current_reg_buff.raw = 0x00;
			}
		}
		else{
			voltage_reg_buff.raw = 0x00;
			current_reg_buff.raw = 0x00;
		}
#if TEST_CASE
#else
	}
#endif

}

// v_reg_set에 따라 PMIC의 VREF 값 설정.
void PMIC_Vref_Change(uint16_t v_ref_set){

	uint8_t v_ref_temp = 0;

	/*
	PMIC_V_REFA_HIGH 레지스터의 하위 2비트가 VREF 설정 비트에 해당하기 때문에
	먼저 PMIC_V_REFA_HIGH 레지스터 값을 읽어들인후에
	상위 6비트는 그대로 두고 하위 2비트만 변경
	*/
    HAL_I2C_Mem_Read(&hi2c1, PMIC_I2C_ADDR, PMIC_V_REFA_HIGH, I2C_MEMADD_SIZE_8BIT, &v_ref_temp, 1, HAL_MAX_DELAY);
    v_ref_temp = (v_ref_temp & 0xFC) | (uint8_t)(v_ref_set >> 8);
	HAL_I2C_Mem_Write(&hi2c1, PMIC_I2C_ADDR, PMIC_V_REFA_HIGH, I2C_MEMADD_SIZE_8BIT, &v_ref_temp, 1, HAL_MAX_DELAY);
	// PMIC_V_REFA_LOW 레지스터 값 변경
	v_ref_temp = v_ref_set & 0xFF;
	HAL_I2C_Mem_Write(&hi2c1, PMIC_I2C_ADDR, PMIC_V_REFA_LOW, I2C_MEMADD_SIZE_8BIT, &v_ref_temp, 1, HAL_MAX_DELAY);

}

