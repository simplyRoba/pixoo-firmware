#pragma once
#include <cstdint>
#include "esp_system.h"

enum ledc_mode_t { LEDC_HIGH_SPEED_MODE, LEDC_LOW_SPEED_MODE };
enum ledc_timer_t { LEDC_TIMER_0 };
enum ledc_channel_t { LEDC_CHANNEL_0 };
enum ledc_timer_bit_t { LEDC_TIMER_16_BIT = 16 };
enum ledc_clk_cfg_t { LEDC_USE_APB_CLK };
struct ledc_timer_config_t {
  ledc_mode_t speed_mode;
  ledc_timer_bit_t duty_resolution;
  ledc_timer_t timer_num;
  uint32_t freq_hz;
  ledc_clk_cfg_t clk_cfg;
  bool deconfigure;
};
struct ledc_channel_config_t {
  int gpio_num;
  ledc_mode_t speed_mode;
  ledc_channel_t channel;
  ledc_timer_t timer_sel;
  uint32_t duty;
};
esp_err_t ledc_timer_config(const ledc_timer_config_t *);
esp_err_t ledc_timer_pause(ledc_mode_t, ledc_timer_t);
esp_err_t ledc_channel_config(const ledc_channel_config_t *);
esp_err_t ledc_set_duty(ledc_mode_t, ledc_channel_t, uint32_t);
esp_err_t ledc_update_duty(ledc_mode_t, ledc_channel_t);
esp_err_t ledc_stop(ledc_mode_t, ledc_channel_t, uint32_t);
