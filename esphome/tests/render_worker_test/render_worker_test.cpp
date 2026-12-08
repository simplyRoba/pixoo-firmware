#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

#include "action_requests.h"
#include "esp_heap_caps.h"
#include "esphome/core/hal.h"
#include "light_entity_sync.h"
#include "light_state_publication_guard.h"
#include "ota_sound_barrier.h"
#include "pixoo64.h"
#include "render_worker.h"
#include "snapshot_buffer.h"

using namespace std::chrono_literals;
using namespace esphome::pixoo64;

bool fail_spiram_allocation = false;

namespace {
struct Task {
  std::mutex mutex;
  std::condition_variable cv;
  unsigned notifications = 0;
  std::thread thread;
};
thread_local Task *current_task = nullptr;
std::vector<Task *> tasks;
const auto epoch = std::chrono::steady_clock::now();
std::atomic<uint32_t> clock_offset{0};
bool fail_task_creation = false;

pixoo::NotificationRequest *make_notification() {
  void *memory = std::malloc(sizeof(pixoo::NotificationRequest));
  assert(memory != nullptr);
  return new (memory) pixoo::NotificationRequest{};
}

struct Probe {
  std::mutex mutex;
  std::condition_variable cv;
  bool setup_ok = true;
  bool setup_fault = false;
  bool initialize_ok = true;
  bool inject_service_fault = false;
  bool busy = false;
  int power_on_calls = 0;
  bool resolve_ok = true;
  bool block = false;
  bool entered = false;
  bool released = false;
  int setup = 0, shutdown = 0, content = 0, present = 0, forced = 0;
  int overlays = 0, loops = 0;
  std::atomic<unsigned> worker_delays{0};
  const uint8_t *buffer = nullptr;
  TaskHandle_t owner = nullptr;
  std::string dashboard;
} *probe;

void worker_only() {
  assert(current_task != nullptr);
  assert(xPortGetCoreID() == 1);
  if (probe->owner) assert(xTaskGetCurrentTaskHandle() == probe->owner);
}
void signal() { probe->cv.notify_all(); }
template<class Predicate> void wait_for(Predicate predicate) {
  std::unique_lock<std::mutex> lock(probe->mutex);
  if (!probe->cv.wait_for(lock, 3s, predicate)) {
    std::cerr << "timed out waiting for worker event: content=" << probe->content
              << " present=" << probe->present << " overlays=" << probe->overlays
              << " loops=" << probe->loops << " entered=" << probe->entered
              << " dashboard=" << probe->dashboard << "\n";
    std::abort();
  }
}
template<class Predicate> void poll(Predicate predicate) {
  auto deadline = std::chrono::steady_clock::now() + 3s;
  while (!predicate()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      std::cerr << "timed out polling worker state\n";
      std::abort();
    }
    std::this_thread::sleep_for(1ms);
  }
}
void join_tasks() {
  for (auto *task : tasks) { task->thread.join(); delete task; }
  tasks.clear();
}
void advance(uint32_t ms) { clock_offset.fetch_add(ms); }

class Renderer final : public pixoo::RenderPort {
 public:
  uint8_t pixels[64]{};
  bool ResolveDashboard(const std::string &id, pixoo::DashboardSelection *out) override {
    worker_only();
    if (!probe->resolve_ok) return false;
    *out = {id, id == "mic", 5};
    return true;
  }
  pixoo::FrameView RenderBootAnimation(uint32_t) override { worker_only(); return frame(); }
  pixoo::FrameView RenderFirmwareUpdate() override { worker_only(); return frame(); }
  uint32_t NotificationMinVisibleMs(const pixoo::Notification &) override { worker_only(); return 1; }
  void HideBaseContent(uint32_t) override { worker_only(); }
  void ReleaseOverlayResources() override {
    worker_only(); std::lock_guard<std::mutex> lock(probe->mutex); probe->released = true; signal();
  }
  bool RenderContent(uint32_t, const std::string &id, const pixoo::TimingSnapshot &,
                     const pixoo::Overlay *overlay, uint32_t, bool, bool, bool, bool,
                     pixoo::FrameView *out) override {
    worker_only();
    std::unique_lock<std::mutex> lock(probe->mutex);
    ++probe->content; probe->dashboard = id;
    if (overlay) ++probe->overlays;
    if (probe->block) {
      probe->entered = true; signal();
      probe->cv.wait(lock, [] { return !probe->block; });
    }
    *out = frame(); signal(); return true;
  }
  pixoo::FrameView frame() { return {pixels, sizeof(pixels)}; }
};

void start_running(RenderWorker &worker, pixoo::LightState light = {},
                   pixoo::SolarBrightnessConfig solar = {}) {
  assert(worker.Start(light, "default", solar));
  advance(1100);
  wait_for([] { return probe->present > 0; }); // boot frame
  advance(5100);
  wait_for([] { return probe->content > 0; });
}
void submit(RenderWorker &worker, WorkerCommand command) {
  command.timestamp_ms = esphome::millis();
  assert(worker.Submit(std::move(command)));
}
void processed(RenderWorker &worker, uint32_t sequence) {
  poll([&] { return worker.State().processed_sequence == sequence; });
}
void drain(RenderWorker &worker, std::vector<WorkerOutput> &outputs) {
  WorkerOutput output;
  while (worker.ReadOutput(&output)) outputs.push_back(output);
}
void block_next(RenderWorker &worker, uint32_t sequence) {
  { std::lock_guard<std::mutex> lock(probe->mutex); probe->block = true; probe->entered = false; }
  WorkerCommand cmd; cmd.kind = WorkerCommandKind::kDashboard; cmd.dashboard = "blocked"; cmd.sequence = sequence;
  submit(worker, std::move(cmd));
  wait_for([] { return probe->entered; });
}
void unblock() {
  std::lock_guard<std::mutex> lock(probe->mutex); probe->block = false; signal();
}

void test_metrics_start_with_regular_frames() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 1000);
    assert(worker.Start({}, "default", {}));
    advance(1100);
    wait_for([] { return probe->present > 0; });
    assert(worker.State().metrics_generation == 0);
    advance(5100);
    wait_for([] { return probe->content > 0; });
    assert(worker.State().metrics_generation == 0);
    advance(1100);
    poll([&] { return worker.State().metrics_generation != 0; });
    const auto state = worker.State();
    assert(state.metrics.frames > 0);
    assert(state.metrics.sent_frames_per_second >= 0.0f);
    worker.RequestStop();
  }
  join_tasks();
}

