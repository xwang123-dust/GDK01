#pragma once

#include <stdint.h>

namespace dualeye_cit_unity {

void button_gpio_init();
void button_gpio_reset_events();
bool button_gpio_boot_wait_single_click(uint32_t timeout_ms);
bool button_gpio_boot_wait_double_click(uint32_t timeout_ms);
bool button_gpio_boot_wait_long_press(uint32_t timeout_ms);
bool button_gpio_pwr_wait_single_click(uint32_t timeout_ms);

}  // namespace dualeye_cit_unity
