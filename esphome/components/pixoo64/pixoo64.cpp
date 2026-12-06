#include "pixoo64.h"

#include <driver/gpio.h>
#include <driver/ledc.h>
#include <driver/uart.h>
#include <esp_heap_caps.h>
#include <esp_rom_gpio.h>
#include <esp_system.h>
#include <soc/gpio_sig_map.h>

#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <utility>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::pixoo64 {
namespace {

static const char *const TAG = "pixoo64.panel";
constexpr uart_port_t kPanelUartPort = UART_NUM_2;
constexpr int kPanelPowerPin = 22;
constexpr uint32_t kPanelPowerChannel = 8;
constexpr uint32_t kPanelPowerFrequencyHz = 1000;
// Classic ESP32 channel 8 is low-speed channel 0, on a separate timer from the buzzer.
constexpr ledc_mode_t kPowerSpeed = LEDC_LOW_SPEED_MODE;
constexpr ledc_channel_t kPowerChannel = LEDC_CHANNEL_0;
constexpr ledc_timer_t kPowerTimer = LEDC_TIMER_0;
constexpr ledc_timer_bit_t kPowerResolution = LEDC_TIMER_16_BIT;
constexpr uint32_t kPowerPeriodTicks = 1U << kPowerResolution;
constexpr uint32_t kPanelDmaCaps =
    MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;

bool IsDmaAligned(const void *pointer) {
  return (reinterpret_cast<uintptr_t>(pointer) % alignof(uint32_t)) == 0;
}

const char *ResetReasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON:   return "POWERON";
    case ESP_RST_EXT:       return "EXT";
    case ESP_RST_SW:        return "SW";
    case ESP_RST_PANIC:     return "PANIC";
    case ESP_RST_INT_WDT:   return "INT_WDT";
    case ESP_RST_TASK_WDT:  return "TASK_WDT";
    case ESP_RST_WDT:       return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_SDIO:      return "SDIO";
    default:                return "UNKNOWN";
  }
}

void LogIdfFailure(const char *operation, esp_err_t error) {
  ESP_LOGE(TAG, "%s failed: %s", operation, esp_err_to_name(error));
}

}  // namespace

Pixoo64Panel::~Pixoo64Panel() {
  if (!this->resources_released_.load(std::memory_order_acquire)) this->transport_fatal_();
}

bool Pixoo64Panel::IsOperational_() const {
  return this->lifecycle_state_ == LifecycleState::kReady;
}

void Pixoo64Panel::FailSetup_(const char *operation, esp_err_t error) {
  LogIdfFailure(operation, error);
  this->lifecycle_state_ = LifecycleState::kFailed;
  this->ReleaseResources_();
  this->worker_failed_.store(true, std::memory_order_release);
}

void Pixoo64Panel::StopOperations_() {
  if (!this->OnOwnerTask_()) return;
  this->reap_frame_(true);
  if (this->lifecycle_state_ != LifecycleState::kFailed &&
      this->lifecycle_state_ != LifecycleState::kReleased) {
    this->lifecycle_state_ = LifecycleState::kStopping;
  }
  this->power_on_ = false;
  this->last_power_on_delay_ms_ = 0;
  this->set_power_rail_(false);
  this->set_cs_inactive_();
}

void Pixoo64Panel::ReleaseResources_() {
  if (!this->OnOwnerTask_()) return;
  this->StopOperations_();
  this->release_power_rail_();

  bool spi_device_released = !this->spi_device_added_;
  if (this->spi_device_added_) {
    const esp_err_t error = spi_bus_remove_device(this->panel_spi_);
    if (error != ESP_OK) {
      LogIdfFailure("remove panel SPI device", error);
    } else {
      this->panel_spi_ = nullptr;
      this->spi_device_added_ = false;
      spi_device_released = true;
    }
  }
  if (this->spi_bus_initialized_ && spi_device_released) {
    const esp_err_t error = spi_bus_free(SPI2_HOST);
    if (error != ESP_OK) {
      LogIdfFailure("free panel SPI bus", error);
    } else {
      this->spi_bus_initialized_ = false;
    }
  }
  if (this->uart_driver_installed_) {
    const esp_err_t error = uart_driver_delete(kPanelUartPort);
    if (error != ESP_OK) {
      LogIdfFailure("delete panel UART driver", error);
    } else {
      this->uart_driver_installed_ = false;
    }
  }
  this->release_transfer_buffers_();

  // Keep CS high and the power gate low as GPIO outputs until reset.
  if (!this->spi_device_added_ && !this->spi_bus_initialized_ &&
      !this->uart_driver_installed_ && !this->transfer_storage_acquired_ &&
      !this->power_timer_configured_) {
    if (this->lifecycle_state_ != LifecycleState::kFailed)
      this->lifecycle_state_ = LifecycleState::kReleased;
    this->resources_released_.store(true, std::memory_order_release);
  }
}

