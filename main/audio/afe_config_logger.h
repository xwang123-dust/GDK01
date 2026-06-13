#pragma once

#include "esp_err.h"
#include "esp_afe_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 打印 afe_config_t 结构体所有成员的日志
 * @param cfg 指向配置结构体的指针，不能为 NULL
 */
void afe_config_log(const afe_config_t *cfg);

#ifdef __cplusplus
}
#endif