void test_snapshot_allocation_and_lifetime() {
  using esphome::pixoo64::adapters::async::SnapshotBuffer;
  struct Value { int n = 7; };
  const size_t allocations_before = heap_allocation_attempts.load();
  const size_t frees_before = heap_frees.load();
  {
    SnapshotBuffer<Value> buffer;
    buffer.Publish({42});
    Value out{99};
    assert(!buffer.Read(&out) && out.n == 99 && !buffer.Read(nullptr));
    assert(!buffer.has_value() && buffer.Get().n == 7);
    buffer.Clear();
    fail_spiram_allocation = true;
    assert(!buffer.Initialize());
    buffer.Publish({42});
    assert(!buffer.has_value() && buffer.Get().n == 7);
    fail_spiram_allocation = false;
    assert(buffer.Initialize() && buffer.Initialize());
    assert(heap_allocation_attempts.load() == allocations_before + 2);
    assert(last_heap_caps.load() == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(!buffer.has_value());
    buffer.Publish({42});
    assert(buffer.has_value() && buffer.Get().n == 42);
    assert(buffer.Read(&out) && out.n == 42);
    buffer.Clear();
    assert(!buffer.Read(&out) && out.n == 42);
    assert(!buffer.has_value() && buffer.Get().n == 7);
  }
  assert(heap_frees.load() == frees_before + 1);
}

void test_commands_and_backpressure() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    start_running(worker);
    WorkerCommand light; light.kind = WorkerCommandKind::kLight; light.light = {true, .4f}; light.brightness_intent = true; light.sequence = 1; submit(worker, std::move(light));
    WorkerCommand dash; dash.kind = WorkerCommandKind::kDashboard; dash.dashboard = "mic"; dash.sequence = 2; submit(worker, std::move(dash));
    WorkerCommand note; note.kind = WorkerCommandKind::kNotification; note.notification.reset(make_notification()); note.notification->notification.text = "hello"; note.notification->has_sound = true; note.sequence = 3; submit(worker, std::move(note));
    processed(worker, 3);
    wait_for([] { return probe->overlays > 0; });
    WorkerCommand solar_on; solar_on.kind = WorkerCommandKind::kSolarEnabled; solar_on.enabled = true; solar_on.sequence = 4; submit(worker, std::move(solar_on));
    WorkerCommand solar_off; solar_off.kind = WorkerCommandKind::kSolarEnabled; solar_off.enabled = false; solar_off.sequence = 5; submit(worker, std::move(solar_off));
    WorkerCommand timer; timer.kind = WorkerCommandKind::kTimerStart; timer.integer = 30; timer.sequence = 6; submit(worker, std::move(timer));
    processed(worker, 6);
    assert(worker.State().timing.kind == pixoo::TimingKind::kTimer);
    std::vector<WorkerOutput> outputs; drain(worker, outputs);
    bool mic = false, sound = false;
    for (auto &out : outputs) { mic |= out.kind == WorkerOutputKind::kMicrophoneEnabled && out.flag; sound |= out.kind == WorkerOutputKind::kSoundPlay; }
    assert(mic && sound);

    block_next(worker, 7);
    auto before = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < 32; ++i) {
      WorkerCommand c; c.kind = WorkerCommandKind::kClearOverlays; c.sequence = 8 + i;
      submit(worker, std::move(c));
      (void) worker.State(); drain(worker, outputs);
    }
    WorkerCommand rejected; rejected.kind = WorkerCommandKind::kNotification; rejected.notification.reset(make_notification()); rejected.notification->notification.text = "retained"; rejected.sequence = 40;
    assert(!worker.Submit(std::move(rejected)));
    assert(rejected.notification && std::string(rejected.notification->notification.text.c_str()) == "retained" && rejected.sequence == 40);
    WorkerCommand rejected_light;
    rejected_light.kind = WorkerCommandKind::kLight;
    rejected_light.light = {false, .4f};
    rejected_light.sequence = 41;
    assert(!worker.Submit(std::move(rejected_light)));
    for (auto kind : {WorkerCommandKind::kSolarEnabled, WorkerCommandKind::kSolarLevels}) {
      WorkerCommand setting; setting.kind = kind; setting.sequence = 42;
      assert(!worker.Submit(std::move(setting)));
    }
    assert(std::chrono::steady_clock::now() - before < 1s);
    unblock(); processed(worker, 39);
    worker.RequestStop(); poll([&] { return worker.IsStopped(); });
  }
  join_tasks(); assert(p.shutdown == 1 && p.released);
}

struct SimulatedLight {
  explicit SimulatedLight(RenderWorker &worker) : worker(worker) { sync.Restore(remote); }

  bool Perform(pixoo::LightState state) {
    // ESPHome merges omitted fields before notifying its listener. Its
    // post-listener automatic save is disabled for this entity.
    remote = state;
    const bool brightness_intent = sync.ObserveLight(remote);
    if (guard.ConsumeIfExpected(remote)) return true;
    ++external_calls;
    WorkerCommand command;
    command.kind = WorkerCommandKind::kLight;
    command.sequence = ++sequence;
    command.light = remote;
    command.brightness_intent = brightness_intent;
    const bool accepted = worker.Submit(std::move(command));
    if (accepted) sync.Accepted(last_admitted = sequence);
    else sync.Rejected(last_admitted);
    return accepted;
  }

  bool Power(bool on) { return Perform({on, remote.brightness}); }

  void Publish(pixoo::LightState state) {
    if (remote.on == state.on && remote.brightness == state.brightness) return;
    publications.push_back(state);
    guard.Expect(state);
    Perform(state);
  }

  void PersistAndReconcile() {
    const auto state = worker.State();
    sync.PersistConfigured(state.configured_light, [&](pixoo::LightState light) {
      ++saves;
      saved = light;
      return true;
    });
    sync.Reconcile(state, false, [&](pixoo::LightState light) {
      ++repair_calls;
      Publish(light);
    });
  }

  void DrainLight() {
    WorkerOutput output;
    while (worker.ReadOutput(&output)) {
      if (output.kind != WorkerOutputKind::kLight || !sync.ShouldPublish(output)) continue;
      ++output_calls;
      Publish(output.light);
    }
  }

  RenderWorker &worker;
  LightEntitySync sync;
  pixoo::LightStatePublicationGuard guard;
  pixoo::LightState remote{true, .4f}, saved = remote;
  uint32_t sequence = 0, last_admitted = 0;
  unsigned external_calls = 0, repair_calls = 0, output_calls = 0, saves = 0;
  std::vector<pixoo::LightState> publications;
};

