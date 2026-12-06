#pragma once

#include <cstdio>
#include <vector>

#include "esphome/components/light/light_output.h"
#include "esphome/components/light/light_state.h"
#include "light_entity_sync.h"
#include "light_state_publication_guard.h"

namespace esphome::pixoo64_render_test {

inline int RunLightEntitySyncTest() {
  struct TestLight final : light::LightOutput,
                           light::LightRemoteValuesListener,
                           light::LightTargetStateReachedListener {
    light::LightState state{this};
    pixoo64::LightEntitySync sync;
    pixoo::LightStatePublicationGuard guard;
    std::vector<bool> brightness_intents;

    light::LightTraits get_traits() override {
      light::LightTraits traits;
      traits.set_supported_color_modes({light::ColorMode::BRIGHTNESS});
      return traits;
    }
    void write_state(light::LightState *) override {}
    pixoo::LightState read() const {
      return {state.remote_values.is_on(), state.remote_values.get_brightness()};
    }
    void publish(pixoo::LightState value) {
      guard.Expect(value);
      state.make_call().set_state(value.on).set_brightness(value.brightness)
          .set_transition_length(0).set_save(false).perform();
    }
    void on_light_remote_values_update() override {
      const auto value = read();
      const bool called = state.called_since_clear();
      state.clear_called();
      const auto intent = sync.ObserveRemote(value, called, [this](pixoo::LightState previous) { publish(previous); });
      if (!guard.ConsumeIfExpected(value) && intent) brightness_intents.push_back(*intent);
    }
    void on_light_target_state_reached() override {
      sync.TargetReached(state.is_transitioning(), state.called_since_clear());
    }
  } test;
  auto &state = test.state;
  state.set_save_enabled(false);
  state.set_default_transition_length(0);
  state.make_call().set_state(true).set_brightness(.4f).perform();
  state.clear_called();
  test.sync.Restore(test.read());
  state.add_remote_values_listener(&test);
  state.add_target_state_reached_listener(&test);

  // Solar has published .2f, but the configured manual brightness is .4f.
  test.publish({true, .2f});
  // Native API LightCommandRequest passes flash length to this same LightCall.
  state.make_call().set_state(false).set_brightness(0.0f).set_flash_length(1000).perform();
  bool valid = !state.is_transitioning() && test.read().on && test.read().brightness == .2f &&
               test.brightness_intents.empty();
  // Even a flash at the exact published level must be canceled.
  state.make_call().set_flash_length(1000).perform();
  valid &= !state.is_transitioning() && test.brightness_intents.empty();

  state.turn_off().perform();
  valid &= !test.read().on && test.read().brightness == .2f &&
           test.brightness_intents == std::vector<bool>{false};
  state.turn_on().perform();
  valid &= test.read().on && test.read().brightness == .2f &&
           test.brightness_intents == (std::vector<bool>{false, false});

  // A real adjustment matching a rejected flash level still takes manual control.
  state.make_call().set_brightness(.9f).set_flash_length(1000).perform();
  state.make_call().set_brightness(.9f).set_transition_length(1000).perform();
  valid &= state.is_transitioning() && test.read().brightness == .9f &&
           test.brightness_intents == (std::vector<bool>{false, false, true});
  state.make_call().set_brightness(.7f).set_flash_length(1000).perform();
  state.loop();
  valid &= !state.is_transitioning() && test.read().brightness == .9f &&
           test.brightness_intents == (std::vector<bool>{false, false, true});
  std::printf("render test: %s native light flash rejection and manual intent\n", valid ? "ok" : "FAILED");
  return valid ? 0 : 1;
}

}  // namespace esphome::pixoo64_render_test
