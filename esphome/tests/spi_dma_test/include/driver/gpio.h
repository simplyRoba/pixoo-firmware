#pragma once
#include <cstdint>
#include "esp_system.h"
using gpio_num_t = int;
#define GPIO_MODE_OUTPUT 1
struct gpio_config_t { uint64_t pin_bit_mask; int mode; };
esp_err_t gpio_config(const gpio_config_t *);
esp_err_t gpio_set_level(gpio_num_t, int);
inline esp_err_t gpio_set_direction(gpio_num_t, int) { return ESP_OK; }