void test_rejected_light_publication_is_reconciled(bool newer_input) {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    start_running(worker, {true, .4f}, {true, 1.0f, .2f});
    SimulatedLight entity(worker);
    auto &sequence = entity.sequence;

    WorkerCommand elevation;
    elevation.kind = WorkerCommandKind::kSolarElevation;
    elevation.value = -6.0f;
    elevation.sequence = ++sequence;
    submit(worker, std::move(elevation));
    processed(worker, sequence);
    entity.DrainLight();
    assert(entity.remote.brightness == .2f && entity.saved.brightness == .4f);

    block_next(worker, ++sequence);
    for (unsigned i = 0; i < 31; ++i) {
      WorkerCommand command;
      command.kind = WorkerCommandKind::kClearOverlays;
      command.sequence = ++sequence;
      submit(worker, std::move(command));
    }
    assert(entity.Power(false));
    assert(!entity.Perform({true, .9f}));
    assert(entity.remote.on && entity.saved.on && entity.saved.brightness == .4f);
    entity.PersistAndReconcile();
    assert(entity.repair_calls == 0 && entity.remote.brightness == .9f && entity.saves == 0);
    unblock();
    processed(worker, entity.last_admitted);

    if (newer_input) {
      // An accepted publication arriving before repair supersedes the older one.
      assert(worker.RequestFirmwareUpdate(101));
      poll([&] { return worker.State().update_completed_sequence == 101; });
      assert(entity.Perform({true, .6f}));
      entity.PersistAndReconcile();
      assert(entity.repair_calls == 0 && entity.remote.on && entity.remote.brightness == .6f);
      assert(!entity.saved.on && entity.saved.brightness == .4f);
      worker.ResumeFirmwareUpdate(101);
      processed(worker, entity.last_admitted);
    } else {
      // This automatic publication is already included in the repair snapshot,
      // but remains queued when the main task takes that snapshot.
      WorkerCommand levels;
      levels.kind = WorkerCommandKind::kSolarLevels;
      levels.value = 1.0f;
      levels.second_value = .25f;
      levels.sequence = ++sequence;
      submit(worker, std::move(levels));
      processed(worker, sequence);
    }
    entity.PersistAndReconcile();
    entity.DrainLight();
    assert(entity.output_calls == 1 && entity.repair_calls == 1);
    if (newer_input) {
      assert(entity.remote.on && entity.remote.brightness == .6f);
      assert(entity.saved.on && entity.saved.brightness == .6f);
      assert(!worker.State().solar_enabled && entity.external_calls == 3);
      assert(entity.publications.size() == 1);
    } else {
      assert(!entity.remote.on && entity.remote.brightness == .25f);
      assert(!entity.saved.on && entity.saved.brightness == .4f);
      assert(worker.State().solar_enabled && entity.external_calls == 2);
      assert(entity.publications.size() == 2);
    }
    worker.RequestStop();
  }
  join_tasks();
}

void test_panel_fault_reconciles_admitted_light() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    start_running(worker, {true, .4f}, {true, 1.0f, .2f});
    SimulatedLight entity(worker);
    WorkerCommand elevation;
    elevation.kind = WorkerCommandKind::kSolarElevation;
    elevation.value = -6.0f;
    elevation.sequence = ++entity.sequence;
    submit(worker, std::move(elevation));
    processed(worker, entity.sequence);
    assert(worker.RequestFirmwareUpdate(42));
    poll([&] { return worker.State().update_completed_sequence == 42; });
    assert(entity.Perform({false, .9f}));
    {
      std::lock_guard<std::mutex> lock(p.mutex);
      p.inject_service_fault = true;
    }
    poll([&] { return worker.State().panel_fault; });
    entity.PersistAndReconcile();
    assert(entity.repair_calls == 0 && !entity.remote.on && entity.remote.brightness == .9f);
    assert(entity.Perform({false, .8f}));
    worker.ResumeFirmwareUpdate(42);
    processed(worker, entity.last_admitted);
    entity.PersistAndReconcile();
    entity.DrainLight();
    assert(entity.repair_calls == 1 && entity.output_calls == 0);
    assert(entity.remote.on && entity.remote.brightness == .2f);
    assert(entity.saves == 0 && entity.saved.on && entity.saved.brightness == .4f);
    assert(worker.State().solar_enabled);
    worker.RequestStop();
  }
  join_tasks();
}

void test_solar_settings_keep_user_order() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    start_running(worker, {true, .4f}, {true, 1.0f, .2f});
    uint32_t sequence = 0;
    auto elevation = [&] {
      WorkerCommand c; c.kind = WorkerCommandKind::kSolarElevation;
      c.value = -6.0f; c.sequence = ++sequence; submit(worker, std::move(c));
      processed(worker, sequence);
    };
    auto levels = [&](float night) {
      WorkerCommand c; c.kind = WorkerCommandKind::kSolarLevels;
      c.value = 1.0f; c.second_value = night; c.sequence = ++sequence; submit(worker, std::move(c));
    };
    auto solar = [&](bool enabled) {
      WorkerCommand c; c.kind = WorkerCommandKind::kSolarEnabled;
      c.enabled = enabled; c.sequence = ++sequence; submit(worker, std::move(c));
    };
    elevation();
    assert(worker.State().effective_light.brightness == .2f);
    block_next(worker, ++sequence);
    levels(.6f); solar(false); levels(.3f); solar(true);
    unblock(); processed(worker, sequence);
    elevation();
    const auto state = worker.State();
    assert(state.solar_enabled && state.configured_light.brightness == .6f);
    assert(state.effective_light.brightness == .3f);
    worker.RequestStop();
  }
  join_tasks();
}

void test_solar_power_only_preserves_restored_manual_brightness(bool physical_button) {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  const pixoo::SolarBrightnessConfig solar{true, 1.0f, .2f};
  pixoo::LightState saved;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    start_running(worker, {true, .4f}, solar);
    SimulatedLight entity(worker);
    auto elevation = [&](float degrees) {
      WorkerCommand command;
      command.kind = WorkerCommandKind::kSolarElevation;
      command.value = degrees;
      command.sequence = ++entity.sequence;
      submit(worker, std::move(command));
      processed(worker, entity.sequence);
    };
    elevation(-6.0f);
    entity.DrainLight();
    entity.PersistAndReconcile();
    assert(entity.remote.on && entity.remote.brightness == .2f && entity.saves == 0);

    elevation(6.0f);
    if (physical_button) {
      entity.DrainLight();
      WorkerCommand pressed;
      pressed.kind = WorkerCommandKind::kPowerPressed;
      pressed.sequence = ++entity.sequence;
      submit(worker, std::move(pressed));
      advance(60);
      WorkerCommand released;
      released.kind = WorkerCommandKind::kPowerReleased;
      released.sequence = ++entity.sequence;
      submit(worker, std::move(released));
    } else {
      // The new effective level is queued, but the power call merges the old
      // entity level. It must not be interpreted as a manual adjustment.
      assert(entity.remote.brightness == .2f && worker.State().effective_light.brightness == 1.0f);
      assert(entity.Power(false));
    }
    processed(worker, entity.sequence);
    entity.DrainLight();
    entity.PersistAndReconcile();
    assert(worker.State().solar_enabled);
    assert(!entity.remote.on && entity.remote.brightness == 1.0f);
    assert(!entity.saved.on && entity.saved.brightness == .4f && entity.saves == 1);
    assert(entity.external_calls == (physical_button ? 0u : 1u));
    assert(entity.publications.size() == (physical_button ? 3u : 2u));
    saved = entity.saved;

    if (!physical_button) {
      // A genuine adjustment can equal the pending automatic level. Intent
      // depends on the entity's previous level, not on the worker's level.
      elevation(-6.0f);
      assert(entity.Perform({false, .2f}));
      processed(worker, entity.sequence);
      entity.DrainLight();
      entity.PersistAndReconcile();
      assert(!worker.State().solar_enabled);
      assert(!entity.saved.on && entity.saved.brightness == .2f && entity.saves == 2);
      assert(entity.publications.size() == 2);
    }
    worker.RequestStop();
  }
  join_tasks();

  // RESTORE_AND_ON forces power on while restoring the saved brightness.
  Probe reboot_probe; probe = &reboot_probe; reboot_probe.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    assert(worker.Start({true, saved.brightness}, "default", solar));
    assert(worker.State().effective_light.on && worker.State().effective_light.brightness == .4f);
    WorkerCommand elevation;
    elevation.kind = WorkerCommandKind::kSolarElevation;
    elevation.value = 6.0f;
    elevation.sequence = 1;
    submit(worker, std::move(elevation));
    processed(worker, 1);
    assert(worker.State().effective_light.brightness == 1.0f);
    assert(worker.State().configured_light.brightness == .4f);
    worker.RequestStop();
  }
  join_tasks();
}

