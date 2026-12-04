#include "bsp_adc.h"

#define BSP_ADC_TIMEOUT_MS 10U
#define BSP_ADC_MAX_CLOCK_HZ 36000000U

static uint8_t s_adc_ready;

HAL_StatusTypeDef BSP_ADC_Init(void)
{
    uint32_t pclk2_hz = HAL_RCC_GetPCLK2Freq();

    /* ADC clock is PCLK2 / 4. Reject clocks that would exceed the F4 ADC limit. */
    if (pclk2_hz == 0U || (pclk2_hz / 4U) > BSP_ADC_MAX_CLOCK_HZ)
    {
        return HAL_ERROR;
    }

    __HAL_RCC_ADC1_CLK_ENABLE();

    ADC123_COMMON->CCR = (ADC123_COMMON->CCR & ~ADC_CCR_ADCPRE) | ADC_CCR_ADCPRE_0;

    ADC1->CR1 = 0U; /* 12-bit, single regular conversion */
    ADC1->CR2 = 0U;
    ADC1->SMPR2 = (ADC1->SMPR2 & ~7U) | 7U; /* Channel 0: 480 ADC cycles */
    ADC1->SQR1 &= ~(0xFU << 20U); /* Sequence length = 1 */
    ADC1->SQR2 = 0U;
    ADC1->SQR3 = 0U; /* Rank 1 = channel 0 / PA0 */
    ADC1->SR = 0U;
    ADC1->CR2 = ADC_CR2_ADON;

    HAL_Delay(1U); /* Allow the ADC analog circuitry to power up. */
    s_adc_ready = 1U;
    return HAL_OK;
}

HAL_StatusTypeDef BSP_ADC_ReadVinRaw(uint16_t *raw_value)
{
    uint32_t start_tick;

    if (raw_value == NULL || s_adc_ready == 0U)
    {
        return HAL_ERROR;
    }

    ADC1->SR = 0U;
    ADC1->CR2 |= ADC_CR2_SWSTART;
    start_tick = HAL_GetTick();

    while ((ADC1->SR & ADC_SR_EOC) == 0U)
    {
        if ((uint32_t)(HAL_GetTick() - start_tick) >= BSP_ADC_TIMEOUT_MS)
        {
            return HAL_TIMEOUT;
        }
    }

    *raw_value = (uint16_t)(ADC1->DR & 0x0FFFU);
    return HAL_OK;
}
