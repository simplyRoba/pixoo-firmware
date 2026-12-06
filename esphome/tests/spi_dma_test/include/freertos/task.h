#pragma once
using TaskHandle_t = void *;
TaskHandle_t xTaskGetCurrentTaskHandle();
void vTaskDelay(unsigned ticks);
