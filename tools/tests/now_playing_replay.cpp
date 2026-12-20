#include <cassert>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "home_assistant_playback.h"
#include "now_playing_presentation.h"
#include "playback_session.h"

namespace {
using namespace pixoo::now_playing;
using esphome::pixoo64::adapters::FindHomeAssistantClient;
using esphome::pixoo64::adapters::OnPlaybackClientConnected;
using esphome::pixoo64::adapters::RegisterPlaybackSubscriptions;
using esphome::pixoo64::adapters::RequestPlaybackFields;
constexpr uint32_t kInitialSnapshotQuietMs = 120;
constexpr uint32_t kInitialSnapshotMaxDelayMs = 5000;
constexpr char kEntity[] = "media_player.synthetic";
uint32_t now_ms = 0;

struct FakeClient {
  struct Message {
    std::string entity_id, attribute;
    bool once = false;
  };
  explicit FakeClient(const char *name, bool authenticated = true, bool removed = false)
      : name(name), authenticated(authenticated), removed(removed) {}
  std::string name;
  bool authenticated;
  bool removed;
  std::vector<Message> outbound;
  bool is_authenticated() const { return authenticated; }
  bool is_marked_for_removal() const { return removed; }
  const char *get_name() const { return name.c_str(); }
  bool send_message(const Message &msg) { outbound.push_back(msg); return true; }
};

struct FakeAPI {
  using Callback = std::function<void(const std::string &)>;
  struct Request { std::string attr; bool once; Callback callback; };
  using Message = std::pair<std::string, std::string>;

  bool ha_connected = true, observer_connected = false, secondary_connected = false, exists = false;
  std::string root_state = "playing";
  std::map<std::string, std::string> attributes;
  std::vector<Request> requests;
  FakeClient ha{"Home Assistant 2026.11.1"}, logs{"ESPHome Logs"}, observer{"State Observer"};
  FakeClient unauthenticated{"Home Assistant", false}, removed{"Home Assistant", true, true};
  FakeClient secondary{"Home Assistant"};
  std::vector<Message> messages;
  std::optional<std::string> previous_root;
  std::map<std::string, std::string> previous_attributes;
  size_t answered = 0;

  std::vector<FakeClient *> active_clients() {
    std::vector<FakeClient *> clients{&logs, &unauthenticated, &removed};
    if (observer_connected) clients.push_back(&observer);
    if (ha_connected) clients.push_back(&ha);
    if (secondary_connected) clients.push_back(&secondary);
    return clients;
  }
  bool is_connected_with_state_subscription() { return ha_connected || observer_connected; }
  void add(const char *entity, const char *attr, Callback callback, bool once) {
    assert(std::string_view(entity) == kEntity);
    requests.push_back({attr ? attr : "", once, std::move(callback)});
  }
  void get_home_assistant_state(const char *e, const char *a, Callback cb) { add(e, a, std::move(cb), true); }
  void subscribe_home_assistant_state(const char *e, const char *a, Callback cb) { add(e, a, std::move(cb), false); }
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
      const auto &msg = ha.outbound[answered++];
      assert(msg.once && msg.entity_id == kEntity);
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

class Replay final : private PlaybackSession::Ports {
 public:
  explicit Replay(FakeAPI &api) : api_(api) {}

  void start() {
    now_ms = 0;
    session_.Start(true, 0, FindHomeAssistantClient(&api_) != nullptr, now_ms);
    RegisterPlaybackSubscriptions<const std::string &>(api_, kEntity, session_);
    const std::vector<std::string> order = {"friendly_name", "", "media_content_id", "media_title",
        "media_artist", "media_duration", "media_position", "media_position_updated_at",
        "entity_picture", "supported_features"};
    assert(api_.requests.size() == order.size());
    for (size_t i = 0; i < order.size(); ++i) {
      assert(api_.requests[i].attr == order[i]);
      assert(api_.requests[i].once == (i == 0 || i == order.size() - 1));
    }
  }
  void poll() {
    session_.Poll(FindHomeAssistantClient(&api_) != nullptr, now_ms);
    session_.FinishPoll();
  }
  void client_connected(std::string_view name) { OnPlaybackClientConnected(session_, name); }
  const NowPlayingSnapshot &snapshot() const { return snapshot_; }
  const NowPlayingData &data() const { return snapshot().data; }
  bool settled() const { return snapshot().settled; }