void test_final_light_snapshot_without_poll(bool ota) {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    start_running(worker, {true, .4f}, {true, 1.0f, .2f});
    SimulatedLight entity(worker);
    assert(entity.Perform({false, .65f}));
    processed(worker, entity.last_admitted);
    if (ota) {
      assert(worker.RequestFirmwareUpdate(42));
      poll([&] { return worker.State().update_completed_sequence == 42; });
    }
    // No periodic preference poll or solar publication drain before shutdown.
    worker.RequestStop();
    poll([&] { return worker.IsStopped(); });
    const auto final = worker.State();
    assert(!final.configured_light.on && final.configured_light.brightness == .65f);
    assert(!final.solar_enabled);
    assert(entity.saved.on && entity.saved.brightness == .4f);
    entity.PersistAndReconcile();
    assert(!entity.saved.on && entity.saved.brightness == .65f);
  }
  join_tasks();
}

void test_queued_light_off_cancels_overlay_before_on() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0); start_running(worker);
    auto notify = [&](uint32_t sequence) {
      WorkerCommand command;
      command.kind = WorkerCommandKind::kNotification;
      command.sequence = sequence;
      command.notification.reset(make_notification());
      command.notification->notification.text = "hello";
      command.notification->requested_duration_ms = 30000;
      command.notification->has_sound = true;
      submit(worker, std::move(command));
    };
    notify(1);
    wait_for([&] { return p.overlays > 0; });
    std::vector<WorkerOutput> outputs;
    poll([&] {
      drain(worker, outputs);
      return std::any_of(outputs.begin(), outputs.end(), [](const auto &out) {
        return out.sequence == 1 && out.kind == WorkerOutputKind::kSoundPlay;
      });
    });

    block_next(worker, 2);
    notify(3);
    uint32_t sequence = 4;
    for (bool on : {false, true}) {
      WorkerCommand light;
      light.kind = WorkerCommandKind::kLight;
      light.light = {on, 1.0f};
      light.sequence = sequence++;
      submit(worker, std::move(light));
    }
    int frames, overlays;
    { std::lock_guard<std::mutex> lock(p.mutex); frames = p.content; overlays = p.overlays; }
    unblock();
    processed(worker, 5);
    outputs.clear();
    drain(worker, outputs);
    assert(std::any_of(outputs.begin(), outputs.end(), [](const auto &out) {
      return out.sequence == 4 && out.kind == WorkerOutputKind::kSoundStop;
    }));

    advance(1100);
    wait_for([&] { return p.content > frames; });
    { std::lock_guard<std::mutex> lock(p.mutex); assert(p.overlays == overlays); }
    worker.RequestStop(); poll([&] { return worker.IsStopped(); });
  }
  join_tasks();
}

void test_delayed_commands_and_coalescing() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0); start_running(worker);
    block_next(worker, 1);
    for (uint32_t i = 0; i < 31; ++i) {
      WorkerCommand c; c.kind = WorkerCommandKind::kClearOverlays; c.sequence = 2 + i;
      submit(worker, std::move(c));
    }
    WorkerCommand pressed; pressed.kind = WorkerCommandKind::kPowerPressed; pressed.sequence = 34;
    submit(worker, std::move(pressed));
    advance(60);
    WorkerCommand released; released.kind = WorkerCommandKind::kPowerReleased; released.sequence = 35;
    submit(worker, std::move(released));
    for (uint32_t i = 0; i < 100; ++i) {
      WorkerCommand c; c.kind = WorkerCommandKind::kDashboard; c.dashboard = "latest-" + std::to_string(i); c.sequence = 36 + i;
      submit(worker, std::move(c));
    }
    WorkerCommand timer; timer.kind = WorkerCommandKind::kTimerStart; timer.integer = 10; timer.sequence = 136;
    submit(worker, std::move(timer));
    assert(worker.RequestFirmwareUpdate(123));
    advance(5000);
    unblock();
    poll([&] { return worker.State().update_completed_sequence == 123; });
    assert(worker.State().processed_sequence == 1);
    worker.ResumeFirmwareUpdate(123);
    processed(worker, 136);
    assert(worker.State().timing.kind == pixoo::TimingKind::kTimer);
    assert(worker.State().timing.value_ms > 9000);
    std::vector<WorkerOutput> outputs; drain(worker, outputs);
    bool switched_off = false;
    for (const auto &out : outputs) switched_off |= out.kind == WorkerOutputKind::kLight && !out.light.on;
    assert(switched_off);
    worker.RequestStop(); poll([&] { return worker.IsStopped(); });
  }
  join_tasks();
}

constexpr uint32_t kOutputCapacity = 32;

void submit_elevation(RenderWorker &worker, uint32_t sequence) {
  WorkerCommand cmd;
  cmd.kind = WorkerCommandKind::kSolarElevation;
  cmd.sequence = sequence;
  cmd.value = sequence % 2 ? 6.0f : -6.0f;
  submit(worker, std::move(cmd));
}

void fill_output_fifo(RenderWorker &worker) {
  assert(worker.Start({false, .4f}, "default", {true, 1.0f, .2f}));
  std::vector<WorkerOutput> startup; drain(worker, startup);
  for (uint32_t i = 1; i <= kOutputCapacity; ++i) {
    submit_elevation(worker, i);
    processed(worker, i);
  }
}

void block_on_light_output(RenderWorker &worker) {
  const unsigned before = probe->worker_delays.load();
  submit_elevation(worker, kOutputCapacity + 1);
  // Wait for repeated yields with no completed command: the worker is retrying
  // the full FIFO rather than merely waiting to take the command.
  poll([&] { return probe->worker_delays.load() >= before + 2; });
  assert(worker.State().processed_sequence == kOutputCapacity);
}

void expect_light_output(RenderWorker &worker, uint32_t sequence) {
  WorkerOutput output;
  assert(worker.ReadOutput(&output) && output.kind == WorkerOutputKind::kLight);
  assert(output.sequence == sequence && output.light.brightness == (sequence % 2 ? 1.0f : .2f));
}

