"""Offline adapter reproduction: real extracted methods and content policy.

The fake API models initial/reconnect replay, sparse live state events, and
one-shot responses through the registered callbacks. Time is fixture-controlled;
artwork, workers, persistence, and networking are stubbed.
"""
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
ADAPTER = ROOT / 'esphome/components/pixoo64'
CORE = ROOT / 'pixoo_content'


def unique(pattern, text):
    matches = list(re.finditer(pattern, text, re.MULTILINE | re.DOTALL))
    if len(matches) != 1:
        raise AssertionError(f'Expected one match for {pattern!r}, got {len(matches)}')
    return matches[0]


def function(text, name):
    match = unique(r'^\w[^\n]*\b' + re.escape(name) + r'\s*\(', text)
    start = match.start()
    brace = text.find('{', match.end())
    if brace < 0:
        raise AssertionError(f'Missing body: {name}')
    depth = 0
    for i in range(brace, len(text)):
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
    raise AssertionError(f'Unterminated body: {name}')


PREAMBLE = r'''
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "metadata_policy.h"
#include "now_playing_source.h"
#include "now_playing_presentation.h"
using namespace pixoo::now_playing;
static uint32_t now_ms = 0;
static uint32_t millis() { return now_ms; }
struct ESPTime {
  int64_t timestamp;
  bool valid;
  bool is_valid() const { return valid; }
};
struct FakeClock {
  ESPTime now;
  ESPTime utcnow() const { return now; }
};
using StringRef = std::string;
#define ESP_LOGW(...) ((void) 0)
namespace api {
struct SubscribeHomeAssistantStateResponse {
  StringRef entity_id, attribute;
  bool once = false;
};
}
struct FakeClient {
  std::string name;
  bool authenticated = true;
  bool removed = false;
  using Message = api::SubscribeHomeAssistantStateResponse;
  std::vector<Message> outbound;
  bool is_authenticated() const { return authenticated; }
  bool is_marked_for_removal() const { return removed; }
  const char *get_name() const { return name.c_str(); }
  bool send_message(const Message &msg) { outbound.push_back(msg); return true; }
};
namespace api { using APIConnection = FakeClient; }
struct FakeAPI {
  struct Request { std::string attr; bool once; std::function<void(StringRef)> callback; };
  bool ha_connected = true, observer_connected = false, exists = false;
  std::string root_state = "playing";
  std::map<std::string, std::string> attributes;
  std::vector<Request> requests;
  FakeClient ha{"Home Assistant 2026.11.1"}, logs{"ESPHome Logs"}, observer{"State Observer"};
  FakeClient unauthenticated{"Home Assistant", false}, removed{"Home Assistant", true, true};
  size_t answered = 0;
  std::vector<FakeClient *> active_clients() {
    std::vector<FakeClient *> clients{&logs, &unauthenticated, &removed};
    if (observer_connected) clients.push_back(&observer);
    if (ha_connected) clients.push_back(&ha);
    return clients;
  }
  using Message = std::pair<std::string, std::string>;
  std::vector<Message> messages;
  std::optional<std::string> previous_root;
  std::map<std::string, std::string> previous_attributes;
  bool is_connected_with_state_subscription() { return ha_connected || observer_connected; }
  void add(const char*, const char* attr, std::function<void(StringRef)> cb, bool once) {
    requests.push_back({attr ? attr : "", once, cb});
  }
  void get_home_assistant_state(const char* e, const char* a, std::function<void(StringRef)> cb) { add(e,a,cb,true); }
  void subscribe_home_assistant_state(const char* e, const char* a, std::function<void(StringRef)> cb) { add(e,a,cb,false); }
  void send(const Request &r, const std::string &value) {
    messages.emplace_back(r.attr, value);
    r.callback(value);
  }
  void deliver(const Request &r) {
    if (!exists) return;
    if (r.attr.empty()) { send(r, root_state); return; }
    auto i = attributes.find(r.attr);
    if (i != attributes.end()) send(r, i->second);
  }
  void remember_state() {
    previous_root = exists ? std::optional(root_state) : std::nullopt;
    if (exists) previous_attributes = attributes;
    else previous_attributes.clear();
  }
  void sweep() {
    for (const auto &r : requests) deliver(r);
    remember_state();
  }
  void live() {
    // Core 2026.11.1 sends only changed, present subscription values, not removals.
    if (exists) {
      for (const auto &r : requests) {
        if (r.once) continue;
        if (r.attr.empty()) {
          if (previous_root != root_state) send(r, root_state);
        } else {
          const auto old = previous_attributes.find(r.attr);
          const auto current = attributes.find(r.attr);
          if (current != attributes.end() &&
              (old == previous_attributes.end() || old->second != current->second))
            send(r, current->second);
        }
      }
    }
    remember_state();
  }
  void root() { for (const auto &r : requests) if (!r.once && r.attr.empty()) deliver(r); }
  void answer_one_shots() {
    const size_t end = ha.outbound.size();
    while (answered < end) {
      const auto msg = ha.outbound[answered++];
      assert(msg.once && msg.entity_id == "media_player.synthetic");
      bool found = false;
      for (const auto &r : requests) {
        if (r.once || r.attr != msg.attribute) continue;
        assert(!found);
        found = true;
        deliver(r);
      }
      assert(found);
    }
  }
};
struct FetchPolicy { void ResetRetry() {} };
struct HomeAssistantMediaSource {
  // The declarations below are copied from the production header by the test.
'''