  void complete_artwork(bool succeeded = true) {
    assert(data().has_artwork_identity);
    if (data().artwork_availability == ArtworkAvailability::kPending) {
      const auto completion = session_.PrepareArtworkCompletion(
          data().artwork_identity, data().artwork_revision, succeeded, now_ms);
      assert(completion.changed());
      session_.PublishArtworkCompletion(completion, true);
      session_.CommitArtworkCompletion(completion);
    }
  }
  void check_unconfigured_start() {
    assert(!settled());
    session_.Reset(false, 0, now_ms);
    assert(!settled());
    session_.Start(false, 0, false, now_ms);
    assert(settled());
  }
  static uint64_t picture_id(std::string_view url) {
    return HashNowPlayingBytes(42, url.data(), url.size());
  }
  std::optional<int64_t> utc_seconds;

 private:
  uint32_t NowMs() const override { return now_ms; }
  std::optional<int64_t> UtcSeconds() const override { return utc_seconds; }
  void PublishSnapshot(const NowPlayingSnapshot &snapshot) override { snapshot_ = snapshot; }
  // URL resolution, HTTP, and decoding are outside the replay boundary.
  std::optional<uint64_t> SelectArtwork(std::string_view reference) override {
    return reference.empty() || reference == "None" ? std::nullopt : std::optional{picture_id(reference)};
  }
  void ClearArtwork() override {}
  void ResetArtworkRetry() override {}
  void RequestFields(const PlaybackField *fields, size_t count) override {
    RequestPlaybackFields<FakeClient::Message, std::string>(
        &api_, kEntity, fields, count, [](const char *) { assert(false); });
  }