void test_reboot_with_full_output_fifo(bool blocked) {
  Probe p; probe = &p; Renderer renderer;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    fill_output_fifo(worker);
    if (blocked) block_on_light_output(worker);
    assert(worker.RequestReboot());
    // The later OTA acknowledgement observes the reboot barrier without
    // consuming any output. An off panel has no capture or frame to suspend.
    assert(worker.RequestFirmwareUpdate(42));
    poll([&] { return worker.State().update_completed_sequence == 42; });
    WorkerOutput output;
    assert(worker.ReadOutput(&output) && output.kind == WorkerOutputKind::kReboot);
    for (uint32_t i = 1; i <= kOutputCapacity; ++i) expect_light_output(worker, i);
    assert(!worker.ReadOutput(&output));
    worker.RequestStop();
  }
  join_tasks();
}

void test_factory_reset_with_full_output_fifo() {
  Probe p; probe = &p; Renderer renderer;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    fill_output_fifo(worker);
    WorkerCommand pressed; pressed.kind = WorkerCommandKind::kPowerPressed;
    pressed.sequence = kOutputCapacity + 1;
    submit(worker, std::move(pressed));
    advance(10000);
    WorkerCommand released; released.kind = WorkerCommandKind::kPowerReleased;
    released.sequence = kOutputCapacity + 2;
    submit(worker, std::move(released));
    processed(worker, kOutputCapacity + 2);
    assert(worker.RequestReboot());
    assert(worker.RequestFirmwareUpdate(42));
    poll([&] { return worker.State().update_completed_sequence == 42; });
    WorkerOutput output;
    assert(worker.ReadOutput(&output) && output.kind == WorkerOutputKind::kFactoryReset);
    for (uint32_t i = 1; i <= kOutputCapacity; ++i) expect_light_output(worker, i);
    assert(!worker.ReadOutput(&output));
    worker.RequestStop();
  }
  join_tasks();
}

void test_update_retains_blocked_output() {
  Probe p; probe = &p; Renderer renderer;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    fill_output_fifo(worker);
    block_on_light_output(worker);
    assert(worker.RequestFirmwareUpdate(42));
    const unsigned before = p.worker_delays.load();
    poll([&] { return p.worker_delays.load() >= before + 2 || worker.State().update_completed_sequence == 42; });
    assert(worker.State().update_completed_sequence != 42);
    expect_light_output(worker, 1);
    poll([&] { return worker.State().update_completed_sequence == 42; });
    for (uint32_t i = 2; i <= kOutputCapacity + 1; ++i) expect_light_output(worker, i);
    WorkerOutput output;
    assert(!worker.ReadOutput(&output));
    worker.RequestStop();
  }
  join_tasks();
}

void test_flood_does_not_starve_frames_or_update() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0); start_running(worker);
    int frames;
    { std::lock_guard<std::mutex> lock(p.mutex); frames = p.content; }
    std::atomic<bool> running{true};
    std::thread producer([&] {
      uint32_t sequence = 1;
      while (running.load()) {
        WorkerCommand command; command.kind = WorkerCommandKind::kClearOverlays;
        command.sequence = sequence++;
        worker.Submit(std::move(command));
      }
    });
    wait_for([&] { return p.content > frames + 2; });
    assert(worker.RequestFirmwareUpdate(321));
    poll([&] { return worker.State().update_completed_sequence == 321; });
    assert(worker.State().update_succeeded);
    running.store(false); producer.join();
    worker.RequestStop(); poll([&] { return worker.IsStopped(); });
  }
  join_tasks();
}

void test_stop_blocked() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0); start_running(worker);
    block_next(worker, 1); worker.RequestStop();
    assert(!worker.IsStopped());
    { std::lock_guard<std::mutex> lock(p.mutex); assert(!p.released && p.shutdown == 0); }
    unblock(); poll([&] { return worker.IsStopped(); });
    { std::lock_guard<std::mutex> lock(p.mutex); assert(p.released && p.shutdown == 1); }
  }
  join_tasks();
}

void test_update_barrier() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0); start_running(worker);
    WorkerCommand dashboard; dashboard.kind = WorkerCommandKind::kDashboard;
    dashboard.dashboard = "mic"; dashboard.sequence = 1;
    submit(worker, std::move(dashboard));
    processed(worker, 1);
    std::vector<WorkerOutput> outputs; drain(worker, outputs);
    const auto mic_change = [](bool enabled) {
      return [enabled](const WorkerOutput &out) {
        return out.kind == WorkerOutputKind::kMicrophoneEnabled && out.flag == enabled;
      };
    };
    assert(std::count_if(outputs.begin(), outputs.end(), mic_change(true)) == 1);

    assert(worker.RequestFirmwareUpdate(10));
    poll([&] { return worker.State().update_completed_sequence == 10; });
    assert(worker.State().update_succeeded);
    outputs.clear(); drain(worker, outputs);
    assert(std::count_if(outputs.begin(), outputs.end(), mic_change(false)) == 1);
    int frames, loops;
    { std::lock_guard<std::mutex> lock(p.mutex); assert(p.forced == 1); frames = p.content; loops = p.loops; }
    // Observe actual service iterations, rather than assuming a sleep paused rendering.
    wait_for([&] { return p.loops >= loops + 5; });
    { std::lock_guard<std::mutex> lock(p.mutex); assert(p.content == frames); }
    assert(worker.RequestFirmwareUpdate(11));
    poll([&] { return worker.State().update_completed_sequence == 11; });
    assert(worker.State().update_succeeded);
    { std::lock_guard<std::mutex> lock(p.mutex); assert(p.forced == 2); loops = p.loops; }
    WorkerCommand reboot; reboot.kind = WorkerCommandKind::kReboot; reboot.sequence = 12; submit(worker, std::move(reboot));
    worker.ResumeFirmwareUpdate(10);
    wait_for([&] { return p.loops >= loops + 5; });
    { std::lock_guard<std::mutex> lock(p.mutex); assert(p.content == frames); }
    assert(worker.State().processed_sequence != 12);
    outputs.clear(); drain(worker, outputs);
    assert(std::none_of(outputs.begin(), outputs.end(), mic_change(true)));
    worker.ResumeFirmwareUpdate(11);
    processed(worker, 12);
    WorkerCommand empty_note; empty_note.kind = WorkerCommandKind::kNotification; empty_note.sequence = 13;
    submit(worker, std::move(empty_note));
    processed(worker, 13);
    outputs.clear(); drain(worker, outputs);
    assert(std::count_if(outputs.begin(), outputs.end(), mic_change(true)) == 1);
    bool saw_reboot = false;
    for (const auto &out : outputs) saw_reboot |= out.kind == WorkerOutputKind::kReboot && out.sequence == 12;
    assert(saw_reboot);
    wait_for([&] { return p.content > frames; });
    worker.RequestStop(); poll([&] { return worker.IsStopped(); });
  }
  join_tasks();
}

