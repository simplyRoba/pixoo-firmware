#pragma once

#include <array>
#include <memory>
#include <mutex>

#include "dashboard.h"
#include "ddp_frame.h"
#include "esphome/components/socket/socket.h"
#include "esphome/core/component.h"

namespace esphome::pixoo64::dashboard {

class DdpDashboard : public Dashboard, public Component {
 public:
  bool available() const override { return true; }
  void Render(display::Display &display) const override;
  void OnHide(uint32_t now_ms) override;
  void SetVisibleServices(bool enabled, uint32_t now_ms) override;
  void loop() override;
  void on_shutdown() override;
  bool active() const { std::lock_guard<std::mutex> lock(this->handoff_mutex_); return this->desired_active_; }

 protected:
  void Service_(uint32_t now_ms);
  void Stop_();
  std::unique_ptr<socket::Socket> listener_;

 private:
  struct HandoffStorage {
    std::array<std::array<uint8_t, pixoo::ddp::kFrameBytes>, 3> slots{};
  };
  struct HandoffStorageDeleter {
    void operator()(HandoffStorage *storage) const;
  };
  struct FrameStorageDeleter {
    void operator()(pixoo::ddp::FrameBuffer *storage) const;
  };
  bool EnsureFrameStorage_();
  bool OpenListener_(uint32_t now_ms);
  void ListenerFailed_(uint32_t now_ms);
  void CloseListener_();
  mutable std::mutex handoff_mutex_;
  bool desired_active_{false};
  uint32_t generation_{0};
  uint32_t applied_generation_{0};
  std::unique_ptr<HandoffStorage, HandoffStorageDeleter> handoff_;
  static constexpr size_t kNoSlot = 3;
  mutable size_t reader_index_{0};
  mutable size_t published_index_{kNoSlot};
  // Socket and assembly state belong to the main loop.
  bool active_{false};
  bool retry_pending_{false};
  uint32_t failed_at_ms_{0};
  bool allocation_attempted_{false};
  std::unique_ptr<pixoo::ddp::FrameBuffer, FrameStorageDeleter> frames_;
  std::array<uint8_t, pixoo::ddp::kMaxDatagramBytes + 1> receive_buffer_{};
};

}  // namespace esphome::pixoo64::dashboard
