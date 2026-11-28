#include "board.h"
ADC_HandleTypeDef hadc1;
void board_init(void) {
  GPIO_InitTypeDef g={0};
  __HAL_RCC_GPIOA_CLK_ENABLE(); __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE(); __HAL_RCC_ADC_CLK_ENABLE();
  g.Pin=GPIO_PIN_6;
  g.Mode=GPIO_MODE_OUTPUT_PP; g.Pull=GPIO_NOPULL; HAL_GPIO_Init(GPIOC,&g);
  g.Pin=GPIO_PIN_8|GPIO_PIN_9|GPIO_PIN_10; HAL_GPIO_Init(GPIOA,&g);
  __HAL_RCC_SPI1_CLK_ENABLE(); __HAL_RCC_TIM3_CLK_ENABLE();
  g.Pin=GPIO_PIN_0; g.Mode=GPIO_MODE_ANALOG; g.Pull=GPIO_NOPULL; HAL_GPIO_Init(GPIOA,&g);
  g.Pin=GPIO_PIN_6; g.Mode=GPIO_MODE_INPUT; g.Pull=GPIO_PULLUP; HAL_GPIO_Init(GPIOA,&g);
  g.Pin=GPIO_PIN_1|GPIO_PIN_4|GPIO_PIN_7; g.Mode=GPIO_MODE_OUTPUT_PP; g.Pull=GPIO_NOPULL; HAL_GPIO_Init(GPIOA,&g);
  HAL_GPIO_WritePin(GPIOB,GPIO_PIN_0,GPIO_PIN_SET);
  g.Pin=GPIO_PIN_0; HAL_GPIO_Init(GPIOB,&g);
  g.Pin=GPIO_PIN_3|GPIO_PIN_4|GPIO_PIN_5; g.Mode=GPIO_MODE_AF_PP;
  g.Alternate=GPIO_AF0_SPI1; g.Speed=GPIO_SPEED_FREQ_HIGH; HAL_GPIO_Init(GPIOB,&g);
  hadc1.Instance=ADC1;
  /* Fixed channel-0 configuration, matching the HAL settings of Lab3/4.
   * Keep ST's eight-calibration average; unused runtime reconfiguration and
   * callback paths are not needed by the IRQ transport. Startup only. */
  LL_ADC_EnableInternalRegulator(ADC1);
  HAL_Delay(1); /* exceeds LL_ADC_DELAY_INTERNAL_REGUL_STAB_US */
  ADC1->CFGR1=ADC_CFGR1_CHSELRMOD;
  ADC1->CFGR2=ADC_CLOCK_SYNC_PCLK_DIV4;
  LL_ADC_SetSamplingTimeCommonChannels(ADC1,LL_ADC_SAMPLINGTIME_COMMON_1,ADC_SAMPLETIME_160CYCLES_5);
  LL_ADC_SetSamplingTimeCommonChannels(ADC1,LL_ADC_SAMPLINGTIME_COMMON_2,ADC_SAMPLETIME_160CYCLES_5);
  ADC1->CHSELR=ADC_CHSELR_SQ2|ADC_CHSELR_SQ3|ADC_CHSELR_SQ4|ADC_CHSELR_SQ5|ADC_CHSELR_SQ6|ADC_CHSELR_SQ7|ADC_CHSELR_SQ8;
  if(HAL_ADCEx_Calibration_Start(&hadc1)!=HAL_OK) Error_Handler();
  /* The interrupt transport owns SPI registers directly. These are exactly
     the mode0/master/8-bit/software-NSS/div128 HAL_Init register settings;
     the unused HAL SPI handle and callback subsystem are not retained. */
  SPI1->CR1=SPI_MODE_MASTER|SPI_NSS_SOFT|SPI_BAUDRATEPRESCALER_128;
  SPI1->CR2=SPI_DATASIZE_8BIT|SPI_RXFIFO_THRESHOLD_QF;
  SPI1->I2SCFGR&=~SPI_I2SCFGR_I2SMOD;
  TIM3->PSC=47; TIM3->ARR=65535; TIM3->EGR=TIM_EGR_UG; TIM3->CR1=TIM_CR1_CEN;
}
uint32_t board_us(void) { return TIM3->CNT; }
void board_delay_us(uint16_t us) { uint16_t t=(uint16_t)board_us(); while((uint16_t)(board_us()-t)<us) {} }