struct SimulatedBuzzer {
  bool sounding = true;
  bool zero_duty_latched = false;
  unsigned plays = 0;
  unsigned stops = 0;

  void Play() { ++plays; sounding = true; }
  bool StopAndService() {
    ++stops;
    if (zero_duty_latched) sounding = false;
    return !sounding;
  }
};

void test_update_drains_queued_play_before_silencing_buzzer(bool stopped) {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    SimulatedBuzzer buzzer;
    // The startup Play stays queued until the main task's final OTA drain.
    assert(worker.Start({}, "default", {}));
    advance(1100);
    wait_for([] { return probe->present > 0; });
    if (stopped) {
      worker.RequestStop();
      poll([&] { return worker.IsStopped(); });
    } else {
      assert(worker.RequestFirmwareUpdate(42));
      poll([&] { return worker.State().update_completed_sequence == 42; });
    }
    auto drain_outputs = [&] {
      WorkerOutput output;
      while (worker.ReadOutput(&output)) {
        if (output.kind != WorkerOutputKind::kSoundPlay) continue;
        assert(buzzer.stops == 0);
        buzzer.Play();
      }
    };
    assert(!ServiceOtaSound(drain_outputs, &buzzer));
    assert(buzzer.plays == 1 && buzzer.stops == 1 && buzzer.sounding);
    buzzer.zero_duty_latched = true;
    assert(ServiceOtaSound(drain_outputs, &buzzer));
    assert(buzzer.plays == 1 && !buzzer.sounding);
    worker.RequestStop();
  }
  join_tasks();
}

void test_update_silences_buzzer_without_worker() {
  SimulatedBuzzer buzzer;
  buzzer.zero_duty_latched = true;
  assert(ServiceOtaSound([] {}, &buzzer));
  assert(buzzer.stops == 1 && !buzzer.sounding);
}

void test_reboot_control_during_update() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    assert(!worker.RequestReboot());
    start_running(worker);
    assert(worker.RequestFirmwareUpdate(456));
    poll([&] { return worker.State().update_completed_sequence == 456; });
    for (uint32_t i = 0; i < 32; ++i) {
      WorkerCommand command; command.kind = WorkerCommandKind::kTimingPause; command.sequence = i + 1;
      submit(worker, std::move(command));
    }
    WorkerCommand overflow; overflow.kind = WorkerCommandKind::kTimingPause;
    assert(!worker.Submit(std::move(overflow)));
    assert(worker.RequestReboot());
    bool saw_reboot = false;
    poll([&] {
      WorkerOutput output;
      while (worker.ReadOutput(&output)) saw_reboot |= output.kind == WorkerOutputKind::kReboot;
      return saw_reboot;
    });
    assert(worker.State().processed_sequence == 0);
    worker.RequestStop();
    assert(!worker.RequestReboot());
    poll([&] { return worker.IsStopped(); });
    assert(!worker.RequestReboot());
  }
  join_tasks();
}

void test_timer_start_replies_under_backpressure() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    ActionRequests requests;
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0); start_running(worker);
    assert(worker.RequestFirmwareUpdate(42));
    poll([&] { return worker.State().update_completed_sequence == 42; });
    uint32_t submissions = 0;
    auto queue = [&](WorkerCommand &&command) {
      command.sequence = ++submissions;
      assert((command.reply == nullptr) == (submissions == 1));
      return worker.SubmitWithResult(std::move(command));
    };
    requests.QueueTimer(6000, 100, queue);
    assert(submissions == 0 && !requests.Pending(100) && !requests.Accepted(100));
    assert(std::string(requests.TimerError(100)).find("5999") != std::string::npos);
    requests.Release(100);

    requests.QueueTimer(1, 0, queue);  // Client without a reply route.
    for (uint32_t id = 1; id < kWorkerCommandCapacity; ++id) {
      requests.QueueTimer(1, id, queue);
      assert(requests.Pending(id) && !requests.Accepted(id));
    }
    requests.Release(1);  // A pending slot cannot be reclaimed.
    auto react = [](WorkerCommand &command) { return PrepareReaction(command, "love"); };
    requests.Queue(100, WorkerCommandKind::kReaction, react, queue);
    assert(submissions == kWorkerCommandCapacity + 1);
    assert(std::string(requests.Error(100)) == "Render worker command queue is full");
    requests.QueueTimer(1, 101, queue);  // No reply slot: must not submit the command.
    assert(submissions == kWorkerCommandCapacity + 1);
    assert(!requests.Pending(101) && !requests.Accepted(101));
    assert(std::string(requests.TimerError(101)) == "Timer start unavailable");
    requests.Release(100);
    worker.RequestStop(); poll([&] { return worker.IsStopped(); });
    for (uint32_t id = 1; id < kWorkerCommandCapacity; ++id) {
      assert(!requests.Pending(id) && !requests.Accepted(id));
      assert(std::string(requests.TimerError(id)) == "Timer start unavailable");
      assert(std::string(requests.Error(id)) == "Render worker stopped before applying the command");
    }
    requests.Release(1);
    requests.Queue(102, WorkerCommandKind::kReaction, react, queue);
    assert(!requests.Pending(102) && std::string(requests.Error(102)) == "Render worker unavailable");
  }
  join_tasks();
}

