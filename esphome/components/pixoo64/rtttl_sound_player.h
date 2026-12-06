#pragma once

#include "esphome/components/rtttl/rtttl.h"
#include "esphome/components/switch/switch.h"
#include "esphome/core/component.h"
#include "pixoo_sound.h"

namespace esphome::pixoo64::adapters {

// The single concrete pixoo::SoundPlayer. This is the only firmware code that
// knows the tone backend (ESPHome's rtttl over the GPIO23 LEDC output): it owns
// the Sound->melody table and per-sound gain, and short-circuits when the
// persisted "Sounds enabled" switch is off. The main-task OTA barrier also
// uses this adapter to wait for the output to go quiet.
class RtttlSoundPlayer : public Component, public pixoo::SoundPlayer {
 public:
  void set_rtttl(rtttl::Rtttl *rtttl) { this->rtttl_ = rtttl; }
  void set_output(Component *output, uint8_t channel) {
    this->output_ = output;
    this->channel_ = channel;
  }
  // Optional mute gate; when set and off, Play() does nothing.
  void set_enable_switch(switch_::Switch *sw) { this->enable_switch_ = sw; }

  void Play(pixoo::Sound sound) override;
  void Stop() override;
  bool StopAndService();
  void on_shutdown() override;

 protected:
  rtttl::Rtttl *rtttl_{nullptr};
  Component *output_{nullptr};
  uint8_t channel_{0};
  switch_::Switch *enable_switch_{nullptr};
};

}  // namespace esphome::pixoo64::adapters