bool Pixoo64Panel::allocate_transfer_buffers_() {
  this->release_transfer_buffers_();
  this->full_transaction_size_ = pixoo::kFullFrameWireBytes;
  this->continuation_size_ = pixoo::kFullFrameContinuationBytes;
  this->full_transaction_ = static_cast<uint8_t *>(
      heap_caps_malloc(this->full_transaction_size_, kPanelDmaCaps));
  this->continuation_ = static_cast<uint8_t *>(
      heap_caps_malloc(this->continuation_size_, kPanelDmaCaps));
  this->transactions_ = static_cast<spi_transaction_t *>(heap_caps_calloc(5, sizeof(spi_transaction_t), kPanelDmaCaps));
  if (this->transactions_ == nullptr || this->full_transaction_ == nullptr || this->continuation_ == nullptr ||
      !IsDmaAligned(this->full_transaction_) ||
      !IsDmaAligned(this->continuation_) ||
      !this->output_.ConfigureCapacity(pixoo::kFramePayloadBytes)) {
    this->release_transfer_buffers_();
    return false;
  }
  this->transfer_storage_acquired_ = true;
  return true;
}

void Pixoo64Panel::release_transfer_buffers_() {
  if (this->queued_ != this->reaped_) this->transport_fatal_();
  heap_caps_free(this->transactions_);
  this->transactions_ = nullptr;
  if (this->full_transaction_ != nullptr)
    heap_caps_free(this->full_transaction_);
  if (this->continuation_ != nullptr)
    heap_caps_free(this->continuation_);
  this->full_transaction_ = nullptr;
  this->full_transaction_size_ = 0;
  this->continuation_ = nullptr;
  this->continuation_size_ = 0;
  if (this->transfer_storage_acquired_)
    this->output_.ConfigureCapacity(0);
  this->transfer_storage_acquired_ = false;
}

void Pixoo64Panel::setup() {
  if (this->power_pin_ != kPanelPowerPin) {
    LogIdfFailure("validate panel power GPIO", ESP_ERR_INVALID_ARG);
    this->mark_failed();
    return;
  }
  const esp_err_t error = this->drive_power_gpio_low_();
  this->power_gpio_ready_ = error == ESP_OK;
  if (!this->power_gpio_ready_) {
    LogIdfFailure("drive panel power GPIO low", error);
    this->mark_failed();
  }
}