void test_overlay_admission_replies() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  p.initialize_ok = false;  // Admitted overlays cannot reach the panel in this test.
  {
    ActionRequests requests;
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    assert(worker.Start({false, 0.4f}, "default", {}));
    assert(worker.RequestFirmwareUpdate(42));
    poll([&] { return worker.State().update_completed_sequence == 42; });
    uint32_t sequence = 0;
    auto submit = [&](WorkerCommand &&command) {
      command.sequence = ++sequence;
      if (sequence == 1) assert(command.reply == nullptr);
      return worker.SubmitWithResult(std::move(command));
    };
    auto react = [&](uint32_t id, const std::string &name) {
      return requests.Queue(id, WorkerCommandKind::kReaction,
          [&](WorkerCommand &command) { return PrepareReaction(command, name); }, submit);
    };
    auto notify = [&](uint32_t id, const std::string &text, const std::string &title, bool fail_allocation = false) {
      return requests.Queue(id, WorkerCommandKind::kNotification, [&](WorkerCommand &command) {
        return PrepareNotification(command, text, title, "unknown severity", 0, nullptr,
            [&](size_t n) { return fail_allocation ? nullptr : std::malloc(n); });
      }, submit);
    };
    assert(react(30, "invalid") == ActionResult::kInvalidReaction);
    const std::string too_long(pixoo::kMaximumNotificationTextBytes + 1, 'x');
    assert(notify(31, too_long, "") == ActionResult::kTextTooLong);
    assert(notify(32, "message", too_long) == ActionResult::kTextTooLong);
    assert(notify(33, "message", "title", true) == ActionResult::kAllocationFailed);
    for (uint32_t id = 30; id <= 33; ++id) {
      assert(!requests.Pending(id) && !requests.Accepted(id));
      requests.Release(id);
    }
    assert(sequence == 0);
    assert(react(0, "fire") == ActionResult::kPending);
    assert(!requests.Pending(0) && !requests.Accepted(0));
    for (uint32_t id = 1; id < pixoo::kOverlayQueueCapacity; ++id) {
      assert(notify(id, "message", "title") == ActionResult::kPending);
      assert(requests.Pending(id));
    }
    assert(react(17, "love") == ActionResult::kPending);
    assert(notify(18, "message", "title") == ActionResult::kPending);
    assert(requests.Pending(17) && requests.Pending(18));
    worker.ResumeFirmwareUpdate(42);
    poll([&] { return !requests.Pending(18); });
    for (uint32_t id = 1; id < pixoo::kOverlayQueueCapacity; ++id) {
      assert(requests.Accepted(id) && std::string(requests.Error(id)).empty());
      requests.Release(id);
    }
    for (uint32_t id : {17, 18}) {
      assert(!requests.Accepted(id) && std::string(requests.Error(id)) == "Overlay queue is full");
      requests.Release(id);
    }
    { std::lock_guard<std::mutex> lock(p.mutex); assert(p.overlays == 0 && p.present == 0); }
    WorkerCommand clear; clear.kind = WorkerCommandKind::kClearOverlays;
    assert(submit(std::move(clear)) == ActionResult::kPending);
    assert(react(19, "love") == ActionResult::kPending);
    poll([&] { return !requests.Pending(19); });
    assert(requests.Accepted(19));
    requests.Release(19);

    requests.QueueTimer(1, 20, submit);
    poll([&] { return !requests.Pending(20); });
    assert(requests.Accepted(20));
    requests.Release(20);
    advance(1100);
    poll([&] { return worker.State().timing.phase == pixoo::TimingPhase::kFinished; });
    assert(react(21, "love") == ActionResult::kPending);
    poll([&] { return !requests.Pending(21); });
    assert(!requests.Accepted(21) && std::string(requests.Error(21)).find("finished timer") != std::string::npos);
    requests.Release(21);

    assert(worker.RequestFirmwareUpdate(43));
    poll([&] { return worker.State().update_completed_sequence == 43; });
    assert(notify(22, "message", "title") == ActionResult::kPending && requests.Pending(22));
    worker.RequestStop(); poll([&] { return worker.IsStopped(); });
    assert(!requests.Pending(22) && !requests.Accepted(22));
    assert(std::string(requests.Error(22)) == "Render worker stopped before applying the command");
    requests.Release(22);
  }
  join_tasks();
}

void test_panel_fault_bridge_and_reboot() {
  Probe p; probe = &p; Renderer renderer; p.buffer = renderer.pixels;
  {
    ActionRequests requests;
    Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0);
    start_running(worker);
    uint32_t sequence = 0;
    auto queue = [&](WorkerCommand &&command) {
      command.sequence = ++sequence;
      return worker.SubmitWithResult(std::move(command));
    };
    requests.QueueTimer(300, 91, queue);
    poll([&] { return !requests.Pending(91); });
    assert(requests.Accepted(91) && std::string(requests.TimerError(91)).empty());
    int presents;
    {
      std::lock_guard<std::mutex> lock(p.mutex);
      p.busy = true;
      presents = p.present;
    }
    WorkerCommand dashboard; dashboard.kind = WorkerCommandKind::kDashboard;
    dashboard.dashboard = "mic"; dashboard.sequence = ++sequence;
    submit(worker, std::move(dashboard));
    wait_for([&] { return p.present > presents && p.dashboard == "mic"; });
    assert(!worker.State().panel_fault);
    std::vector<WorkerOutput> outputs; drain(worker, outputs);
    assert(std::any_of(outputs.begin(), outputs.end(), [](const auto &out) {
      return out.kind == WorkerOutputKind::kMicrophoneEnabled && out.flag;
    }));
    { std::lock_guard<std::mutex> lock(p.mutex); p.busy = false; }
    assert(worker.RequestFirmwareUpdate(42));
    poll([&] { return worker.State().update_completed_sequence == 42; });
    assert(worker.State().update_succeeded);
    WorkerCommand light; light.kind = WorkerCommandKind::kLight;
    light.light = {true, 1.0f}; light.sequence = ++sequence;
    submit(worker, std::move(light));
    requests.QueueTimer(1, 92, queue);
    requests.Queue(93, WorkerCommandKind::kReaction,
        [](WorkerCommand &command) { return PrepareReaction(command, "fire"); }, queue);
    assert(requests.Pending(92) && requests.Pending(93));
    {
      std::lock_guard<std::mutex> lock(p.mutex);
      p.inject_service_fault = true;
      presents = p.present;
    }
    poll([&] { return worker.State().panel_fault; });
    assert(worker.State().processed_sequence == 2);
    outputs.clear(); drain(worker, outputs);
    assert(std::any_of(outputs.begin(), outputs.end(), [](const auto &out) {
      return out.kind == WorkerOutputKind::kMicrophoneEnabled && !out.flag;
    }));
    worker.ResumeFirmwareUpdate(42);
    poll([&] { return !requests.Pending(93); });
    assert(worker.State().processed_sequence == 5);
    assert(worker.State().panel_fault && !worker.State().timing.active());
    assert(!requests.Pending(92) && !requests.Accepted(92));
    assert(std::string(requests.TimerError(92)) == "Timer did not start: panel fault");
    assert(!requests.Accepted(93) && std::string(requests.Error(93)) == "Panel fault");
    assert(requests.Accepted(91));  // A later rejection cannot overwrite this call's success.
    requests.Release(93); requests.Release(92); requests.Release(91);
    outputs.clear(); drain(worker, outputs);
    assert(std::none_of(outputs.begin(), outputs.end(), [](const auto &out) {
      return out.kind == WorkerOutputKind::kMicrophoneEnabled && out.flag;
    }));
    assert(worker.RequestFirmwareUpdate(43));
    poll([&] { return worker.State().update_completed_sequence == 43; });
    assert(!worker.State().update_succeeded);
    { std::lock_guard<std::mutex> lock(p.mutex);
      assert(p.present == presents && p.power_on_calls == 1 && p.released);
    }
    assert(worker.RequestReboot());
    poll([&] {
      WorkerOutput output;
      while (worker.ReadOutput(&output)) if (output.kind == WorkerOutputKind::kReboot) return true;
      return false;
    });
    worker.RequestStop();
    poll([&] { return worker.IsStopped(); });
  }
  join_tasks();
  assert(p.shutdown == 1);
}

