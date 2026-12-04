#include "bsp_rtc.h"

#include <string.h>

#define BSP_RTC_MAGIC 0x57434E31UL /* "WCN1" */
#define BSP_RTC_BKP_REG RTC_BKP_DR0

static RTC_HandleTypeDef s_hrtc;
static BSP_RTC_Status_t s_status;

static int64_t days_from_civil(int year, unsigned month, unsigned day)
{
    year -= month <= 2U;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = (unsigned)(year - era * 400);
    const int mp = (int)month + ((int)month > 2 ? -3 : 9);
    const unsigned doy = (unsigned)((153 * mp + 2) / 5) + day - 1U;
    const unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}

static void civil_from_days(int64_t z, int *year, unsigned *month, unsigned *day)
{
    z += 719468LL;
    const int64_t era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    const unsigned doe = (unsigned)(z - era * 146097LL);
    const unsigned yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
    const int y = (int)(yoe + (unsigned)era * 400U);
    const unsigned doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
    const unsigned mp = (5U * doy + 2U) / 153U;
    const unsigned d = doy - (153U * mp + 2U) / 5U + 1U;
    const int m = (int)mp + ((int)mp < 10 ? 3 : -9);
    *year = y + (m <= 2 ? 1 : 0);
    *month = (unsigned)m;
    *day = d;
}

HAL_StatusTypeDef BSP_RTC_Init(void)
{
    memset(&s_status, 0, sizeof(s_status));
    s_status.initialized = false;

    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();

    __HAL_RCC_LSE_CONFIG(RCC_LSE_ON);
    const uint32_t start = HAL_GetTick();
    while (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == RESET &&
           (HAL_GetTick() - start) < 2000U)
    {
    }
    s_status.lse_ready = __HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) != RESET;

    if (s_status.lse_ready)
    {
        __HAL_RCC_RTC_CONFIG(RCC_RTCCLKSOURCE_LSE);
        s_status.lsi_fallback = false;
    }
    else
    {
        __HAL_RCC_LSI_ENABLE();
        const uint32_t lsi_start = HAL_GetTick();
        while (__HAL_RCC_GET_FLAG(RCC_FLAG_LSIRDY) == RESET &&
               (HAL_GetTick() - lsi_start) < 500U)
        {
        }
        if (__HAL_RCC_GET_FLAG(RCC_FLAG_LSIRDY) == RESET)
        {
            ++s_status.error_count;
            return HAL_ERROR;
        }
        __HAL_RCC_RTC_CONFIG(RCC_RTCCLKSOURCE_LSI);
        s_status.lsi_fallback = true;
    }
    __HAL_RCC_RTC_ENABLE();

    s_hrtc.Instance = RTC;
    s_hrtc.Init.HourFormat = RTC_HOURFORMAT_24;
    s_hrtc.Init.AsynchPrediv = 127U;
    s_hrtc.Init.SynchPrediv = 255U;
    s_hrtc.Init.OutPut = RTC_OUTPUT_DISABLE;
    s_hrtc.Init.OutPutPolarity = RTC_OUTPUT_POLARITY_HIGH;
    s_hrtc.Init.OutPutType = RTC_OUTPUT_TYPE_OPENDRAIN;

    if (HAL_RTC_Init(&s_hrtc) != HAL_OK)
    {
        ++s_status.error_count;
        return HAL_ERROR;
    }

    s_status.initialized = true;
    s_status.valid = HAL_RTCEx_BKUPRead(&s_hrtc, BSP_RTC_BKP_REG) == BSP_RTC_MAGIC;
    return HAL_OK;
}

HAL_StatusTypeDef BSP_RTC_SetUnix(uint64_t utc_seconds)
{
    if (!s_status.initialized || utc_seconds < 946684800ULL || utc_seconds > 4102444799ULL)
    {
        ++s_status.error_count;
        return HAL_ERROR;
    }

    const uint64_t days = utc_seconds / 86400ULL;
    const uint32_t seconds_in_day = (uint32_t)(utc_seconds % 86400ULL);
    int year;
    unsigned month;
    unsigned day;
    civil_from_days((int64_t)days, &year, &month, &day);
    if (year < 2000 || year > 2099)
    {
        ++s_status.error_count;
        return HAL_ERROR;
    }

    RTC_TimeTypeDef time = {0};
    RTC_DateTypeDef date = {0};
    time.Hours = (uint8_t)(seconds_in_day / 3600U);
    time.Minutes = (uint8_t)((seconds_in_day % 3600U) / 60U);
    time.Seconds = (uint8_t)(seconds_in_day % 60U);
    time.TimeFormat = RTC_HOURFORMAT12_AM;
    time.DayLightSaving = RTC_DAYLIGHTSAVING_NONE;
    time.StoreOperation = RTC_STOREOPERATION_RESET;
    date.Year = (uint8_t)(year - 2000);
    date.Month = (uint8_t)month;
    date.Date = (uint8_t)day;
    date.WeekDay = (uint8_t)((((days + 3LL) % 7LL) + 7LL) % 7LL + 1LL);

    if (HAL_RTC_SetTime(&s_hrtc, &time, RTC_FORMAT_BIN) != HAL_OK ||
        HAL_RTC_SetDate(&s_hrtc, &date, RTC_FORMAT_BIN) != HAL_OK)
    {
        ++s_status.error_count;
        return HAL_ERROR;
    }

    HAL_RTCEx_BKUPWrite(&s_hrtc, BSP_RTC_BKP_REG, BSP_RTC_MAGIC);
    s_status.valid = true;
    ++s_status.set_count;
    return HAL_OK;
}

bool BSP_RTC_GetUnix(uint64_t *utc_seconds)
{
    if (!s_status.initialized || s_hrtc.Instance == NULL ||
        HAL_RTCEx_BKUPRead(&s_hrtc, BSP_RTC_BKP_REG) != BSP_RTC_MAGIC)
    {
        s_status.valid = false;
        return false;
    }

    RTC_TimeTypeDef time;
    RTC_DateTypeDef date;
    RTC_TimeTypeDef time_check;
    memset(&time, 0, sizeof(time));
    memset(&date, 0, sizeof(date));
    memset(&time_check, 0, sizeof(time_check));

    if (HAL_RTC_GetTime(&s_hrtc, &time, RTC_FORMAT_BIN) != HAL_OK ||
        HAL_RTC_GetDate(&s_hrtc, &date, RTC_FORMAT_BIN) != HAL_OK ||
        HAL_RTC_GetTime(&s_hrtc, &time_check, RTC_FORMAT_BIN) != HAL_OK)
    {
        ++s_status.error_count;
        return false;
    }
    if (time_check.Seconds != time.Seconds)
    {
        time = time_check;
    }

    const int year = 2000 + date.Year;
    const int64_t days = days_from_civil(year, date.Month, date.Date);
    if (days < 0 || time.Hours > 23U || time.Minutes > 59U || time.Seconds > 59U)
    {
        ++s_status.error_count;
        return false;
    }
    const uint64_t epoch = (uint64_t)days * 86400ULL +
                           (uint64_t)time.Hours * 3600ULL +
                           (uint64_t)time.Minutes * 60ULL +
                           (uint64_t)time.Seconds;
    if (utc_seconds != NULL)
    {
        *utc_seconds = epoch;
    }
    s_status.valid = true;
    ++s_status.read_count;
    return true;
}

void BSP_RTC_GetStatus(BSP_RTC_Status_t *status)
{
    if (status != NULL)
    {
        *status = s_status;
    }
}