  FakeAPI &api_;
  PlaybackSession session_{*this};
  NowPlayingSnapshot snapshot_{};
};

void available(FakeAPI &api) {
  api.exists = true;
  api.attributes = {{"friendly_name", "Example"}, {"supported_features", "1"},
    {"media_content_id", "synthetic-track-1"}, {"media_title", "Title"},
    {"media_artist", "Artist"}, {"media_duration", "120"},
    {"media_position", "5"}, {"media_position_updated_at", ""},
    {"entity_picture", "/synthetic-art"}};
}
void ready_art(Replay &s) {
  now_ms += 1000; s.poll(); s.complete_artwork();
  assert(s.data().source_state == NowPlayingSourceState::kReady);
  assert(s.data().artwork_availability == ArtworkAvailability::kReady);
}
void gate(Replay &s, bool expected) {
  assert(s.settled() == expected);
  assert(NowPlayingPresentation::ReadyToShow(s.data(), s.settled()) == expected);
}
void normal() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.sweep(); assert(s.settled());
  ready_art(s); gate(s, true);
  auto d = s.data();
  assert(!NowPlayingPresentation::ReadyToShow(d, false));
  d.artwork_availability = ArtworkAvailability::kPending;
  assert(!NowPlayingPresentation::ReadyToShow(d, true));
  d.artwork_availability = ArtworkAvailability::kFailed;
  assert(NowPlayingPresentation::ReadyToShow(d, true));
}
void shared_artwork_url(bool explicit_id = true, bool missing = false) {
  FakeAPI api; Replay s(api); available(api);
  if (!explicit_id) api.attributes.erase("media_content_id");
  s.start(); api.sweep(); ready_art(s); gate(s, true);
  struct Cover : NowPlayingPresentationArtwork {
    uint64_t cached_identity = 0;
    uint32_t cached_revision = 0;
    int copies = 0;
    bool PreparePlaceholder(int8_t, uint64_t, ArtworkAverage &) override { assert(false); return false; }
    bool CopyArtwork(int8_t, uint64_t id, uint32_t rev, ArtworkAverage &) override {
      ++copies;
      return id == cached_identity && rev == cached_revision;
    }
    bool EqualArtwork(int8_t, int8_t) const override { return true; }
  } cover;
  cover.cached_identity = s.data().artwork_identity;
  cover.cached_revision = s.data().artwork_revision;
  NowPlayingPresentation view;
  assert(view.PrepareInitial(s.data(), now_ms, cover));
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

  now_ms += kInitialSnapshotQuietMs; s.poll();
  assert(std::string(s.data().title.bytes) == "Second Title" && !s.data().artwork_known);
  const auto generation = s.data().media_generation;
  view.Update(s.data(), now_ms, cover);
  assert(std::string(view.Displayed().title.bytes) == "Title");
  api.answer_one_shots(); now_ms += kInitialSnapshotQuietMs; s.poll();
  view.Update(s.data(), now_ms, cover);
  now_ms += 1000; s.poll(); view.Update(s.data(), now_ms, cover);
  assert(std::string(view.Displayed().title.bytes) == (missing ? "Title" : "Second Title"));
  assert(s.data().artwork_known == !missing && s.data().media_generation == generation);
  assert(view.Front().artwork_identity == cover.cached_identity && cover.copies == 1);
  size_t pictures = 0;
  for (const auto &msg : api.ha.outbound) pictures += msg.attribute == "entity_picture";
  assert(pictures == 1 && api.ha.outbound.size() == api.answered);
}
void picture_reply_before_next_track() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.sweep(); ready_art(s);
  api.attributes["media_content_id"] = "track-b";
  api.attributes["media_title"] = "B";
  api.live(); now_ms += kInitialSnapshotQuietMs; s.poll();
  api.answer_one_shots();  // B's picture reply is still in the coalescing window.
  api.attributes["media_content_id"] = "track-c";
  api.attributes["media_title"] = "C";
  api.attributes.erase("entity_picture");
  api.live(); now_ms += kInitialSnapshotQuietMs; s.poll();
  assert(std::string(s.data().title.bytes) == "C" && !s.data().artwork_known);
  const size_t first = api.answered;
  api.answer_one_shots(); now_ms += kInitialSnapshotQuietMs; s.poll();
  assert(!s.data().artwork_known);
  size_t pictures = 0;
  for (size_t i = first; i < api.answered; ++i) pictures += api.ha.outbound[i].attribute == "entity_picture";
  assert(pictures == 1 && api.ha.outbound.size() == api.answered);
}
void live_track_progress() {
  FakeAPI api; Replay s(api); available(api);
  api.observer_connected = true;
  api.secondary_connected = true;
  api.attributes["media_position"] = "0";
  s.start(); api.sweep();
  const auto settle = [&]() { now_ms += kInitialSnapshotQuietMs; s.poll(); };
  const auto progress = [&]() { return EstimateProgress(s.data(), now_ms); };
  assert(progress().visible && progress().position_ms == 0);
  ready_art(s);
  const auto track = [&](const char *id, const char *title) {
    api.attributes["media_content_id"] = id;
    api.attributes["media_title"] = title;
  };
  const auto &outbound = api.ha.outbound;
  const auto check_requests = [&](size_t first, bool duration) {
    std::vector<std::string> attributes;
    for (size_t i = first; i < outbound.size(); ++i) attributes.push_back(outbound[i].attribute);
    std::vector<std::string> expected = {"entity_picture"};
    if (duration) expected.emplace_back("media_duration");
    expected.insert(expected.end(), {"media_position", "media_position_updated_at"});
    assert(attributes == expected);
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
  assert(std::string(s.data().title.bytes) == "Track B" && !progress().visible);
  const size_t before_b = api.answered;
  api.answer_one_shots(); settle();
  assert(progress().visible && "unchanged live position must be refreshed for Track B");
  assert(progress().position_ms <= kInitialSnapshotQuietMs && progress().duration_ms == 150000);
  check_requests(before_b, false);

  // Same duration and position as Track B: neither arrives in the live delta.
  track("track-c", "Track C"); api.live(); settle();
  check_requests(api.answered, true);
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
  check_requests(api.answered, true);
  api.answer_one_shots(); settle();
  assert(!progress().visible && outbound.size() == api.answered);
  api.attributes["media_artist"] = "Another Artist"; api.live(); settle();
  now_ms += kInitialSnapshotMaxDelayMs; s.poll();
  assert(!progress().visible && outbound.size() == api.answered);
  assert(api.requests.size() == 10);
  assert(api.logs.outbound.empty() && api.unauthenticated.outbound.empty() && api.removed.outbound.empty());
  assert(api.observer.outbound.empty() && api.secondary.outbound.empty());
}
void timestamped_progress(bool timestamp_first, bool clock_valid) {
  FakeAPI api; Replay s(api); available(api); s.start();
  if (clock_valid) s.utc_seconds = 1704067210;  // 2024-01-01 00:00:10 UTC
  api.attributes.erase("media_position");
  api.attributes.erase("media_position_updated_at");
  api.sweep();
  const auto update = [&](const char *key, const char *value) { api.attributes[key] = value; api.live(); };
  const auto settle = [&] { now_ms += kInitialSnapshotQuietMs; s.poll(); };
  const auto progress = [&] { return EstimateProgress(s.data(), now_ms); };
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
void fallback_track_progress() {
  FakeAPI api; Replay s(api); available(api);
  api.attributes.erase("media_content_id");
  s.start(); api.sweep(); ready_art(s);
  api.attributes["media_title"] = "Second Title";
  api.attributes["entity_picture"] = "/second-cover";
  api.live(); now_ms += kInitialSnapshotQuietMs; s.poll();
  const auto generation = s.data().media_generation;
  assert(s.data().has_artwork_identity && !s.data().has_duration);
  api.answer_one_shots(); now_ms += kInitialSnapshotQuietMs; s.poll();
  assert(EstimateProgress(s.data(), now_ms).visible);
  assert(s.data().media_generation == generation);
  assert(s.data().has_artwork_identity && s.data().artwork_identity == Replay::picture_id("/second-cover"));
  assert(api.ha.outbound.size() == api.answered);
}
void live_removals() {
  FakeAPI api; Replay s(api); available(api); s.start();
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
void pending_invalidates_immediately() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.sweep(); ready_art(s); gate(s, true);
  const auto before = s.snapshot();
  api.attributes["media_title"] = "Changed";
  api.live();
  const auto staged = s.snapshot();
  assert(before.settled && !staged.settled);
  assert(std::string(staged.data.title.bytes) == std::string(before.data.title.bytes));
  assert(!s.settled());
  now_ms += kInitialSnapshotQuietMs;
  s.poll();
  gate(s, true);
  const auto after = s.snapshot();
  assert(after.settled && std::string(after.data.title.bytes) == "Changed");
}
void unknown_artwork(Replay &s) {
  assert(s.settled());
  assert(s.data().source_state == NowPlayingSourceState::kReady);
  assert(!s.data().artwork_known && !s.data().has_artwork_identity);
  assert(s.data().artwork_availability == ArtworkAvailability::kNone);
  assert(!NowPlayingPresentation::ReadyToShow(s.data(), s.settled()));
}
void absent_then_reconnect() {
  FakeAPI api; Replay s(api); s.start(); api.sweep();
  now_ms = 6000; s.poll(); assert(!s.settled());
  assert(s.data().source_state == NowPlayingSourceState::kNoEntityData);
  available(api); api.live(); now_ms += kInitialSnapshotQuietMs; s.poll();
  ready_art(s); gate(s, true);
  assert(std::string(s.data().title.bytes) == "Title");
  api.ha_connected = false; s.poll(); assert(!s.settled());
  api.ha_connected = true; s.poll(); api.attributes.erase("media_artist");
  api.sweep(); ready_art(s); gate(s, true);
  assert(std::string(s.data().artist.bytes).empty());
  api.ha_connected = false; s.poll();
  api.ha_connected = true; s.poll();
  api.attributes.erase("media_title"); api.attributes.erase("entity_picture");
  api.attributes["media_content_id"] = "synthetic-track-2";
  api.sweep();
  assert(s.data().title.size == 0 && s.data().artist.size == 0);
  unknown_artwork(s);
}
struct ReadyCover : NowPlayingPresentationArtwork {
  uint64_t slots[2]{};
  int placeholders = 0;
  bool PreparePlaceholder(int8_t slot, uint64_t key, ArtworkAverage &average) override {
    ++placeholders;
    slots[slot] = key;
    average = {};
    return true;
  }
  bool CopyArtwork(int8_t slot, uint64_t identity, uint32_t, ArtworkAverage &) override {
    slots[slot] = identity;
    return true;
  }
  bool EqualArtwork(int8_t, int8_t) const override { return false; }
};
void live_empty_picture_gap() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.sweep(); ready_art(s);
  ReadyCover art;
  NowPlayingPresentation view;
  using Kind = NowPlayingPresentation::TransitionKind;
  assert(view.PrepareInitial(s.data(), now_ms, art));
  const auto front = view.FrontIndex();
  const auto old = s.data();
  const auto retained = [&] {
    assert(view.Kind() == Kind::kNone && view.FrontIndex() == front);
    assert(view.Displayed().media_identity == old.media_identity);
    assert(std::string_view(view.Displayed().title.bytes) == "Title");
    assert(std::string_view(view.Displayed().artist.bytes) == "Artist");
    assert(view.Front().artwork_identity == old.artwork_identity);
    assert(art.slots[front] == old.artwork_identity && art.placeholders == 0);
  };

  api.attributes["media_content_id"] = "synthetic-track-2";
  api.attributes["media_title"] = "Second Title";
  api.attributes["media_artist"] = "Second Artist";
  // HA Core 2026.12 sends this sentinel when a subscribed attribute disappears.
  api.attributes["entity_picture"] = "None";
  api.live(); now_ms += kInitialSnapshotQuietMs; s.poll();
  const auto absent_at = now_ms;
  assert(s.data().media_identity != old.media_identity);
  assert(s.data().artwork_known && !s.data().has_artwork_identity);
  view.Update(s.data(), now_ms, art); retained();

  now_ms = absent_at + 1075 - kInitialSnapshotQuietMs;
  api.attributes["entity_picture"] = "/second-cover";
  api.live();
  now_ms = absent_at + 1074; s.poll();
  view.Update(s.data(), now_ms, art); retained();
  ++now_ms; s.poll();
  assert(s.data().artwork_availability == ArtworkAvailability::kPending);
  view.Update(s.data(), now_ms, art); retained();

  now_ms += 250; s.complete_artwork();
  view.Update(s.data(), now_ms, art);
  assert(view.Kind() == Kind::kArtwork && view.FrontIndex() == front);
  assert(art.slots[front] == old.artwork_identity);
  now_ms += 700; view.Update(s.data(), now_ms, art);
  assert(view.Kind() == Kind::kNone && view.FrontIndex() != front);
  assert(std::string_view(view.Displayed().title.bytes) == "Second Title");
  assert(std::string_view(view.Displayed().artist.bytes) == "Second Artist");
  assert(view.Front().artwork_identity == Replay::picture_id("/second-cover"));
  assert(art.slots[view.FrontIndex()] == view.Front().artwork_identity && art.placeholders == 0);
}
void disconnect_with_other_subscriber() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.observer_connected = true;
  api.sweep(); ready_art(s);
  ReadyCover art;
  NowPlayingPresentation view;
  assert(view.PrepareInitial(s.data(), now_ms, art));
  api.attributes["media_content_id"] = "second";
  api.attributes["media_title"] = "Second Title";
  api.attributes["entity_picture"] = "/second-cover";
  api.live(); now_ms += kInitialSnapshotQuietMs; s.poll();
  assert(s.data().artwork_availability == ArtworkAvailability::kPending);
  view.Update(s.data(), now_ms, art);
  assert(std::string(view.Displayed().title.bytes) == "Title");

  api.ha_connected = false;
  assert(api.is_connected_with_state_subscription());
  s.poll(); view.Update(s.data(), now_ms, art);
  const auto before = EstimateProgress(view.Displayed(), now_ms);
  now_ms += 10000; s.poll(); view.Update(s.data(), now_ms, art);
  const auto stale_at = s.data().publication_time_ms;
  s.complete_artwork();
  assert(s.data().artwork_availability == ArtworkAvailability::kReady);
  assert(s.data().artwork_pending_at_stale && s.data().publication_time_ms == stale_at);
  view.Update(s.data(), now_ms, art);
  const auto after = EstimateProgress(view.Displayed(), now_ms);
  assert(before.visible && after.visible && after.position_ms == before.position_ms);
  assert(view.Displayed().source_state == NowPlayingSourceState::kStale);
  assert(std::string(view.Displayed().title.bytes) == "Title" && !s.settled());
}
void same_track_reconnect_position(bool paused) {
  FakeAPI api; Replay s(api); available(api); s.start();
  s.utc_seconds = 1704067210;  // 2024-01-01 00:00:10 UTC
  api.observer_connected = true;
  api.attributes["media_position"] = "45.0";
  api.attributes["media_position_updated_at"] = "2024-01-01 00:00:10+00:00";
  api.sweep(); s.complete_artwork();
  ReadyCover art;
  NowPlayingPresentation view;
  assert(view.PrepareInitial(s.data(), now_ms, art));
  const auto displayed_ms = [&] {
    const auto p = EstimateProgress(view.Displayed(), now_ms);
    assert(p.visible);
    return p.position_ms;
  };
  const auto render = [&] { s.poll(); view.Update(s.data(), now_ms, art); };
  api.ha_connected = false; render();
  now_ms += 20000; *s.utc_seconds += 20; render();
  assert(view.Displayed().source_state == NowPlayingSourceState::kStale && displayed_ms() == 45000);
  if (paused) {
    api.root_state = "paused";  // Playback stopped five seconds into the outage.
    api.attributes["media_position"] = "50.0";
    api.attributes["media_position_updated_at"] = "2024-01-01 00:00:15+00:00";
  }
  api.ha_connected = true; s.client_connected(api.ha.name); api.sweep(); render();
  assert(view.Displayed().source_state == NowPlayingSourceState::kReady);
  assert(displayed_ms() == (paused ? 50000 : 65000));
}
void reconnect_with_other_subscriber() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.observer_connected = true;
  api.sweep(); ready_art(s); gate(s, true);
  s.client_connected("ESPHome Logs"); gate(s, true);
  // Aggregate subscriptions stay connected while HA authenticates a new session.
  assert(api.is_connected_with_state_subscription());
  s.client_connected("Home Assistant 2026.11.1");
  assert(!s.settled() && s.data().source_state == NowPlayingSourceState::kStale);
  api.deliver(api.requests.front()); api.deliver(api.requests.back());
  assert(!s.settled());  // The new sweep cannot complete on the previous session's root.
  api.attributes.erase("media_artist");
  api.attributes.erase("entity_picture");
  api.sweep();
  assert(s.data().artist.size == 0);
  unknown_artwork(s);
  s.client_connected("Home Assistant");
  api.exists = false; api.sweep(); s.poll();
  now_ms += kInitialSnapshotMaxDelayMs; s.poll();
  assert(!s.settled());
  available(api); api.live(); ready_art(s); gate(s, true);
}
void missing(const char *attribute) {
  FakeAPI api; Replay s(api); available(api);
  if (*attribute) api.attributes.erase(attribute);
  if (std::string(attribute) == "both") {
    api.attributes.erase("friendly_name"); api.attributes.erase("supported_features");
  }
  s.start(); api.sweep();
  if (std::string(attribute) != "friendly_name") {
    now_ms = kInitialSnapshotQuietMs - 1; s.poll(); assert(!s.settled());
    ++now_ms; s.poll();
  }
  assert(s.settled());
  ready_art(s); gate(s, true);
  assert(std::string(s.data().title.bytes) == "Title");
  api.attributes["friendly_name"] = "Example";
  api.attributes["supported_features"] = "1";
  const uint32_t revision = s.data().publication_revision;
  api.deliver(api.requests.front()); api.deliver(api.requests.back());
  assert(s.settled() && s.data().publication_revision == revision);
  gate(s, true);
}
void attributes_before_root() {
  FakeAPI api; Replay s(api); available(api); s.start();
  s.client_connected("Home Assistant 2026.11.1");
  for (size_t i = 2; i < 9; ++i) api.deliver(api.requests[i]);
  api.root(); api.deliver(api.requests.front()); api.deliver(api.requests.back());
  assert(s.settled());
  assert(std::string(s.data().title.bytes) == "Title");
  assert(std::string(s.data().artist.bytes) == "Artist");
  assert(s.data().artwork_availability == ArtworkAvailability::kPending);
  ready_art(s); gate(s, true);
}
void artwork_gate() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.live(); now_ms = kInitialSnapshotQuietMs; s.poll();
  assert(s.settled());
  assert(s.data().artwork_availability == ArtworkAvailability::kPending);
  assert(!NowPlayingPresentation::ReadyToShow(s.data(), s.settled()));
  now_ms += kInitialSnapshotMaxDelayMs; s.poll();
  assert(!NowPlayingPresentation::ReadyToShow(s.data(), s.settled()));
  s.complete_artwork(false);
  assert(s.data().artwork_availability == ArtworkAvailability::kFailed);
  gate(s, true);
}
void late_picture(bool with_end) {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.attributes.erase("entity_picture");
  if (!with_end) api.attributes.erase("supported_features");
  api.sweep();
  assert(s.settled() == with_end);
  if (!with_end) { now_ms = kInitialSnapshotQuietMs; s.poll(); }
  unknown_artwork(s);
  api.attributes["media_position"] = "6"; api.live();
  now_ms += kInitialSnapshotQuietMs; s.poll(); unknown_artwork(s);
  api.attributes["entity_picture"] = "/synthetic-art"; api.live();
  now_ms += kInitialSnapshotQuietMs; s.poll();
  assert(s.settled() && s.data().artwork_known);
  assert(s.data().artwork_availability == ArtworkAvailability::kPending);
  assert(!NowPlayingPresentation::ReadyToShow(s.data(), s.settled()));
  ready_art(s); gate(s, true);
}
void reconnect_late_picture() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.sweep(); ready_art(s); gate(s, true);
  const auto old = s.data();
  api.ha_connected = false; s.poll();
  assert(s.data().source_state == NowPlayingSourceState::kStale);
  assert(s.data().artwork_identity == old.artwork_identity);
  api.ha_connected = true; s.poll();
  // Replaying the same content ID must not reattach the stale cover.
  api.attributes.erase("entity_picture"); api.attributes.erase("supported_features");
  api.sweep(); now_ms += kInitialSnapshotQuietMs; s.poll(); unknown_artwork(s);
  assert(s.data().media_identity == old.media_identity);
  api.attributes["media_position"] = "6"; api.live();
  now_ms += kInitialSnapshotQuietMs; s.poll(); unknown_artwork(s);
  api.attributes["entity_picture"] = "/replacement-art"; api.live();
  now_ms += kInitialSnapshotQuietMs; s.poll();
  assert(s.settled() && s.data().artwork_known);
  assert(s.data().artwork_identity != old.artwork_identity);
  assert(s.data().artwork_availability == ArtworkAvailability::kPending);
  assert(!NowPlayingPresentation::ReadyToShow(s.data(), s.settled()));
  ready_art(s); gate(s, true);
}
void confirmed_absence() {
  for (const bool with_end : {false, true}) {
    FakeAPI api; Replay s(api); available(api); s.start();
    api.attributes["entity_picture"] = "";
    if (!with_end) api.attributes.erase("supported_features");
    api.sweep();
    assert(s.settled() == with_end);
    now_ms += kInitialSnapshotQuietMs; s.poll(); gate(s, true);
    assert(s.data().artwork_known && !s.data().has_artwork_identity);
    api.attributes["media_position"] = "6"; api.live();
    now_ms += kInitialSnapshotQuietMs; s.poll(); gate(s, true);
    assert(s.data().artwork_known && !s.data().has_artwork_identity);
  }
}
void delayed_end() {
  for (const uint32_t delay : {0u, 1u}) {
    FakeAPI api; Replay s(api); available(api); s.start();
    api.attributes.erase("entity_picture"); api.live();
    // Keep callbacks arriving so only the hard deadline completes the sweep.
    for (now_ms = 100; now_ms < kInitialSnapshotMaxDelayMs; now_ms += 100) {
      api.deliver(api.requests[6]); s.poll(); assert(!s.settled());
    }
    api.deliver(api.requests[6]); s.poll(); unknown_artwork(s);
    now_ms += delay; api.deliver(api.requests.back()); s.poll(); unknown_artwork(s);
  }
}
void delayed_end_does_not_touch_newer_track() {
  for (const bool with_picture : {false, true}) {
    for (const bool timed_out : {false, true}) {
      FakeAPI api; Replay s(api); available(api); s.start();
      api.attributes.erase("entity_picture"); api.live();
      if (timed_out) {
        now_ms += kInitialSnapshotQuietMs; s.poll(); unknown_artwork(s);
      }
      api.attributes["media_content_id"] = "synthetic-track-2";
      api.attributes["media_title"] = "Second Title";
      if (with_picture) api.attributes["entity_picture"] = "/replacement-art";
      api.live();
      // The marker arrives while the later track's metadata is still staged.
      now_ms = kInitialSnapshotMaxDelayMs; api.deliver(api.requests.back());
      if (timed_out) assert(!s.settled());
      s.poll();
      assert(std::string(s.data().title.bytes) == "Second Title");
      if (with_picture) {
        assert(s.data().artwork_identity == Replay::picture_id("/replacement-art"));
        ready_art(s); gate(s, true);
      } else {
        unknown_artwork(s);
      }
    }
  }
}
void root_before_begin() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.live(); api.deliver(api.requests.front()); api.deliver(api.requests.back());
  assert(s.settled()); ready_art(s); gate(s, true);
  assert(std::string(s.data().title.bytes) == "Title");
}
void end_before_root() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.deliver(api.requests.front()); api.deliver(api.requests.back());
  now_ms = 6000; s.poll(); assert(!s.settled());
  api.root(); now_ms += kInitialSnapshotQuietMs; s.poll();
  assert(s.settled());
}
void no_root() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.deliver(api.requests.front()); api.deliver(api.requests[2]);
  api.deliver(api.requests.back());
  now_ms = 60000; s.poll();
  assert(!s.settled());
  assert(s.data().source_state == NowPlayingSourceState::kNoEntityData);
}
void deadline() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.root();
  for (now_ms = 100; now_ms < kInitialSnapshotMaxDelayMs; now_ms += 100) {
    api.deliver(api.requests[6]); s.poll(); assert(!s.settled());
  }
  now_ms = kInitialSnapshotMaxDelayMs - 1; s.poll(); assert(!s.settled());
  ++now_ms; api.deliver(api.requests[6]); s.poll();
  assert(s.settled());
}
void wrap() {
  FakeAPI api; Replay s(api); available(api); s.start();
  now_ms = UINT32_MAX - 40; api.root();
  now_ms += kInitialSnapshotQuietMs - 1; s.poll(); assert(!s.settled());
  ++now_ms; s.poll(); assert(s.settled());
}
void unavailable() {
  FakeAPI api; Replay s(api); available(api); s.start();
  api.root_state = "unavailable"; api.sweep();
  api.root_state = "playing";
  api.attributes["entity_picture"] = "/active-art";
  api.live(); ready_art(s); gate(s, true);
}
}  // namespace

int main(int argc, char **argv) {
  assert(!NowPlayingSnapshot{}.settled);
  FakeAPI api; Replay unpublished(api);
  unpublished.check_unconfigured_start();
  assert(argc == 2); std::string_view name = argv[1];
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
  else if (name == "live_empty_picture_gap") live_empty_picture_gap();
  else if (name == "delayed_end") delayed_end();
  else if (name == "delayed_end_newer_track") delayed_end_does_not_touch_newer_track();
  else if (name == "disconnect_with_observer") disconnect_with_other_subscriber();
  else if (name == "reconnect_playing") same_track_reconnect_position(false);
  else if (name == "reconnect_paused") same_track_reconnect_position(true);
  else if (name == "other_subscriber") reconnect_with_other_subscriber();
  else if (name == "attributes_first") attributes_before_root();
  else assert(false);
}