void test_start_failure() {
  {
    Probe p; probe = &p; p.setup_ok = false; p.setup_fault = true;
    Renderer renderer; Pixoo64Panel panel;
    {
      RenderWorker worker(panel, renderer, 0);
      assert(worker.Start({true, .35f}, "default", {}));
      const auto state = worker.State();
      assert(state.panel_fault && worker.RequestReboot());
      assert(state.configured_light.on && state.configured_light.brightness == .35f);
      assert(state.effective_light.on && state.effective_light.brightness == .35f);
      worker.RequestStop();
    }
    join_tasks();
    assert(p.setup == 1 && p.shutdown == 1 && p.power_on_calls == 0);
  }
  {
    Probe p; probe = &p; Renderer renderer; Pixoo64Panel panel;
    fail_spiram_allocation = true;
    {
      RenderWorker worker(panel, renderer, 0);
      fail_spiram_allocation = false;
      assert(!worker.Start({}, "default", {}));
      assert(worker.IsStopped());
      WorkerCommand command;
      assert(!worker.Submit(std::move(command)));
      WorkerOutput output;
      assert(!worker.ReadOutput(&output));
    }
    assert(p.setup == 0 && p.shutdown == 0 && tasks.empty());
  }
  {
    Probe p; probe = &p; Renderer renderer; Pixoo64Panel panel;
    fail_task_creation = true;
    { RenderWorker worker(panel, renderer, 0); assert(!worker.Start({}, "default", {})); assert(worker.IsStopped()); }
    fail_task_creation = false;
    assert(p.setup == 0 && p.shutdown == 0);
  }
  for (bool panel_failure : {true, false}) {
    Probe p; probe = &p; p.setup_ok = !panel_failure; p.resolve_ok = panel_failure;
    Renderer renderer; p.buffer = renderer.pixels;
    { Pixoo64Panel panel; RenderWorker worker(panel, renderer, 0); assert(!worker.Start({}, "default", {})); }
    join_tasks(); assert(p.setup == 1 && p.shutdown == 1); assert(p.released == !panel_failure);
  }
}
} // namespace

TaskHandle_t xTaskGetCurrentTaskHandle() { return current_task ? static_cast<void *>(current_task) : reinterpret_cast<void *>(1); }
int xPortGetCoreID() { return current_task ? 1 : 0; }
int xTaskCreatePinnedToCore(void (*entry)(void *), const char *, uint32_t stack, void *arg, int priority, TaskHandle_t *out, int core) {
  assert(core == 1 && stack == 8 * 1024 && priority == 1);
  if (fail_task_creation) return 0;
  auto *task = new Task; tasks.push_back(task); if (out) *out = task;
  task->thread = std::thread([=] { current_task = task; entry(arg); current_task = nullptr; }); return pdPASS;
}
void xTaskNotifyGive(TaskHandle_t handle) {
  auto *task = static_cast<Task *>(handle); std::lock_guard<std::mutex> lock(task->mutex); ++task->notifications; task->cv.notify_one();
}
uint32_t ulTaskNotifyTake(int clear, TickType_t ticks) {
  assert(current_task); std::unique_lock<std::mutex> lock(current_task->mutex);
  current_task->cv.wait_for(lock, std::chrono::milliseconds(ticks), [] { return current_task->notifications != 0; });
  auto count = current_task->notifications; if (count) { if (clear) current_task->notifications = 0; else --current_task->notifications; } return count;
}
void vTaskDelay(TickType_t ticks) {
  if (current_task) ++probe->worker_delays;
  std::this_thread::sleep_for(std::chrono::milliseconds(ticks));
}
void vTaskDelete(TaskHandle_t handle) { assert(handle == nullptr && current_task); }
void esp_restart() { std::abort(); }
namespace esphome {
uint32_t millis() { return clock_offset.load() + std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - epoch).count(); }
uint32_t micros() { return millis() * 1000; }
}
namespace esphome::pixoo64 {
Pixoo64Panel::~Pixoo64Panel() = default;
void Pixoo64Panel::setup() { assert(!current_task); }
void Pixoo64Panel::loop() { assert(!current_task); }
void Pixoo64Panel::on_shutdown() { assert(!current_task); }
bool Pixoo64Panel::teardown() { assert(!current_task); return true; }
void Pixoo64Panel::on_powerdown() { assert(!current_task); }
void Pixoo64Panel::dump_config() { assert(!current_task); }
bool Pixoo64Panel::WorkerSetup() { worker_only(); probe->owner = xTaskGetCurrentTaskHandle(); owner_task_.store(probe->owner); std::lock_guard<std::mutex> lock(probe->mutex); fault_latched_.store(probe->setup_fault); ++probe->setup; signal(); return probe->setup_ok; }
void Pixoo64Panel::WorkerLoop() { worker_only(); std::lock_guard<std::mutex> lock(probe->mutex); if (probe->inject_service_fault) fault_latched_.store(true); ++probe->loops; signal(); }
void Pixoo64Panel::WorkerShutdown() { worker_only(); std::lock_guard<std::mutex> lock(probe->mutex); ++probe->shutdown; signal(); }
void Pixoo64Panel::SetPower(bool on) { worker_only(); std::lock_guard<std::mutex> lock(probe->mutex); if (on) ++probe->power_on_calls; }
bool Pixoo64Panel::Initialize() { worker_only(); return probe->initialize_ok; }
void Pixoo64Panel::SetBrightness(float) { worker_only(); }
bool Pixoo64Panel::Present(pixoo::FrameView frame, bool force) {
  worker_only(); assert(frame.data == probe->buffer && frame.size == 64);
  volatile uint8_t consumed = frame.data[0]; (void) consumed;
  std::lock_guard<std::mutex> lock(probe->mutex); ++probe->present; if (force) ++probe->forced; signal(); return !probe->busy;
}
}
int main() {
  test_snapshot_allocation_and_lifetime(); test_metrics_start_with_regular_frames();
  test_queued_light_off_cancels_overlay_before_on(); test_commands_and_backpressure();
  test_rejected_light_publication_is_reconciled(false);
  test_rejected_light_publication_is_reconciled(true);
  test_panel_fault_reconciles_admitted_light();
  test_solar_settings_keep_user_order();
  test_solar_power_only_preserves_restored_manual_brightness(false);
  test_solar_power_only_preserves_restored_manual_brightness(true);
  test_final_light_snapshot_without_poll(false);
  test_final_light_snapshot_without_poll(true);
  test_delayed_commands_and_coalescing();
  test_reboot_with_full_output_fifo(false); test_reboot_with_full_output_fifo(true);
  test_factory_reset_with_full_output_fifo(); test_update_retains_blocked_output();
  test_flood_does_not_starve_frames_or_update(); test_stop_blocked(); test_update_barrier();
  test_update_drains_queued_play_before_silencing_buzzer(false);
  test_update_drains_queued_play_before_silencing_buzzer(true);
  test_update_silences_buzzer_without_worker();
  test_timer_start_replies_under_backpressure(); test_overlay_admission_replies();
  test_reboot_control_during_update(); test_panel_fault_bridge_and_reboot(); test_start_failure();
  std::cout << "render worker threaded tests passed; sizeof(WorkerCommand)=" << sizeof(WorkerCommand) << "; sizeof(RenderWorker)=" << sizeof(RenderWorker) << "\n";
}
