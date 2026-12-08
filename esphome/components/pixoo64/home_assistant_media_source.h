#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "artwork_fetch_policy.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/preferences.h"
#include "now_playing_config.h"
#include "now_playing_source.h"
#include "playback_session.h"
#include "snapshot_buffer.h"

namespace esphome::api {
class APIServer;
}
namespace esphome::time {
class RealTimeClock;
}
namespace esphome::http_request {
class HttpRequestComponent;
}

namespace esphome::pixoo64::adapters {

class HttpRequestGate;
namespace http_body {
class HeapBuffer;
}

class HomeAssistantMediaSource final
    : public Component,
      public pixoo::now_playing::NowPlayingSource,
      private pixoo::now_playing::PlaybackSession::Ports {
public:
  HomeAssistantMediaSource();
  ~HomeAssistantMediaSource() override;
  void setup() override;
  void loop() override;
  void on_shutdown() override;
  bool teardown() override;
  float get_setup_priority() const override {
    return setup_priority::BEFORE_CONNECTION + 1.0f;
  }

  void set_api_server(api::APIServer *api_server) {
    this->api_server_ = api_server;
  }
  void set_clock(time::RealTimeClock *clock) { this->clock_ = clock; }
  void set_http_request(http_request::HttpRequestComponent *http) {
    this->http_ = http;
  }
  void set_http_request_gate(HttpRequestGate *gate) { this->http_gate_ = gate; }

  bool Configure(const std::string &entity_id,
                 const std::string &home_assistant_url);
  bool Clear();
  void OnApiClientConnected(const std::string &client_info);

  pixoo::now_playing::NowPlayingData Data() const override;
  bool SnapshotSettled() const override;
  pixoo::now_playing::NowPlayingSnapshot ReadSnapshot() const override;
  void SetArtworkEligible(bool eligible, uint32_t now_ms) override;
  bool CopyArtwork(uint64_t expected_identity, uint32_t expected_revision,
                   uint16_t *destination,
                   size_t destination_count) const override;

private:
  uint32_t NowMs() const override;
  std::optional<int64_t> UtcSeconds() const override;
  void PublishSnapshot(const pixoo::now_playing::NowPlayingSnapshot &snapshot) override;
  std::optional<uint64_t> SelectArtwork(std::string_view reference) override;
  void ClearArtwork() override;
  void ResetArtworkRetry() override;
  void RequestFields(const pixoo::now_playing::PlaybackField *fields, size_t count) override;

  void RegisterSubscriptions_();
  void ConsumeArtworkVisibility_();
  bool SaveAndSync_(const now_playing_config::ConfigRecord &record);
  bool PersistAtomically_(const now_playing_config::ConfigRecord &next);
  void ObserveArtworkCompletion_(uint32_t now_ms);
  void ApplyArtworkCompletion_(uint32_t now_ms);
  void ScheduleArtwork_(uint32_t now_ms);
  void FetchArtworkJob_();
  void DecodeArtworkJob_();
  http_body::HeapBuffer FetchArtwork_(const char *url, size_t url_size,
                                     uint32_t generation, size_t &encoded_size);

  api::APIServer *api_server_{nullptr};
  time::RealTimeClock *clock_{nullptr};
  http_request::HttpRequestComponent *http_{nullptr};
  HttpRequestGate *http_gate_{nullptr};
  ESPPreferenceObject preference_{};
  now_playing_config::ConfigRecord record_{};
  async::SnapshotBuffer<pixoo::now_playing::NowPlayingSnapshot> snapshot_{};
  pixoo::now_playing::PlaybackSession session_{*this};
  char desired_artwork_url_[now_playing_config::kMaxResolvedArtworkUrlBytes +
                            1]{};
  uint16_t desired_artwork_url_size_{0};
  bool configured_{false};
  bool subscriptions_registered_{false};
  uint32_t config_revision_{0};
  uint64_t desired_artwork_identity_{0};
  artwork::FetchPolicy artwork_fetch_policy_{};

  struct Impl;
  Impl *impl_{nullptr};
};

template <typename... Ts>
class NowPlayingConfigureAction final : public Action<Ts...> {
public:
  explicit NowPlayingConfigureAction(HomeAssistantMediaSource *parent)
      : parent_(parent) {}
  TEMPLATABLE_VALUE(std::string, entity_id)
  TEMPLATABLE_VALUE(std::string, home_assistant_url)
  void play(const Ts &...x) override {
    this->parent_->Configure(this->entity_id_.value(x...),
                             this->home_assistant_url_.value(x...));
  }

private:
  HomeAssistantMediaSource *parent_;
};

template <typename... Ts>
class NowPlayingClearAction final : public Action<Ts...> {
public:
  explicit NowPlayingClearAction(HomeAssistantMediaSource *parent)
      : parent_(parent) {}
  void play(const Ts &...x) override {
    (void)sizeof...(x);
    this->parent_->Clear();
  }

private:
  HomeAssistantMediaSource *parent_;
};

} // namespace esphome::pixoo64::adapters
