#ifndef _AW_CAP_CONFIG_H_
#define _AW_CAP_CONFIG_H_

#include "esp_log.h"
#include <stdarg.h>

#define AW_STM32H7_P (0)
#define AW_BES2500_P (0)
#define AW_DEBUG_PRINTF (1)
#define AW_DEBUG_PRINTF_DATA (0)
//#define WEAR_OPEN_ENABLE
//#define LIQUID_DECTET_ENABLE

#define AW93208_LOG_TAG "aw93208qnr"

void aw_cap_log_print(esp_log_level_t level, const char *func, int line, const char *fmt, ...);

#if (defined(AW_DEBUG_PRINTF) && (AW_DEBUG_PRINTF == 1))
#define AWLOGD(fmt, ...) aw_cap_log_print(ESP_LOG_DEBUG, __func__, __LINE__, fmt, ##__VA_ARGS__)
#define AWLOGI(fmt, ...) aw_cap_log_print(ESP_LOG_INFO, __func__, __LINE__, fmt, ##__VA_ARGS__)
#define AWLOGW(fmt, ...) aw_cap_log_print(ESP_LOG_WARN, __func__, __LINE__, fmt, ##__VA_ARGS__)
#define AWLOGE(fmt, ...) aw_cap_log_print(ESP_LOG_ERROR, __func__, __LINE__, fmt, ##__VA_ARGS__)
#else
#define AWLOGD(fmt, ...)
#define AWLOGI(fmt, ...)
#define AWLOGW(fmt, ...)
#define AWLOGE(fmt, ...)
#endif

#endif
