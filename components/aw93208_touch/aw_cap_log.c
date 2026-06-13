#include "aw_cap_config.h"
#include <stdio.h>
#include <string.h>

#define AW_CAP_LOG_BUFFER_SIZE 256

void aw_cap_log_print(esp_log_level_t level, const char *func, int line, const char *fmt, ...)
{
    char user_msg[AW_CAP_LOG_BUFFER_SIZE];
    char final_msg[AW_CAP_LOG_BUFFER_SIZE + 64];
    va_list args;

    va_start(args, fmt);
    vsnprintf(user_msg, sizeof(user_msg), fmt, args);
    va_end(args);

    snprintf(final_msg, sizeof(final_msg), "[%s:%d] %s", func, line, user_msg);
    esp_log_write(level, AW93208_LOG_TAG, "%s", final_msg);
}