HARNESS = r'''
  FakeAPI *api_server_ = nullptr;
  FakeClock *clock_ = nullptr;
  struct { char entity_id[64] = "media_player.synthetic"; } record_;
  FetchPolicy artwork_fetch_policy_;
  void RegisterSubscriptions_(); void OnApiClientConnected(const std::string &);
  void BeginInitialSnapshot_();
  void CompleteInitialSnapshot_(); void MarkInitialField_(InitialField);
  void SetTransportConnected_(bool, uint32_t); void ResetState_(uint32_t);
  void loop(); bool SnapshotSettled() const; void UpdateSettled_();
  void ConsumeArtworkVisibility_() {}
  NowPlayingSnapshot current_snapshot_{};
  const NowPlayingData &published = current_snapshot_.data;
  bool setup_complete_{false};
  struct Buffer { NowPlayingSnapshot value{}; void Publish(const NowPlayingSnapshot &v) { value = v; } NowPlayingSnapshot Get() const { return value; } } snapshot_;
  NowPlayingSnapshot ReadSnapshot() const { return snapshot_.Get(); }
  void MarkUnsettled_();
  void OnSubscriptionRoot_(StringRef); void OnRoot_(StringRef);
  void OnRootState_(PlaybackState, uint32_t);
  void OnContentId_(StringRef); bool ObserveContentId_(const char *, size_t);
  void OnTitle_(StringRef); void OnArtist_(StringRef); void OnDuration_(StringRef);
  void OnPosition_(StringRef); void OnPositionUpdatedAt_(StringRef);
  void StagePosition_(double, uint32_t); void ClearPositionTracking_();
  // URL resolution and image work are outside this fixture's boundary.
  void OnEntityPicture_(StringRef v) {
    policy_.OnArtworkIdentity(!v.empty(), v.empty() ? 0 : picture_id(v), millis());
  }
  void ClearDesiredArtwork_() {}
  void ObserveArtworkCompletion_(uint32_t) {} void ScheduleArtwork_(uint32_t) {}
  void Publish_(const NowPlayingData &);
  void RequestMissingTrackFields_(const NowPlayingData &);
  static bool IsHomeAssistantClient_(std::string_view);
  api::APIConnection *FindHomeAssistantClient_() const;
  static uint64_t picture_id(const std::string &url) {
    return HashNowPlayingBytes(42, url.data(), url.size());
  }
  void artwork_ready() {
    assert(published.has_artwork_identity);
    if (published.artwork_availability == ArtworkAvailability::kPending) {
      NowPlayingData d;
      assert(policy_.CompleteArtwork(published.artwork_identity, published.artwork_revision,
                                     true, millis(), &d));
      Publish_(d);
    }
  }
};
'''

