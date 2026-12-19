#pragma once

#include <atomic>
#include <vector>

#include "esphome/components/select/select.h"
#include "esphome/core/component.h"
#include "weather_source.h"

namespace esphome::pixoo64::adapters {

class WeatherProvider : public pixoo::WeatherSource {
 public:
  // Main task only. Deactivation invalidates cached and in-flight work.
  virtual void SetActive(bool active) = 0;
  bool HasData() const override { return ReadSnapshot().available; }
  pixoo::WeatherData Data() const override { return ReadSnapshot().data; }
  pixoo::WeatherSnapshot ReadSnapshot() const override = 0;
};

class WeatherRouter final : public Component, public pixoo::WeatherSource {
 public:
  void set_provider(select::Select *provider) { provider_ = provider; }
  void add_source(WeatherProvider *source) { sources_.push_back(source); }
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI - 2; }
  void setup() override {
    provider_->add_on_state_callback([this](size_t index) { Select_(index); });
    Select_(provider_->active_index().value_or(0));
  }
  void RequestRefresh() override {
    if (auto *source = active_.load()) source->RequestRefresh();
  }
  pixoo::WeatherSnapshot ReadSnapshot() const override {
    auto *source = active_.load();
    return source ? source->ReadSnapshot() : pixoo::WeatherSnapshot{};
  }
  bool HasData() const override { return ReadSnapshot().available; }
  pixoo::WeatherData Data() const override { return ReadSnapshot().data; }

 private:
  void Select_(size_t index) {
    if (index >= sources_.size() || sources_[index] == active_.load()) return;
    if (auto *previous = active_.exchange(nullptr)) previous->SetActive(false);
    sources_[index]->SetActive(true);
    active_.store(sources_[index]);
  }
  select::Select *provider_{nullptr};
  std::vector<WeatherProvider *> sources_;
  std::atomic<WeatherProvider *> active_{nullptr};
};

}  // namespace esphome::pixoo64::adapters