bool Pixoo64Panel::WorkerSetup() {
  TaskHandle_t current = xTaskGetCurrentTaskHandle();
  TaskHandle_t expected = nullptr;
  if (current == nullptr || !this->owner_task_.compare_exchange_strong(expected, current, std::memory_order_acq_rel)) return false;
  this->resources_released_.store(false, std::memory_order_release);
  this->lifecycle_state_ = LifecycleState::kSettingUp;

  if (!this->setup_power_rail_()) return false;

  const esp_reset_reason_t reset_reason = esp_reset_reason();
  ESP_LOGI(TAG, "reset reason: %s (%d)", ResetReasonName(reset_reason),
           static_cast<int>(reset_reason));

  esp_err_t error = gpio_set_level(static_cast<gpio_num_t>(this->spi_cs_pin_), 1);
  if (error != ESP_OK) {
    this->FailSetup_("latch panel SPI CS inactive", error);
    return false;
  }
  error = gpio_set_direction(static_cast<gpio_num_t>(this->spi_cs_pin_),
                             GPIO_MODE_OUTPUT);
  if (error != ESP_OK) {
    this->FailSetup_("configure panel SPI CS GPIO", error);
    return false;
  }
  this->cs_gpio_configured_ = true;
  if (!this->set_cs_inactive_()) {
    this->FailSetup_("drive panel SPI CS inactive", ESP_FAIL);
    return false;
  }

  if (!this->allocate_transfer_buffers_()) {
    this->FailSetup_("allocate retained panel transfer storage",
                     ESP_ERR_NO_MEM);
    return false;
  }

  spi_bus_config_t bus_config = {};
  bus_config.mosi_io_num = this->spi_mosi_pin_;
  bus_config.miso_io_num = -1;
  bus_config.sclk_io_num = this->spi_sclk_pin_;
  bus_config.quadwp_io_num = -1;
  bus_config.quadhd_io_num = -1;
  bus_config.max_transfer_sz = 12544;
  error = spi_bus_initialize(SPI2_HOST, &bus_config, SPI_DMA_CH_AUTO);
  if (error != ESP_OK) {
    this->FailSetup_("initialize panel SPI bus", error);
    return false;
  }
  this->spi_bus_initialized_ = true;

  spi_device_interface_config_t device_config = {};
  device_config.clock_speed_hz = static_cast<int>(this->spi_clock_hz_);
  device_config.mode = 0;
  device_config.spics_io_num = -1;
  device_config.queue_size = 5;
  device_config.post_cb = &Pixoo64Panel::spi_post_callback_;
  error = spi_bus_add_device(SPI2_HOST, &device_config, &this->panel_spi_);
  if (error != ESP_OK) {
    this->FailSetup_("add panel SPI device", error);
    return false;
  }
  this->spi_device_added_ = true;

  uart_config_t uart_config = {};
  uart_config.baud_rate = static_cast<int>(this->uart_baud_);
  uart_config.data_bits = UART_DATA_8_BITS;
  uart_config.parity = UART_PARITY_DISABLE;
  uart_config.stop_bits = UART_STOP_BITS_1;
  uart_config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  uart_config.source_clk = UART_SCLK_APB;
  error = uart_driver_install(kPanelUartPort, 256, 0, 0, nullptr, 0);
  if (error != ESP_OK) {
    this->FailSetup_("install panel UART driver", error);
    return false;
  }
  this->uart_driver_installed_ = true;

  error = uart_param_config(kPanelUartPort, &uart_config);
  if (error != ESP_OK) {
    this->FailSetup_("configure panel UART", error);
    return false;
  }
  error = uart_set_pin(kPanelUartPort, UART_PIN_NO_CHANGE, this->uart_rx_pin_,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
  if (error != ESP_OK) {
    this->FailSetup_("set panel UART RX pin", error);
    return false;
  }

  this->power_on_ = false;
  this->last_power_on_delay_ms_ = 0;
  this->panel_version_seen_ = false;
  this->lifecycle_state_ = LifecycleState::kReady;
  ESP_LOGI(TAG, "panel transport ready");
  return true;
}

void Pixoo64Panel::loop() {
  if (this->worker_failed_.load(std::memory_order_acquire) && !this->is_failed()) this->mark_failed();
}
void Pixoo64Panel::WorkerLoop() {
  if (!this->OnOwnerTask_()) return;
  this->reap_frame_(false);
  if (this->IsOperational_() && this->uart_driver_installed_) this->poll_panel_uart_();
}
void Pixoo64Panel::on_shutdown() {}
bool Pixoo64Panel::teardown() { return this->resources_released_.load(std::memory_order_acquire); }
void Pixoo64Panel::on_powerdown() {}
void Pixoo64Panel::WorkerShutdown() { if (this->OnOwnerTask_()) this->ReleaseResources_(); }

void Pixoo64Panel::poll_panel_uart_() {
  uint8_t byte;
  while (uart_read_bytes(kPanelUartPort, &byte, 1, 0) == 1) {
    pixoo::PanelUartFrame frame;
    if (!this->panel_uart_.Feed(byte, &frame))
      continue;
    if (frame.cmd == static_cast<uint8_t>(pixoo::Cmd::kInit) &&
        frame.payload_size == 4) {
      ESP_LOGI(TAG, "panel ledboard version: %02x %02x %02x %02x",
               frame.payload[0], frame.payload[1], frame.payload[2],
               frame.payload[3]);
      this->panel_version_seen_ = true;
    } else {
      ESP_LOGD(TAG, "panel UART frame: cmd=0x%02x len=%u", frame.cmd,
               static_cast<unsigned>(frame.payload_size));
    }
  }
}

void Pixoo64Panel::SetPower(bool on) {
  if (!this->OnOwnerTask_() || !this->IsOperational_())
    return;

  if (on == this->power_on_) {
    this->last_power_on_delay_ms_ = 0;
    return;
  }

  if (!on && !this->reap_frame_(true)) return;
  if (on) {
    const uint32_t start_ms = millis();
    this->last_power_on_delay_ms_ = 0;
    if (!this->soft_start_rail_())
      return;
    this->last_power_on_delay_ms_ = millis() - start_ms;
  } else {
    if (!this->set_power_rail_(false))
      return;
    this->last_power_on_delay_ms_ = 0;
  }
  this->power_on_ = on;
  ESP_LOGI(TAG, "panel power %s", on ? "on" : "off");
}

bool Pixoo64Panel::Initialize() {
  if (!this->OnOwnerTask_() || !this->IsOperational_() || this->panel_spi_ == nullptr ||
      !this->power_on_ || this->full_transaction_ == nullptr ||
      this->continuation_ == nullptr || !this->reap_frame_(true)) {
    return false;
  }
  const uint8_t init_payload[] = {0x00};
  const uint8_t white_balance_payload[] = {56, 56, 56};
  if (!this->send_control_transaction_(pixoo::Cmd::kInit, init_payload,
                                       sizeof(init_payload)))
    return false;
  if (!this->send_control_transaction_(pixoo::Cmd::kWhiteBalance,
                                       white_balance_payload,
                                       sizeof(white_balance_payload)))
    return false;
  this->output_.Reset();
  ESP_LOGI(TAG, "panel initialized");
  return true;
}

void Pixoo64Panel::SetBrightness(float brightness) {
  if (!this->OnOwnerTask_() || !this->IsOperational_())
    return;

  if (!std::isfinite(brightness) || brightness < 0.0f)
    brightness = 0.0f;
  if (brightness > 1.0f)
    brightness = 1.0f;
  this->brightness_ = brightness;
}

bool Pixoo64Panel::Present(pixoo::FrameView frame, bool force) {
  if (!this->OnOwnerTask_() || !this->IsOperational_() || this->panel_spi_ == nullptr ||
      !this->power_on_ || this->full_transaction_ == nullptr ||
      this->continuation_ == nullptr || frame.data == nullptr ||
      frame.size != static_cast<size_t>(pixoo::kFramePayloadBytes))
    return false;

  if (!this->reap_frame_(force)) return false;
  if (this->queued_ != this->reaped_) {
    if (!force) ++this->transport_counters_.busy_drops;
    return false;
  }
  uint8_t *const payload = this->full_transaction_ + 4;
  if (!this->output_.Prepare(frame.data, frame.size, this->brightness_,
                             millis(), kMaxFrameIntervalMs, payload,
                             this->full_transaction_size_ - 4, force))
    return true;

  const size_t transaction_size =
      pixoo::EncodeFullFrameTo(payload, frame.size, this->full_transaction_,
                               this->full_transaction_size_);
  const size_t continuation_size = pixoo::EncodeContinuationTo(
      transaction_size, true, this->continuation_, this->continuation_size_);
  const bool presented =
      transaction_size == this->full_transaction_size_ &&
      continuation_size == this->continuation_size_ && this->queue_frame_() &&
      (!force || this->reap_frame_(true));
  if (!presented)
    this->output_.Reset();
  return presented;
}

esp_err_t Pixoo64Panel::drive_power_gpio_low_() {
  const auto pin = static_cast<gpio_num_t>(this->power_pin_);
  const esp_err_t error = gpio_set_level(pin, 0);
  if (error != ESP_OK) return error;
  esp_rom_gpio_connect_out_signal(pin, SIG_GPIO_OUT_IDX, false, false);
  gpio_config_t config{};
  config.pin_bit_mask = 1ULL << pin;
  config.mode = GPIO_MODE_OUTPUT;
  return gpio_config(&config);
}

bool Pixoo64Panel::setup_power_rail_() {
  if (!this->power_gpio_ready_ || this->power_channel_ != kPanelPowerChannel ||
      this->power_frequency_hz_ != kPanelPowerFrequencyHz ||
      this->soft_start_period_ms_ == 0 || this->soft_start_period_ms_ > 100 ||
      this->soft_start_duration_ms_ < this->soft_start_period_ms_ ||
      this->soft_start_duration_ms_ > 1000) {
    this->FailSetup_("validate panel power binding", ESP_ERR_INVALID_ARG);
    return false;
  }
  ledc_timer_config_t timer{};
  timer.speed_mode = kPowerSpeed;
  timer.timer_num = kPowerTimer;
  timer.duty_resolution = kPowerResolution;
  timer.freq_hz = this->power_frequency_hz_;
  timer.clk_cfg = LEDC_USE_APB_CLK;
  esp_err_t error = ledc_timer_config(&timer);
  if (error != ESP_OK) {
    this->FailSetup_("configure panel power timer", error);
    return false;
  }
  this->power_timer_configured_ = true;

  ledc_channel_config_t channel{};
  channel.gpio_num = this->power_pin_;
  channel.speed_mode = kPowerSpeed;
  channel.channel = kPowerChannel;
  channel.timer_sel = kPowerTimer;
  channel.duty = 0;
  error = ledc_channel_config(&channel);
  if (error != ESP_OK) {
    this->FailSetup_("configure panel power channel", error);
    return false;
  }
  this->power_channel_configured_ = true;
  return true;
}

void Pixoo64Panel::release_power_rail_() {
  if (!this->power_timer_configured_) return;
  // Route the low GPIO latch before deconfiguring the timer that fed the pin.
  esp_err_t error = this->drive_power_gpio_low_();
  if (error != ESP_OK) {
    LogIdfFailure("restore panel power GPIO low", error);
    return;
  }
  this->power_channel_configured_ = false;
  error = ledc_timer_pause(kPowerSpeed, kPowerTimer);
  if (error == ESP_OK) {
    ledc_timer_config_t timer{};
    timer.speed_mode = kPowerSpeed;
    timer.timer_num = kPowerTimer;
    timer.deconfigure = true;
    error = ledc_timer_config(&timer);
  }
  if (error == ESP_OK) {
    this->power_timer_configured_ = false;
  } else {
    LogIdfFailure("release panel power timer", error);
  }
}

bool Pixoo64Panel::set_power_rail_(bool on) {
  if (!this->power_channel_configured_) return false;
  const esp_err_t error = ledc_stop(kPowerSpeed, kPowerChannel, on ? 1 : 0);
  if (error == ESP_OK) return true;
  this->fail_power_rail_("latch panel power channel", error);
  return false;
}

void Pixoo64Panel::fail_power_rail_(const char *operation, esp_err_t error) {
  LogIdfFailure(operation, error);
  const esp_err_t low_error = this->drive_power_gpio_low_();
  if (low_error != ESP_OK) {
    LogIdfFailure("force panel power GPIO low", low_error);
    esp_restart();
    std::abort();
  }
  this->power_on_ = false;
  this->last_power_on_delay_ms_ = 0;
  this->lifecycle_state_ = LifecycleState::kFailed;
  this->worker_failed_.store(true, std::memory_order_release);
}

bool Pixoo64Panel::set_cs_inactive_() {
  if (!this->cs_gpio_configured_)
    return false;
  const esp_err_t error =
      gpio_set_level(static_cast<gpio_num_t>(this->spi_cs_pin_), 1);
  if (error != ESP_OK) {
    LogIdfFailure("drive panel SPI CS inactive", error);
    return false;
  }
  return true;
}

bool Pixoo64Panel::soft_start_rail_() {
  if (!this->set_power_rail_(false)) return false;
  uint32_t elapsed_ms = 0;
  while (elapsed_ms < this->soft_start_duration_ms_) {
    const uint32_t remaining_ms = this->soft_start_duration_ms_ - elapsed_ms;
    const uint32_t step_ms = this->soft_start_period_ms_ < remaining_ms
                                 ? this->soft_start_period_ms_
                                 : remaining_ms;
    // Ensure the first wait is not shortened by starting partway through a tick.
    if (elapsed_ms == 0) {
      delay(step_ms);
    } else {
      const TickType_t ticks = pdMS_TO_TICKS(step_ms);
      vTaskDelay(ticks != 0 ? ticks : 1);
    }
    elapsed_ms += step_ms;
    if (elapsed_ms == this->soft_start_duration_ms_) break;
    const uint32_t duty = (elapsed_ms * kPowerPeriodTicks + this->soft_start_duration_ms_ / 2) /
                          this->soft_start_duration_ms_;
    esp_err_t error = ledc_set_duty(kPowerSpeed, kPowerChannel, duty);
    if (error == ESP_OK) error = ledc_update_duty(kPowerSpeed, kPowerChannel);
    if (error != ESP_OK) {
      this->fail_power_rail_("step panel power ramp", error);
      return false;
    }
  }

  // Hold a static high level after the ramp rather than encoding full duty.
  return this->set_power_rail_(true);
}

void Pixoo64Panel::dump_config() {
  ESP_LOGCONFIG(TAG, "Pixoo64 panel adapter:");
  ESP_LOGCONFIG(TAG, "  SPI: MOSI GPIO%d, SCLK GPIO%d, CS GPIO%d at %lu Hz",
                this->spi_mosi_pin_, this->spi_sclk_pin_, this->spi_cs_pin_,
                static_cast<unsigned long>(this->spi_clock_hz_));
  ESP_LOGCONFIG(TAG, "  Panel UART: RX GPIO%d at %lu baud (receive-only)",
                this->uart_rx_pin_,
                static_cast<unsigned long>(this->uart_baud_));
  ESP_LOGCONFIG(TAG, "  Panel soft-start: %lu ms over %lu ms periods",
                static_cast<unsigned long>(this->soft_start_duration_ms_),
                static_cast<unsigned long>(this->soft_start_period_ms_));
  ESP_LOGCONFIG(TAG, "  Panel power rail: GPIO%d, LEDC channel %lu at %lu Hz",
                this->power_pin_, static_cast<unsigned long>(this->power_channel_),
                static_cast<unsigned long>(this->power_frequency_hz_));
}

void IRAM_ATTR Pixoo64Panel::spi_post_callback_(spi_transaction_t *transaction) {
  auto *self = static_cast<Pixoo64Panel *>(transaction->user);
  if (self != nullptr)
    self->completion_gpio_error_ = gpio_set_level(static_cast<gpio_num_t>(self->spi_cs_pin_), 1);
}

[[noreturn]] void Pixoo64Panel::transport_fatal_() {
  ESP_LOGE(TAG, "panel SPI ownership lost; restarting");
  esp_restart();
  std::abort();
}

bool Pixoo64Panel::reap_frame_(bool wait) {
  while (this->reaped_ < this->queued_) {
    spi_transaction_t *result = nullptr;
    const esp_err_t error = spi_device_get_trans_result(
        this->panel_spi_, &result, wait ? pdMS_TO_TICKS(1000) : 0);
    if (error == ESP_ERR_TIMEOUT && !wait) return true;
    if (error != ESP_OK || result != &this->transactions_[this->reaped_]) this->transport_fatal_();
    ++this->reaped_;
  }
  if (this->queued_ == 5) {
    this->queued_ = this->reaped_ = 0;
    if (this->completion_gpio_error_ != ESP_OK) {
      this->set_cs_inactive_();
      this->power_on_ = false;
      this->set_power_rail_(false);
      this->output_.Reset();
      this->lifecycle_state_ = LifecycleState::kFailed;
      this->worker_failed_.store(true, std::memory_order_release);
      return false;
    }
    ++this->transport_counters_.completed_frames;
  }
  return true;
}

bool Pixoo64Panel::queue_frame_() {
  const uint8_t *const buffers[] = {this->full_transaction_, this->full_transaction_ + 4096,
      this->full_transaction_ + 8192, this->full_transaction_ + 12288, this->continuation_};
  const size_t sizes[] = {4096, 4096, 4096, 5, 240};
  this->queued_ = this->reaped_ = 0;
  this->completion_gpio_error_ = ESP_OK;
  const esp_err_t select_error = gpio_set_level(static_cast<gpio_num_t>(this->spi_cs_pin_), 0);
  if (select_error != ESP_OK) {
    LogIdfFailure("assert panel SPI CS", select_error);
    if (!this->set_cs_inactive_()) {
      this->power_on_ = false;
      this->set_power_rail_(false);
      this->lifecycle_state_ = LifecycleState::kFailed;
      this->worker_failed_.store(true, std::memory_order_release);
    }
    return false;
  }
  for (size_t i = 0; i < 5; ++i) {
    auto &transaction = this->transactions_[i];
    transaction = {};
    transaction.flags = SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL;
    transaction.length = sizes[i] * 8;
    transaction.tx_buffer = buffers[i];
    transaction.user = i == 4 ? this : nullptr;
    const esp_err_t error = spi_device_queue_trans(this->panel_spi_, &transaction, 0);
    if (error != ESP_OK) {
      LogIdfFailure("queue panel SPI bytes", error);
      this->reap_frame_(true);
      this->queued_ = this->reaped_ = 0;
      if (!this->set_cs_inactive_()) {
        this->power_on_ = false;
        this->set_power_rail_(false);
        this->lifecycle_state_ = LifecycleState::kFailed;
        this->worker_failed_.store(true, std::memory_order_release);
      }
      this->output_.Reset();
      return false;
    }
    ++this->queued_;
  }
  return true;
}

bool Pixoo64Panel::send_bytes_(const uint8_t *bytes, size_t size) {
  if (!this->IsOperational_() || this->panel_spi_ == nullptr)
    return false;
  while (size != 0) {
    const size_t chunk = size > 4096 ? 4096 : size;
    spi_transaction_t transaction = {};
    transaction.length = chunk * 8;
    transaction.tx_buffer = bytes;
    const esp_err_t error =
        spi_device_transmit(this->panel_spi_, &transaction);
    if (error != ESP_OK) {
      LogIdfFailure("transmit panel SPI bytes", error);
      return false;
    }
    bytes += chunk;
    size -= chunk;
  }
  return true;
}

bool Pixoo64Panel::send_transaction_(const uint8_t *frame, size_t frame_size,
                                     const uint8_t *continuation,
                                     size_t continuation_size) {
  if (!this->IsOperational_() || frame == nullptr || frame_size == 0 ||
      (continuation_size != 0 && continuation == nullptr))
    return false;
  const esp_err_t select_error =
      gpio_set_level(static_cast<gpio_num_t>(this->spi_cs_pin_), 0);
  if (select_error != ESP_OK) {
    LogIdfFailure("assert panel SPI CS", select_error);
    this->set_cs_inactive_();
    this->power_on_ = false;
    this->set_power_rail_(false);
    this->output_.Reset();
    this->lifecycle_state_ = LifecycleState::kFailed;
    this->worker_failed_.store(true, std::memory_order_release);
    return false;
  }
  const bool sent = this->send_bytes_(frame, frame_size) &&
                    (continuation_size == 0 ||
                     this->send_bytes_(continuation, continuation_size));
  const bool deselected = this->set_cs_inactive_();
  if (!sent)
    ESP_LOGW(TAG, "panel SPI transfer failed");
  if (!deselected) {
    this->power_on_ = false;
    this->set_power_rail_(false);
    this->output_.Reset();
    this->lifecycle_state_ = LifecycleState::kFailed;
    this->worker_failed_.store(true, std::memory_order_release);
  }
  return sent && deselected;
}

bool Pixoo64Panel::send_control_transaction_(pixoo::Cmd cmd,
                                             const uint8_t *payload,
                                             size_t payload_size) {
  if (!this->IsOperational_() || !this->reap_frame_(true))
    return false;
  const size_t frame_size =
      pixoo::EncodeFrameTo(cmd, payload, payload_size, this->full_transaction_,
                           this->full_transaction_size_);
  if (frame_size == 0)
    return false;
  const size_t continuation_size = pixoo::EncodeContinuationTo(
      frame_size, false, this->continuation_, this->continuation_size_);
  if (continuation_size == 0 && frame_size < pixoo::kControlDmaTarget &&
      pixoo::kControlDmaTarget - frame_size >= pixoo::kMinFrameBytes)
    return false;
  return this->send_transaction_(this->full_transaction_, frame_size,
                                 this->continuation_, continuation_size);
}

}  // namespace esphome::pixoo64