TESTS = r'''
static void available(FakeAPI &api) {
  api.exists = true;
  api.attributes = {{"friendly_name", "Example"}, {"supported_features", "1"},
    {"media_content_id", "synthetic-track-1"}, {"media_title", "Title"},
    {"media_artist", "Artist"}, {"media_duration", "120"},
    {"media_position", "5"}, {"media_position_updated_at", ""},
    {"entity_picture", "/synthetic-art"}};
}
static void init(HomeAssistantMediaSource &s, FakeAPI &api) {
  now_ms = 0; s.api_server_ = &api; s.configured_ = true; s.setup_complete_ = true;
  s.transport_connected_ = true; s.ResetState_(0); s.RegisterSubscriptions_();
  assert(api.requests.size() == 10);
  assert(api.requests.front().attr == "friendly_name" && api.requests.front().once);
  assert(api.requests.back().attr == "supported_features" && api.requests.back().once);
  for (size_t i = 1; i < 9; ++i) assert(!api.requests[i].once);
}
static void ready_art(HomeAssistantMediaSource &s) {
  now_ms += 1000; s.loop(); s.artwork_ready();
  assert(s.published.source_state == NowPlayingSourceState::kReady);
  assert(s.published.artwork_availability == ArtworkAvailability::kReady);
}
static void gate(HomeAssistantMediaSource &s, bool expected) {
  assert(s.SnapshotSettled() == expected);
  assert(NowPlayingPresentation::ReadyToShow(s.published, s.SnapshotSettled()) == expected);
}
static void normal() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.sweep(); assert(s.initial_snapshot_complete_);
  ready_art(s); gate(s,true);
  auto d = s.published;
  assert(!NowPlayingPresentation::ReadyToShow(d, false));
  d.artwork_availability = ArtworkAvailability::kPending;
  assert(!NowPlayingPresentation::ReadyToShow(d, true));
  d.artwork_availability = ArtworkAvailability::kFailed;
  assert(NowPlayingPresentation::ReadyToShow(d, true));
}
static void shared_artwork_url(bool explicit_id = true, bool missing = false) {
  FakeAPI api; HomeAssistantMediaSource s; available(api);
  if (!explicit_id) api.attributes.erase("media_content_id");
  init(s,api); api.sweep(); ready_art(s); gate(s,true);
  struct Cover : NowPlayingPresentationArtwork {
    NowPlayingData cached;
    int copies = 0;
    ArtworkAverage PreparePlaceholder(int8_t, uint64_t) override { assert(false); return {}; }
    bool CopyArtwork(int8_t, uint64_t id, uint32_t rev, ArtworkAverage &) override {
      ++copies;
      return id == cached.artwork_identity && rev == cached.artwork_revision;
    }
    bool EqualArtwork(int8_t, int8_t) const override { return true; }
  } cover;
  cover.cached = s.ReadSnapshot().data;
  NowPlayingPresentation view;
  assert(view.PrepareInitial(cover.cached, now_ms, cover));
  assert(std::string(view.Displayed().title.bytes) == "Title");
  api.messages.clear();

  if (explicit_id) api.attributes["media_content_id"] = "synthetic-track-2";
  api.attributes["media_title"] = "Second Title";
  if (missing) api.attributes.erase("entity_picture");
  api.live();
  std::vector<FakeAPI::Message> expected;
  if (explicit_id) expected.emplace_back("media_content_id", "synthetic-track-2");
  expected.emplace_back("media_title", "Second Title");
  assert(api.messages == expected);

  now_ms += kInitialSnapshotQuietMs; s.loop();
  assert(std::string(s.published.title.bytes) == "Second Title" && !s.published.artwork_known);
  const auto generation = s.published.media_generation;
  view.Update(s.ReadSnapshot().data, now_ms, cover);
  assert(std::string(view.Displayed().title.bytes) == "Title");
  api.answer_one_shots(); now_ms += kInitialSnapshotQuietMs; s.loop();
  view.Update(s.ReadSnapshot().data, now_ms, cover);
  now_ms += 1000; s.loop(); view.Update(s.ReadSnapshot().data, now_ms, cover);
  assert(std::string(view.Displayed().title.bytes) == (missing ? "Title" : "Second Title"));
  assert(s.published.artwork_known == !missing && s.published.media_generation == generation);
  assert(view.Front().artwork_identity == cover.cached.artwork_identity && cover.copies == 1);
  size_t pictures = 0;
  for (const auto &msg : api.ha.outbound) pictures += msg.attribute == "entity_picture";
  assert(pictures == 1 && api.ha.outbound.size() == api.answered);
}
static void picture_reply_before_next_track() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.sweep(); ready_art(s);
  api.attributes["media_content_id"] = "track-b";
  api.attributes["media_title"] = "B";
  api.live(); now_ms += kInitialSnapshotQuietMs; s.loop();
  api.answer_one_shots();  // B's picture reply is still in the coalescing window.
  api.attributes["media_content_id"] = "track-c";
  api.attributes["media_title"] = "C";
  api.attributes.erase("entity_picture");
  api.live(); now_ms += kInitialSnapshotQuietMs; s.loop();
  assert(std::string(s.published.title.bytes) == "C" && !s.published.artwork_known);
  const size_t first = api.answered;
  api.answer_one_shots(); now_ms += kInitialSnapshotQuietMs; s.loop();
  assert(!s.published.artwork_known);
  size_t pictures = 0;
  for (size_t i = first; i < api.answered; ++i) pictures += api.ha.outbound[i].attribute == "entity_picture";
  assert(pictures == 1 && api.ha.outbound.size() == api.answered);
}
static void live_track_progress() {
  FakeAPI api; HomeAssistantMediaSource s; available(api);
  api.attributes["media_position"] = "0";
  init(s,api); api.sweep();
  const auto settle = [&]() { now_ms += kInitialSnapshotQuietMs; s.loop(); };
  const auto progress = [&]() { return EstimateProgress(s.ReadSnapshot().data, now_ms); };
  assert(progress().visible && progress().position_ms == 0);
  ready_art(s);
  const auto track = [&](const char *id, const char *title) {
    api.attributes["media_content_id"] = id;
    api.attributes["media_title"] = title;
  };
  const auto &outbound = api.ha.outbound;
  const auto check_requests = [&](size_t first, size_t durations) {
    size_t seen_durations = 0;
    std::vector<std::string> positions;
    for (size_t i = first; i < outbound.size(); ++i) {
      const auto &msg = outbound[i];
      if (msg.attribute == "media_duration") ++seen_durations;
      else if (msg.attribute != "entity_picture") positions.push_back(msg.attribute);
    }
    assert(seen_durations == durations);
    assert((positions == std::vector<std::string>{"media_position", "media_position_updated_at"}));
  };

  now_ms += 30000;
  assert(progress().visible && progress().position_ms >= 30000);
  assert(outbound.empty());
  api.messages.clear();
  track("track-b", "Track B");
  api.attributes["media_duration"] = "150";
  api.live();
  const std::vector<FakeAPI::Message> sparse = {
    {"media_content_id", "track-b"}, {"media_title", "Track B"}, {"media_duration", "150"}};
  assert(api.messages == sparse);
  settle();
  assert(std::string(s.published.title.bytes) == "Track B" && !progress().visible);
  const size_t before_b = api.answered;
  api.answer_one_shots(); settle();
  assert(progress().visible && "unchanged live position must be refreshed for Track B");
  assert(progress().position_ms <= kInitialSnapshotQuietMs && progress().duration_ms == 150000);
  check_requests(before_b, 0);

  // Same duration and position as Track B: neither arrives in the live delta.
  track("track-c", "Track C"); api.live(); settle();
  check_requests(api.answered, 1);
  api.answer_one_shots(); settle();
  assert(progress().visible && progress().duration_ms == 150000);
  api.attributes["media_position"] = "42"; api.live(); settle();
  assert(progress().visible && progress().position_ms == 42000 + kInitialSnapshotQuietMs);
  assert(outbound.size() == api.answered);

  track("track-d", "Track D");
  api.attributes["media_duration"] = "180";
  api.attributes["media_position"] = "0";
  api.live(); settle();
  assert(progress().visible && progress().duration_ms == 180000);
  assert(outbound.size() == api.answered + 1 && outbound.back().attribute == "entity_picture");
  api.answer_one_shots(); settle();

  track("track-e", "Track E");
  api.attributes.erase("media_duration");
  api.attributes.erase("media_position");
  api.attributes.erase("media_position_updated_at");
  api.live(); settle();
  check_requests(api.answered, 1);
  api.answer_one_shots(); settle();
  assert(!progress().visible && outbound.size() == api.answered);
  api.attributes["media_artist"] = "Another Artist"; api.live(); settle();
  now_ms += kInitialSnapshotMaxDelayMs; s.loop();
  assert(!progress().visible && outbound.size() == api.answered);
  assert(api.requests.size() == 10);
  assert(api.logs.outbound.empty() && api.unauthenticated.outbound.empty() && api.removed.outbound.empty());
}
static void timestamped_progress(bool timestamp_first, bool clock_valid) {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  FakeClock clock{{1704067210, clock_valid}};  // 2024-01-01 00:00:10 UTC
  s.clock_ = &clock;
  api.attributes.erase("media_position");
  api.attributes.erase("media_position_updated_at");
  api.sweep();
  const auto update = [&](const char *key, const char *value) { api.attributes[key] = value; api.live(); };
  const auto settle = [&] { now_ms += kInitialSnapshotQuietMs; s.loop(); };
  const auto progress = [&] { return EstimateProgress(s.ReadSnapshot().data, now_ms); };
  const auto expect = [&](uint32_t at_receipt) {
    const auto p = progress();
    assert(p.visible && p.position_ms == at_receipt + kInitialSnapshotQuietMs);
  };
  const char *stamp = "2024-01-01T00:00:02.250+00:00";
  if (timestamp_first) {
    update("media_position_updated_at", stamp); settle(); assert(!progress().visible);
    update("media_position", "5.5");
  } else {
    update("media_position", "5.5"); settle(); expect(5500);
    update("media_position_updated_at", stamp);
  }
  settle(); expect(clock_valid ? 13250 : 5500);  // 5.5 s reported 7.75 s ago

  // B's raw position arrives before its ID. Keep the receipt time, not A's timestamp.
  update("media_position", "1.5");
  now_ms += 25;
  api.attributes["media_duration"] = "180";
  update("media_content_id", "track-b"); settle(); expect(1500 + 25);
}
static void fallback_track_progress() {
  FakeAPI api; HomeAssistantMediaSource s; available(api);
  api.attributes.erase("media_content_id");
  init(s,api); api.sweep(); ready_art(s);
  api.attributes["media_title"] = "Second Title";
  api.attributes["entity_picture"] = "/second-cover";
  api.live(); now_ms += kInitialSnapshotQuietMs; s.loop();
  const auto generation = s.published.media_generation;
  assert(s.published.has_artwork_identity && !s.published.has_duration);
  api.answer_one_shots(); now_ms += kInitialSnapshotQuietMs; s.loop();
  assert(EstimateProgress(s.published, now_ms).visible);
  assert(s.published.media_generation == generation);
  assert(s.published.has_artwork_identity && s.published.artwork_identity == s.picture_id("/second-cover"));
  assert(api.ha.outbound.size() == api.answered);
}
static void live_removals() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.sweep();
  const auto initial = api.messages;
  api.messages.clear();
  api.attributes.erase("entity_picture"); api.live();
  assert(api.messages.empty());
  api.attributes["entity_picture"] = "/synthetic-art"; api.live();
  const std::vector<FakeAPI::Message> restored = {{"entity_picture", "/synthetic-art"}};
  assert(api.messages == restored);

  api.messages.clear();
  api.exists = false; api.live();
  assert(api.messages.empty());
  api.exists = true; api.live();
  const std::vector<FakeAPI::Message> subscriptions(initial.begin() + 1, initial.end() - 1);
  assert(api.messages == subscriptions);
  api.messages.clear();
  api.sweep();
  assert(api.messages == initial);
}
static void pending_invalidates_immediately() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.sweep(); ready_art(s); gate(s, true);
  const auto before = s.ReadSnapshot();
  s.OnTitle_("Changed");
  const auto staged = s.ReadSnapshot();
  assert(before.settled && !staged.settled);
  assert(std::string(staged.data.title.bytes) == std::string(before.data.title.bytes));
  assert(!s.SnapshotSettled());
  now_ms += kInitialSnapshotQuietMs;
  s.loop();
  gate(s, true);
  const auto after = s.ReadSnapshot();
  assert(after.settled && std::string(after.data.title.bytes) == "Changed");
}
static void unknown_artwork(HomeAssistantMediaSource &s);
static void absent_then_reconnect() {
  FakeAPI api; HomeAssistantMediaSource s; init(s,api); api.sweep();
  now_ms = 6000; s.loop(); assert(!s.SnapshotSettled());
  available(api); api.live(); now_ms += kInitialSnapshotQuietMs; s.loop();
  ready_art(s); gate(s,true);
  assert(std::string(s.published.title.bytes) == "Title");
  api.ha_connected = false; s.loop(); assert(!s.SnapshotSettled());
  api.ha_connected = true; s.loop(); api.attributes.erase("media_artist");
  api.sweep(); ready_art(s); gate(s,true);
  assert(std::string(s.published.artist.bytes).empty());
  api.ha_connected = false; s.loop();
  api.ha_connected = true; s.loop();
  api.attributes.erase("media_title"); api.attributes.erase("entity_picture");
  api.attributes["media_content_id"] = "synthetic-track-2";
  api.sweep();
  assert(s.initial_snapshot_complete_);
  assert(s.published.title.size == 0 && s.published.artist.size == 0);
  unknown_artwork(s);
}
struct ReadyCover : NowPlayingPresentationArtwork {
  ArtworkAverage PreparePlaceholder(int8_t, uint64_t) override { return {}; }
  bool CopyArtwork(int8_t, uint64_t, uint32_t, ArtworkAverage &) override { return true; }
  bool EqualArtwork(int8_t, int8_t) const override { return false; }
};
static void disconnect_with_other_subscriber() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.observer_connected = true;
  api.sweep(); ready_art(s);
  ReadyCover art;
  NowPlayingPresentation view;
  assert(view.PrepareInitial(s.ReadSnapshot().data, now_ms, art));
  api.attributes["media_content_id"] = "second";
  api.attributes["media_title"] = "Second Title";
  api.attributes["entity_picture"] = "/second-cover";
  api.live(); now_ms += kInitialSnapshotQuietMs; s.loop();
  assert(s.published.artwork_availability == ArtworkAvailability::kPending);
  view.Update(s.ReadSnapshot().data, now_ms, art);
  assert(std::string(view.Displayed().title.bytes) == "Title");

  api.ha_connected = false;
  assert(api.is_connected_with_state_subscription());
  s.loop(); view.Update(s.ReadSnapshot().data, now_ms, art);
  const auto before = EstimateProgress(view.Displayed(), now_ms);
  now_ms += 10000; s.loop(); view.Update(s.ReadSnapshot().data, now_ms, art);
  const auto after = EstimateProgress(view.Displayed(), now_ms);
  assert(before.visible && after.visible && after.position_ms == before.position_ms);
  assert(view.Displayed().source_state == NowPlayingSourceState::kStale);
  assert(std::string(view.Displayed().title.bytes) == "Title" && !s.SnapshotSettled());
}
static void same_track_reconnect_position(bool paused) {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  FakeClock clock{{1704067210, true}};  // 2024-01-01 00:00:10 UTC
  s.clock_ = &clock;
  api.observer_connected = true;
  api.attributes["media_position"] = "45.0";
  api.attributes["media_position_updated_at"] = "2024-01-01 00:00:10+00:00";
  api.sweep(); s.artwork_ready();
  ReadyCover art;
  NowPlayingPresentation view;
  assert(view.PrepareInitial(s.ReadSnapshot().data, now_ms, art));
  const auto displayed_ms = [&] {
    const auto p = EstimateProgress(view.Displayed(), now_ms);
    assert(p.visible);
    return p.position_ms;
  };
  const auto render = [&] { s.loop(); view.Update(s.ReadSnapshot().data, now_ms, art); };
  api.ha_connected = false; render();
  now_ms += 20000; clock.now.timestamp += 20; render();
  assert(view.Displayed().source_state == NowPlayingSourceState::kStale && displayed_ms() == 45000);
  if (paused) {
    api.root_state = "paused";  // Playback stopped five seconds into the outage.
    api.attributes["media_position"] = "50.0";
    api.attributes["media_position_updated_at"] = "2024-01-01 00:00:15+00:00";
  }
  api.ha_connected = true; s.OnApiClientConnected(api.ha.name); api.sweep(); render();
  assert(view.Displayed().source_state == NowPlayingSourceState::kReady);
  assert(displayed_ms() == (paused ? 50000 : 65000));
}
static void reconnect_with_other_subscriber() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.observer_connected = true;
  api.sweep(); ready_art(s); gate(s,true);
  s.OnApiClientConnected("ESPHome Logs"); gate(s,true);
  // Aggregate subscriptions stay connected while HA authenticates a new session.
  assert(api.is_connected_with_state_subscription());
  s.OnApiClientConnected("Home Assistant 2026.11.1");
  assert(!s.SnapshotSettled() && !s.initial_root_seen_);
  api.attributes.erase("media_artist");
  api.attributes.erase("entity_picture");
  api.sweep();
  assert(s.initial_snapshot_complete_);
  assert(s.published.artist.size == 0);
  unknown_artwork(s);
  s.OnApiClientConnected("Home Assistant");
  api.exists = false; api.sweep(); s.loop();
  now_ms += kInitialSnapshotMaxDelayMs; s.loop();
  assert(!s.SnapshotSettled());
  available(api); api.live(); ready_art(s); gate(s,true);
}
static void missing(const char *attribute) {
  FakeAPI api; HomeAssistantMediaSource s; available(api);
  if (*attribute) api.attributes.erase(attribute);
  if (std::string(attribute) == "both") {
    api.attributes.erase("friendly_name"); api.attributes.erase("supported_features");
  }
  init(s,api); api.sweep();
  if (std::string(attribute) != "friendly_name") {
    now_ms = kInitialSnapshotQuietMs - 1; s.loop(); assert(!s.initial_snapshot_complete_);
    ++now_ms; s.loop();
  }
  assert(s.initial_snapshot_complete_);
  ready_art(s); gate(s,true);
  assert(std::string(s.published.title.bytes) == "Title");
  api.attributes["friendly_name"] = "Example";
  api.attributes["supported_features"] = "1";
  const uint32_t revision = s.published.publication_revision;
  api.deliver(api.requests.front()); api.deliver(api.requests.back());
  assert(s.initial_snapshot_complete_ && s.published.publication_revision == revision);
  gate(s,true);
}
static void attributes_before_root() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  s.OnApiClientConnected("Home Assistant 2026.11.1");
  for (size_t i = 2; i < 9; ++i) api.deliver(api.requests[i]);
  api.root(); api.deliver(api.requests.front()); api.deliver(api.requests.back());
  assert(s.initial_snapshot_complete_);
  assert(std::string(s.published.title.bytes) == "Title");
  assert(std::string(s.published.artist.bytes) == "Artist");
  assert(s.published.artwork_availability == ArtworkAvailability::kPending);
  ready_art(s); gate(s,true);
}
static void artwork_gate() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.live(); now_ms = kInitialSnapshotQuietMs; s.loop();
  assert(s.SnapshotSettled());
  assert(s.published.artwork_availability == ArtworkAvailability::kPending);
  assert(!NowPlayingPresentation::ReadyToShow(s.published, s.SnapshotSettled()));
  now_ms += kInitialSnapshotMaxDelayMs; s.loop();
  assert(!NowPlayingPresentation::ReadyToShow(s.published, s.SnapshotSettled()));
  NowPlayingData failed;
  assert(s.policy_.CompleteArtwork(s.published.artwork_identity, s.published.artwork_revision,
                                  false, now_ms, &failed));
  s.Publish_(failed); gate(s,true);
}
static void unknown_artwork(HomeAssistantMediaSource &s) {
  assert(s.SnapshotSettled());
  assert(s.published.source_state == NowPlayingSourceState::kReady);
  assert(!s.published.artwork_known && !s.published.has_artwork_identity);
  assert(s.published.artwork_availability == ArtworkAvailability::kNone);
  assert(!NowPlayingPresentation::ReadyToShow(s.published, s.SnapshotSettled()));
}
static void late_picture(bool with_end) {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.attributes.erase("entity_picture");
  if (!with_end) api.attributes.erase("supported_features");
  api.sweep();
  assert(s.initial_snapshot_complete_ == with_end);
  if (!with_end) { now_ms = kInitialSnapshotQuietMs; s.loop(); }
  unknown_artwork(s);
  api.attributes["media_position"] = "6"; api.live();
  now_ms += kInitialSnapshotQuietMs; s.loop(); unknown_artwork(s);
  api.attributes["entity_picture"] = "/synthetic-art"; api.live();
  now_ms += kInitialSnapshotQuietMs; s.loop();
  assert(s.SnapshotSettled() && s.published.artwork_known);
  assert(s.published.artwork_availability == ArtworkAvailability::kPending);
  assert(!NowPlayingPresentation::ReadyToShow(s.published, s.SnapshotSettled()));
  ready_art(s); gate(s,true);
}
static void reconnect_late_picture() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.sweep(); ready_art(s); gate(s,true);
  const auto old = s.published;
  api.ha_connected = false; s.loop();
  assert(s.published.source_state == NowPlayingSourceState::kStale);
  assert(s.published.artwork_identity == old.artwork_identity);
  api.ha_connected = true; s.loop();
  // Replaying the same content ID must not reattach the stale cover.
  api.attributes.erase("entity_picture"); api.attributes.erase("supported_features");
  api.sweep(); now_ms += kInitialSnapshotQuietMs; s.loop(); unknown_artwork(s);
  assert(s.published.media_identity == old.media_identity);
  api.attributes["media_position"] = "6"; api.live();
  now_ms += kInitialSnapshotQuietMs; s.loop(); unknown_artwork(s);
  api.attributes["entity_picture"] = "/replacement-art"; api.live();
  now_ms += kInitialSnapshotQuietMs; s.loop();
  assert(s.SnapshotSettled() && s.published.artwork_known);
  assert(s.published.artwork_identity != old.artwork_identity);
  assert(s.published.artwork_availability == ArtworkAvailability::kPending);
  assert(!NowPlayingPresentation::ReadyToShow(s.published, s.SnapshotSettled()));
  ready_art(s); gate(s,true);
}
static void confirmed_absence() {
  for (const bool with_end : {false, true}) {
    FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
    api.attributes["entity_picture"] = "";
    if (!with_end) api.attributes.erase("supported_features");
    api.sweep();
    assert(s.initial_snapshot_complete_ == with_end);
    now_ms += kInitialSnapshotQuietMs; s.loop(); gate(s,true);
    assert(s.published.artwork_known && !s.published.has_artwork_identity);
    api.attributes["media_position"] = "6"; api.live();
    now_ms += kInitialSnapshotQuietMs; s.loop(); gate(s,true);
    assert(s.published.artwork_known && !s.published.has_artwork_identity);
  }
}
static void delayed_end() {
  for (const uint32_t delay : {0u, 1u}) {
    FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
    api.attributes.erase("entity_picture"); api.live();
    // Keep callbacks arriving so only the hard deadline completes the sweep.
    for (now_ms = 100; now_ms < kInitialSnapshotMaxDelayMs; now_ms += 100) {
      api.deliver(api.requests[6]); s.loop(); assert(!s.initial_snapshot_complete_);
    }
    api.deliver(api.requests[6]); s.loop(); unknown_artwork(s);
    now_ms += delay; api.deliver(api.requests.back()); s.loop(); unknown_artwork(s);
  }
}
static void delayed_end_does_not_touch_newer_track() {
  for (const bool with_picture : {false, true}) {
    for (const bool timed_out : {false, true}) {
      FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
      api.attributes.erase("entity_picture"); api.live();
      if (timed_out) {
        now_ms += kInitialSnapshotQuietMs; s.loop(); unknown_artwork(s);
      }
      api.attributes["media_content_id"] = "synthetic-track-2";
      api.attributes["media_title"] = "Second Title";
      if (with_picture) api.attributes["entity_picture"] = "/replacement-art";
      api.live();
      // The marker arrives while the later track's metadata is still staged.
      now_ms = kInitialSnapshotMaxDelayMs; api.deliver(api.requests.back());
      if (timed_out) assert(!s.SnapshotSettled());
      s.loop();
      assert(std::string(s.published.title.bytes) == "Second Title");
      if (with_picture) {
        assert(s.published.artwork_identity == s.picture_id("/replacement-art"));
        ready_art(s); gate(s,true);
      } else {
        unknown_artwork(s);
      }
    }
  }
}
static void root_before_begin() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.live(); api.deliver(api.requests.front()); api.deliver(api.requests.back());
  assert(s.initial_snapshot_complete_); ready_art(s); gate(s,true);
  assert(std::string(s.published.title.bytes) == "Title");
}
static void end_before_root() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.deliver(api.requests.front()); api.deliver(api.requests.back());
  now_ms = 6000; s.loop(); assert(!s.initial_snapshot_complete_);
  api.root(); now_ms += kInitialSnapshotQuietMs; s.loop();
  assert(s.initial_snapshot_complete_);
}
static void no_root() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.deliver(api.requests.front()); api.deliver(api.requests[2]);
  api.deliver(api.requests.back());
  now_ms = 60000; s.loop(); assert(!s.initial_snapshot_complete_);
  assert(!s.SnapshotSettled());
}
static void deadline() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.root();
  for (now_ms = 100; now_ms < kInitialSnapshotMaxDelayMs; now_ms += 100) {
    api.deliver(api.requests[6]); s.loop(); assert(!s.initial_snapshot_complete_);
  }
  now_ms = kInitialSnapshotMaxDelayMs; api.deliver(api.requests[6]); s.loop();
  assert(s.initial_snapshot_complete_);
}
static void wrap() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  now_ms = UINT32_MAX - 40; api.root();
  now_ms += kInitialSnapshotQuietMs - 1; s.loop(); assert(!s.initial_snapshot_complete_);
  ++now_ms; s.loop(); assert(s.initial_snapshot_complete_);
}
static void unavailable() {
  FakeAPI api; HomeAssistantMediaSource s; available(api); init(s,api);
  api.root_state = "unavailable"; api.sweep();
  api.root_state = "playing";
  api.attributes["entity_picture"] = "/active-art";
  api.live(); ready_art(s); gate(s,true);
}
int main(int argc, char **argv) {
  assert(!NowPlayingSnapshot{}.settled);
  HomeAssistantMediaSource unpublished;
  assert(!unpublished.ReadSnapshot().settled);
  unpublished.ResetState_(0);
  assert(!unpublished.ReadSnapshot().settled);
  unpublished.setup_complete_ = true;
  unpublished.UpdateSettled_();
  assert(unpublished.ReadSnapshot().settled);
  assert(argc == 2); std::string name = argv[1];
  if (name == "normal") normal();
  else if (name == "shared_artwork_url") shared_artwork_url();
  else if (name == "shared_artwork_fallback_id") shared_artwork_url(false);
  else if (name == "missing_artwork_reply") shared_artwork_url(true, true);
  else if (name == "picture_before_track") picture_reply_before_next_track();
  else if (name == "live_track_progress") live_track_progress();
  else if (name == "position_first") timestamped_progress(false, true);
  else if (name == "timestamp_first") timestamped_progress(true, true);
  else if (name == "unsynchronized_clock") timestamped_progress(false, false);
  else if (name == "fallback_track_progress") fallback_track_progress();
  else if (name == "live_removals") live_removals();
  else if (name == "absent") absent_then_reconnect();
  else if (name == "begin") missing("friendly_name");
  else if (name == "end") missing("supported_features");
  else if (name == "both") missing("both");
  else if (name == "late_begin") root_before_begin();
  else if (name == "pending") pending_invalidates_immediately();
  else if (name == "early_end") end_before_root();
  else if (name == "no_root") no_root();
  else if (name == "deadline") deadline();
  else if (name == "wrap") wrap();
  else if (name == "unavailable") unavailable();
  else if (name == "artwork") artwork_gate();
  else if (name == "late_picture_after_quiet") late_picture(false);
  else if (name == "late_picture_after_end") late_picture(true);
  else if (name == "reconnect_late_picture") reconnect_late_picture();
  else if (name == "confirmed_absence") confirmed_absence();
  else if (name == "delayed_end") delayed_end();
  else if (name == "delayed_end_newer_track") delayed_end_does_not_touch_newer_track();
  else if (name == "disconnect_with_observer") disconnect_with_other_subscriber();
  else if (name == "reconnect_playing") same_track_reconnect_position(false);
  else if (name == "reconnect_paused") same_track_reconnect_position(true);
  else if (name == "other_subscriber") reconnect_with_other_subscriber();
  else if (name == "attributes_first") attributes_before_root();
  else assert(false);
}
'''


