#include "pixoo64.h"
#include "esphome/core/hal.h"
#include <driver/gpio.h>
#include <driver/ledc.h>
#include <esp_rom_gpio.h>
#include <soc/gpio_sig_map.h>
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <deque>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace esphome::pixoo64;
namespace fake {
struct Entry { spi_transaction_t *p; bool done; };
std::deque<Entry> queue;
std::vector<spi_transaction_t> descriptors;
std::vector<uint8_t> bytes;
void (*callback)(spi_transaction_t *) = nullptr;
int cs = 1, fail = -1, attempts = 0, frees = 0;
int gpio_fail_level = -1;
bool wrong_result = false, transmit_fail = false;
const TaskHandle_t main_task = reinterpret_cast<void *>(1);
const TaskHandle_t worker_task = reinterpret_cast<void *>(2);
TaskHandle_t task = main_task;
uint32_t now_ms = 100, rail = 0, pending_duty = 0, extra_wait_ms = 0;
int power_gpio_latch = -1;
bool power_gpio_output = false, power_gpio_routed = false, timer = false, paused = false;
enum class PowerFailure { none, timer, channel, duty, update, stop_low, stop_high };
PowerFailure power_failure = PowerFailure::none;
std::vector<std::pair<uint32_t, uint32_t>> ramp;
std::vector<uint32_t> high_latches;
void check_worker_channel(ledc_mode_t speed, ledc_channel_t channel) {
  assert(task == worker_task && timer && !paused);
  assert(speed == LEDC_LOW_SPEED_MODE && channel == LEDC_CHANNEL_0);
}
void complete() {
  for (auto &e : queue) if (!e.done) { e.done = true; callback(e.p); return; }
}
void reset() {
  assert(queue.empty()); descriptors.clear(); bytes.clear();
  cs = 1; fail = gpio_fail_level = -1; attempts = frees = 0; wrong_result = transmit_fail = false;
  task = main_task;
  now_ms = 100; rail = pending_duty = extra_wait_ms = 0;
  power_gpio_latch = -1;
  power_gpio_output = power_gpio_routed = timer = paused = false;
  power_failure = PowerFailure::none;
  ramp.clear(); high_latches.clear();
}
}
uint32_t esphome::millis() { return fake::now_ms; }
void esphome::delay(uint32_t ms) { vTaskDelay(ms); }
void vTaskDelay(unsigned ticks) {
  assert(fake::task == fake::worker_task && ticks > 0);
  fake::now_ms += ticks + std::exchange(fake::extra_wait_ms, 0);
}
TaskHandle_t xTaskGetCurrentTaskHandle() { return fake::task; }
void esp_restart() { throw std::runtime_error("restart"); }
void heap_caps_free(void *p) { assert(fake::queue.empty()); if (p) ++fake::frees; free(p); }
esp_err_t gpio_set_level(int pin, int level) {
  if (pin == 22) {
    assert(level == 0);
    fake::power_gpio_latch = level;
    return ESP_OK;
  }
  assert(pin == 26);
  if (level == fake::gpio_fail_level) { fake::gpio_fail_level = -1; return ESP_FAIL; }
  fake::cs = level; return ESP_OK;
}
void esp_rom_gpio_connect_out_signal(uint32_t pin, uint32_t signal, bool invert, bool oen_invert) {
  assert(pin == 22 && signal == SIG_GPIO_OUT_IDX && !invert && !oen_invert);
  assert(fake::power_gpio_latch == 0);
  fake::power_gpio_routed = true;
  fake::rail = fake::power_gpio_latch;
}
esp_err_t gpio_config(const gpio_config_t *cfg) {
  assert(cfg->pin_bit_mask == (1ULL << 22) && cfg->mode == GPIO_MODE_OUTPUT);
  assert(fake::power_gpio_routed && fake::rail == 0);
  fake::power_gpio_output = true;
  return ESP_OK;
}
esp_err_t ledc_timer_config(const ledc_timer_config_t *cfg) {
  using namespace fake;
  assert(task == worker_task && power_gpio_output && power_gpio_routed && rail == 0);
  assert(cfg->speed_mode == LEDC_LOW_SPEED_MODE && cfg->timer_num == LEDC_TIMER_0);
  if (cfg->deconfigure) {
    assert(timer && paused);
    timer = false;
    return ESP_OK;
  }
  assert(!timer && cfg->freq_hz == 1000 && cfg->duty_resolution == LEDC_TIMER_16_BIT);
  assert(cfg->clk_cfg == LEDC_USE_APB_CLK);
  if (power_failure == PowerFailure::timer) return ESP_FAIL;
  timer = true;
  return ESP_OK;
}
esp_err_t ledc_timer_pause(ledc_mode_t speed, ledc_timer_t sel) {
  using namespace fake;
  assert(task == worker_task && timer && power_gpio_routed && rail == 0);
  assert(speed == LEDC_LOW_SPEED_MODE && sel == LEDC_TIMER_0);
  paused = true;
  return ESP_OK;
}
esp_err_t ledc_channel_config(const ledc_channel_config_t *cfg) {
  using namespace fake;
  check_worker_channel(cfg->speed_mode, cfg->channel);
  assert(cfg->gpio_num == 22 && cfg->timer_sel == LEDC_TIMER_0 && cfg->duty == 0);
  assert(power_gpio_routed && rail == 0);
  power_gpio_routed = false;
  return power_failure == PowerFailure::channel ? ESP_FAIL : ESP_OK;
}
esp_err_t ledc_set_duty(ledc_mode_t speed, ledc_channel_t channel, uint32_t duty) {
  using namespace fake;
  check_worker_channel(speed, channel);
  assert(!power_gpio_routed && duty > rail && duty < 65536);
  if (power_failure == PowerFailure::duty && ramp.size() == 5) return ESP_FAIL;
  pending_duty = duty;
  return ESP_OK;
}
esp_err_t ledc_update_duty(ledc_mode_t speed, ledc_channel_t channel) {
  using namespace fake;
  check_worker_channel(speed, channel);
  if (power_failure == PowerFailure::update && ramp.size() == 5) return ESP_FAIL;
  rail = pending_duty;
  ramp.emplace_back(now_ms, rail);
  return ESP_OK;
}
esp_err_t ledc_stop(ledc_mode_t speed, ledc_channel_t channel, uint32_t idle) {
  using namespace fake;
  check_worker_channel(speed, channel);
  assert(queue.empty() && idle <= 1);
  if ((idle == 0 && power_failure == PowerFailure::stop_low) ||
      (idle == 1 && power_failure == PowerFailure::stop_high)) return ESP_FAIL;
  if (idle) high_latches.push_back(now_ms);
  if (!power_gpio_routed) rail = idle ? 65536 : 0;
  return ESP_OK;
}
esp_err_t spi_bus_initialize(int, const spi_bus_config_t *, int) {
  assert(fake::timer && fake::rail == 0);
  return ESP_OK;
}
esp_err_t spi_bus_add_device(int, const spi_device_interface_config_t *cfg, spi_device_handle_t *out) {
  assert(cfg->queue_size == 5 && cfg->post_cb); fake::callback = cfg->post_cb;
  *out = reinterpret_cast<void *>(1); return ESP_OK;
}
esp_err_t spi_bus_remove_device(spi_device_handle_t) { assert(fake::queue.empty()); return ESP_OK; }
esp_err_t spi_bus_free(int) { return ESP_OK; }
esp_err_t spi_device_queue_trans(spi_device_handle_t, spi_transaction_t *p, unsigned timeout) {
  assert(!timeout && fake::cs == 0);
  if (fake::attempts++ == fake::fail) return ESP_FAIL;
  fake::descriptors.push_back(*p);
  auto *b = static_cast<const uint8_t *>(p->tx_buffer);
  fake::bytes.insert(fake::bytes.end(), b, b + p->length / 8);
  fake::queue.push_back({p, false}); return ESP_OK;
}
esp_err_t spi_device_get_trans_result(spi_device_handle_t, spi_transaction_t **out, unsigned timeout) {
  assert(!fake::queue.empty());
  if (!fake::queue.front().done) { if (!timeout) return ESP_ERR_TIMEOUT; fake::complete(); }
  if (fake::wrong_result) { *out = nullptr; return ESP_OK; }
  *out = fake::queue.front().p; fake::queue.pop_front(); return ESP_OK;
}
esp_err_t spi_device_transmit(spi_device_handle_t, spi_transaction_t *p) {
  assert(fake::queue.empty() && fake::cs == 0);
  if (fake::transmit_fail) return ESP_FAIL;
  fake::callback(p); return ESP_OK;
}
void configure_panel(Pixoo64Panel &panel) {
  panel.set_power_pin(22);
  panel.set_power_channel(8);
  panel.set_power_frequency_hz(1000);
  panel.set_spi_cs_pin(26);
  panel.set_soft_start_duration_ms(120);
  panel.set_soft_start_period_ms(1);
  panel.setup();
  assert(fake::power_gpio_output && fake::power_gpio_routed && !fake::timer && fake::rail == 0);
  fake::task = fake::worker_task;
}
struct Fixture {
  Pixoo64Panel panel; std::vector<uint8_t> frame = std::vector<uint8_t>(12288, 42);
  Fixture() {
    fake::reset(); configure_panel(panel);
    assert(panel.WorkerSetup()); panel.SetPower(true); assert(panel.Initialize()); fake::bytes.clear();
  }
  ~Fixture() { fake::task = fake::worker_task; panel.WorkerShutdown(); fake::task = fake::main_task; }
  pixoo::FrameView view() { return {frame.data(), frame.size()}; }
};
void layout_busy_and_forced() {
  Fixture f;
  for (size_t i=0; i<f.frame.size(); ++i) f.frame[i] = static_cast<uint8_t>(i*37+11);
  assert(f.panel.Present(f.view(), false));
  std::vector<uint8_t> expected(pixoo::kFullFrameWireBytes + pixoo::kFullFrameContinuationBytes);
  auto n = pixoo::EncodeFullFrameTo(f.frame.data(), f.frame.size(), expected.data(), expected.size());
  assert(pixoo::EncodeContinuationTo(n, true, expected.data()+n, expected.size()-n) == 240);
  assert(fake::bytes == expected && fake::cs == 0 && fake::queue.size() == 5);
  const size_t sizes[] = {4096,4096,4096,5,240};
  for (int i=0; i<5; ++i) {
    assert(fake::descriptors[i].length == sizes[i]*8);
    assert(fake::descriptors[i].flags == SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL);
    assert((fake::descriptors[i].user != nullptr) == (i == 4));
  }
  auto *base = static_cast<const uint8_t *>(fake::descriptors[0].tx_buffer);
  std::vector<uint8_t> saved(base, base+12293);
  std::fill(f.frame.begin(), f.frame.end(), 99);
  assert(!f.panel.Present(f.view(), false)); assert(std::equal(saved.begin(), saved.end(), base));
  assert(f.panel.GetTransportCounters().busy_drops == 1 && !f.panel.HasFault());
  assert(f.panel.GetTransportCounters().completed_frames == 0);
  fake::task = reinterpret_cast<void *>(1); assert(!f.panel.Present(f.view(), true)); f.panel.SetPower(false);
  assert(fake::queue.size() == 5 && fake::rail == 65536); fake::task = fake::worker_task;
  for (int i=0; i<4; ++i) { fake::complete(); assert(fake::cs == 0); f.panel.WorkerLoop();
    assert(f.panel.GetTransportCounters().completed_frames == 0); }
  fake::complete(); assert(fake::cs == 1); f.panel.WorkerLoop(); assert(fake::queue.empty());
  assert(f.panel.GetTransportCounters().completed_frames == 1);
  f.panel.WorkerLoop(); assert(f.panel.GetTransportCounters().completed_frames == 1);
  assert(f.panel.Present(f.view(), true)); assert(fake::queue.empty() && fake::cs == 1);
  assert(f.panel.GetTransportCounters().completed_frames == 2);
  assert(f.panel.Present(f.view(), false));
  assert(f.panel.GetTransportCounters().completed_frames == 2);
  assert(f.panel.GetTransportCounters().busy_drops == 1);
}
void partial_failures() {
  for (int i=0; i<5; ++i) {
    Fixture f; fake::fail = i; assert(!f.panel.Present(f.view(), false));
    assert(fake::queue.empty() && fake::cs == 1 && fake::attempts == i+1);
    assert(f.panel.GetTransportCounters().completed_frames == 0);
    assert(f.panel.GetTransportCounters().busy_drops == 0);
    assert(f.panel.HasFault() && fake::rail == 0);
    fake::fail = -1;
    f.panel.SetPower(true);
    assert(!f.panel.Present(f.view(), false) && !f.panel.Initialize());
    assert(fake::rail == 0 && fake::attempts == i+1);
    f.panel.WorkerShutdown();
    assert(f.panel.teardown() && f.panel.HasFault() && fake::frees == 3);
  }
}
void shutdown_and_failures() {
  {
    Fixture f; assert(f.panel.Present(f.view(), false)); fake::task = reinterpret_cast<void *>(1);
    f.panel.on_shutdown(); assert(!f.panel.teardown() && fake::queue.size() == 5);
    fake::task = reinterpret_cast<void *>(2); f.panel.WorkerShutdown();
    assert(f.panel.teardown() && fake::queue.empty() && fake::rail == 0 && fake::frees == 3);
    assert(fake::power_gpio_output && fake::power_gpio_routed && !fake::timer);
  }
  {
    Fixture f; assert(f.panel.Present(f.view(), false));
    for (int i=0; i<4; ++i) fake::complete(); fake::gpio_fail_level = 1; fake::complete();
    f.panel.WorkerLoop(); assert(fake::queue.empty() && fake::cs == 1 && fake::rail == 0);
    assert(f.panel.GetTransportCounters().completed_frames == 0 && f.panel.HasFault());
    f.panel.SetPower(true);
    assert(fake::rail == 0 && !f.panel.Present(f.view(), true));
    fake::task = reinterpret_cast<void *>(1); f.panel.loop(); assert(f.panel.is_failed());
  }
  {
    Fixture f; assert(f.panel.Present(f.view(), false)); fake::complete(); fake::wrong_result = true;
    bool restarted = false; try { f.panel.WorkerLoop(); } catch (const std::runtime_error &) { restarted = true; }
    assert(restarted && fake::rail == 0 && fake::frees == 0);
    fake::wrong_result = false; f.panel.WorkerShutdown();
  }
  {
    Fixture f; fake::gpio_fail_level = 0;
    assert(!f.panel.Present(f.view(), false) && f.panel.HasFault());
    assert(fake::rail == 0 && fake::cs == 1 && fake::attempts == 0);
  }
  for (const bool transmit_fail : {false, true}) {
    Fixture f;
    fake::gpio_fail_level = transmit_fail ? -1 : 1;
    fake::transmit_fail = transmit_fail;
    assert(!f.panel.Initialize() && f.panel.HasFault() && fake::rail == 0);
    f.panel.SetPower(true);
    assert(fake::rail == 0 && !f.panel.Initialize());
    fake::task = reinterpret_cast<void *>(1); f.panel.loop(); assert(f.panel.is_failed());
  }
}
void power_ramp_and_repower() {
  using namespace fake;
  Fixture f;
  for (int cycle = 0; cycle < 2; ++cycle) {
    const uint32_t start = cycle == 0 ? 100 : 223;
    assert(ramp.size() == 119 && high_latches == std::vector<uint32_t>{start + 120});
    assert(f.panel.LastPowerOnDelayMs() == (cycle == 0 ? 120 : 123) && rail == 65536);
    for (uint32_t i = 1; i < 120; ++i) {
      assert(ramp[i - 1].first == start + i);
      assert(ramp[i - 1].second == (i * 65536 + 60) / 120);
    }
    assert(f.panel.Initialize());
    assert(f.panel.Present(f.view(), false) && queue.size() == 5);
    f.panel.SetPower(false);
    assert(rail == 0 && queue.empty() && !f.panel.Initialize());
    assert(f.panel.LastPowerOnDelayMs() == 0);
    if (cycle == 0) {
      ramp.clear(); high_latches.clear();
      extra_wait_ms = 3;
      f.panel.SetPower(true);
    }
  }
}
void power_failures() {
  using namespace fake;
  for (const auto failure : {PowerFailure::timer, PowerFailure::channel, PowerFailure::duty,
                             PowerFailure::update, PowerFailure::stop_high, PowerFailure::stop_low}) {
    reset();
    Pixoo64Panel panel;
    configure_panel(panel);
    if (failure == PowerFailure::timer || failure == PowerFailure::channel) {
      power_failure = failure;
      assert(!panel.WorkerSetup() && panel.teardown());
    } else {
      assert(panel.WorkerSetup() && rail == 0 && !panel.Initialize());
      if (failure == PowerFailure::stop_low) panel.SetPower(true);
      power_failure = failure;
      panel.SetPower(failure != PowerFailure::stop_low);
      assert(!panel.Initialize());
    }
    assert(panel.HasFault() && rail == 0 && power_gpio_routed && panel.LastPowerOnDelayMs() == 0);
    power_failure = PowerFailure::none;
    panel.SetPower(true);
    assert(rail == 0 && !panel.Initialize());
    assert(high_latches.size() == (failure == PowerFailure::stop_low ? 1 : 0));
    task = main_task;
    panel.loop();
    assert(panel.is_failed());
    task = worker_task;
    panel.WorkerShutdown();
    assert(panel.teardown() && !timer && rail == 0);
  }
}
int main() {
  layout_busy_and_forced(); partial_failures(); shutdown_and_failures();
  power_ramp_and_repower(); power_failures();
}
