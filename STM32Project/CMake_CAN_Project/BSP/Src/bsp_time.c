#include "bsp_time.h"

static volatile uint32_t s_overflow_count;
static volatile uint8_t s_hardware_active;

HAL_StatusTypeDef BSP_Time_Init(void)
{
    uint32_t pclk1_hz = HAL_RCC_GetPCLK1Freq();
    uint32_t apb1_prescaler = (RCC->CFGR & RCC_CFGR_PPRE1) >> RCC_CFGR_PPRE1_Pos;
    uint32_t tim2_clock_hz = pclk1_hz * ((apb1_prescaler == 0U) ? 1U : 2U);
    uint32_t prescaler;

    if (tim2_clock_hz < 1000000U || (tim2_clock_hz % 1000000U) != 0U)
    {
        s_hardware_active = 0U;
        return HAL_ERROR;
    }

    prescaler = (tim2_clock_hz / 1000000U) - 1U;
    __HAL_RCC_TIM2_CLK_ENABLE();

    TIM2->CR1 = 0U;
    TIM2->DIER = 0U;
    TIM2->PSC = prescaler;
    TIM2->ARR = 0xFFFFFFFFU;
    TIM2->CNT = 0U;
    TIM2->EGR = TIM_EGR_UG;
    TIM2->SR = 0U;
    s_overflow_count = 0U;
    NVIC_ClearPendingIRQ(TIM2_IRQn);
    HAL_NVIC_SetPriority(TIM2_IRQn, 5U, 0U);
    HAL_NVIC_EnableIRQ(TIM2_IRQn);
    TIM2->DIER = TIM_DIER_UIE;
    TIM2->CR1 = TIM_CR1_CEN;
    s_hardware_active = 1U;

    return HAL_OK;
}

void TIM2_IRQHandler(void)
{
    if ((TIM2->SR & TIM_SR_UIF) != 0U)
    {
        TIM2->SR = ~TIM_SR_UIF; /* Timer status flags clear when written as zero. */
        ++s_overflow_count;
    }
}

uint64_t BSP_Time_GetUs(void)
{
    uint32_t primask;
    uint32_t high;
    uint32_t low;

    if (s_hardware_active == 0U)
    {
        return (uint64_t)HAL_GetTick() * 1000ULL;
    }

    primask = __get_PRIMASK();
    __disable_irq();
    high = s_overflow_count;
    low = TIM2->CNT;

    /* Account for a wrap whose interrupt is pending but has not run yet. */
    if ((TIM2->SR & TIM_SR_UIF) != 0U)
    {
        ++high;
        low = TIM2->CNT;
    }

    __set_PRIMASK(primask);
    return (((uint64_t)high) << 32U) | low;
}

uint32_t BSP_Time_GetOverflowCount(void)
{
    return s_overflow_count;
}

uint8_t BSP_Time_IsHardwareActive(void)
{
    return s_hardware_active;
}