@unittest.skipUnless(shutil.which('c++'), 'requires native C++ compiler')
class InitialSnapshotTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cpp = (ADAPTER / 'home_assistant_media_source.cpp').read_text()
        header = (ADAPTER / 'home_assistant_media_source.h').read_text()
        enum = unique(r'  enum InitialField : uint8_t \{.*?^  \};', header).group()
        names = ['policy_', 'configured_', 'subscriptions_registered_', 'transport_connected_',
                 'connected_grace_active_', 'initial_snapshot_started_', 'initial_snapshot_complete_',
                 'initial_root_seen_', 'initial_fields_seen_', 'initial_root_state_',
                 'initial_root_received_ms_', 'initial_last_update_ms_',
                 'connected_since_ms_', 'config_revision_', 'position_context_allowed_',
                 'raw_position_pending_content_id_', 'content_id_observed_', 'has_explicit_content_id_',
                 'last_content_id_size_', 'last_content_id_', 'has_last_position_',
                 'last_position_seconds_', 'last_position_received_ms_',
                 'has_position_timestamp_', 'position_timestamp_ms_utc_']
        fields = []
        for name in names:
            fields.append(unique(r'^  [^;\n]*\b' + name + r'\b[^;]*;', header).group())
        methods = ['RegisterSubscriptions_', 'OnApiClientConnected', 'BeginInitialSnapshot_',
                   'CompleteInitialSnapshot_',
                   'MarkInitialField_', 'SetTransportConnected_', 'ResetState_', 'loop',
                   'OnSubscriptionRoot_', 'OnRoot_', 'OnRootState_', 'SnapshotSettled', 'UpdateSettled_',
                   'OnContentId_', 'ObserveContentId_', 'OnTitle_', 'OnArtist_', 'OnDuration_',
                   'OnPosition_', 'OnPositionUpdatedAt_', 'ClearPositionTracking_', 'StagePosition_',
                   'MarkUnsettled_', 'Publish_',
                   'IsHomeAssistantClient_', 'FindHomeAssistantClient_', 'RequestMissingTrackFields_']
        constants = '\n'.join(unique(r'^constexpr \w+ ' + name + r'\s*=\s*[^;]+;', cpp).group()
                              for name in ('kInitialConnectedGraceMs', 'kInitialSnapshotQuietMs',
                                           'kInitialSnapshotMaxDelayMs', 'kTimestampOldLimitSeconds'))
        source = PREAMBLE.replace('struct HomeAssistantMediaSource {',
                                  constants + '\nstruct HomeAssistantMediaSource {')
        source += enum + '\n' + '\n'.join(fields) + HARNESS
        parsers = ['ParseFiniteDecimal', 'IsLeapYear', 'ParseDigits', 'DaysFromCivil', 'ParseHaUtcTimestampMs']
        source += '\n'.join(function(cpp, name) for name in parsers)
        source += '\n' + '\n'.join(function(cpp, 'HomeAssistantMediaSource::' + name) for name in methods) + TESTS
        cls.tmp = tempfile.TemporaryDirectory(prefix='pixoo-snapshot-')
        cls.addClassCleanup(cls.tmp.cleanup)
        fixture = pathlib.Path(cls.tmp.name) / 'fixture.cpp'
        cls.binary = pathlib.Path(cls.tmp.name) / 'fixture'
        fixture.write_text(source)
        src = CORE / 'src/dashboard/now_playing'
        subprocess.run(['c++', '-std=c++17', '-I', str(CORE / 'include/dashboard/now_playing'),
                        str(fixture), *(str(src / f) for f in [
                            'metadata_policy.cpp', 'now_playing_data.cpp',
                            'now_playing_presentation.cpp', 'now_playing_timing.cpp',
                            'now_playing_text.cpp', 'now_playing_art.cpp']),
                        '-o', str(cls.binary)], check=True)

    def scenario(self, name):
        subprocess.run([str(self.binary), name], check=True)

    def test_normal_fast(self): self.scenario('normal')
    def test_shared_artwork_url_not_resent(self): self.scenario('shared_artwork_url')
    def test_shared_artwork_fallback_id(self): self.scenario('shared_artwork_fallback_id')
    def test_missing_artwork_reply(self): self.scenario('missing_artwork_reply')
    def test_picture_reply_before_next_track(self): self.scenario('picture_before_track')
    def test_live_track_progress_refresh(self): self.scenario('live_track_progress')
    def test_position_before_timestamp(self): self.scenario('position_first')
    def test_timestamp_before_position(self): self.scenario('timestamp_first')
    def test_position_with_unsynchronized_clock(self): self.scenario('unsynchronized_clock')
    def test_progress_refresh_preserves_fallback_track(self): self.scenario('fallback_track_progress')
    def test_live_removals_and_replay(self): self.scenario('live_removals')
    def test_pending_invalidates_immediately(self): self.scenario('pending')
    def test_absent_then_reconnect_sparse(self): self.scenario('absent')
    def test_missing_begin(self): self.scenario('begin')
    def test_missing_end(self): self.scenario('end')
    def test_missing_both(self): self.scenario('both')
    def test_late_begin(self): self.scenario('late_begin')
    def test_end_before_root(self): self.scenario('early_end')
    def test_no_root_never_completes(self): self.scenario('no_root')
    def test_periodic_updates_deadline(self): self.scenario('deadline')
    def test_clock_wrap(self): self.scenario('wrap')
    def test_unavailable_then_active(self): self.scenario('unavailable')
    def test_pending_artwork_still_blocks(self): self.scenario('artwork')
    def test_late_picture_after_quiet(self): self.scenario('late_picture_after_quiet')
    def test_late_picture_after_end(self): self.scenario('late_picture_after_end')
    def test_reconnect_late_picture(self): self.scenario('reconnect_late_picture')
    def test_confirmed_absence(self): self.scenario('confirmed_absence')
    def test_delayed_end_at_or_after_deadline(self): self.scenario('delayed_end')
    def test_delayed_end_with_newer_track(self): self.scenario('delayed_end_newer_track')
    def test_disconnect_with_other_subscriber(self): self.scenario('disconnect_with_observer')
    def test_reconnect_catches_up_playing_track(self): self.scenario('reconnect_playing')
    def test_reconnect_does_not_advance_paused_track(self): self.scenario('reconnect_paused')
    def test_reconnect_with_other_subscriber(self): self.scenario('other_subscriber')
    def test_attributes_before_root(self): self.scenario('attributes_first')


if __name__ == '__main__':
    unittest.main()
