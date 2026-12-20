# Firmware architecture

This document describes the structure, runtime flow, ownership rules, and extension points of the replacement firmware. Feature-specific layouts, colors, animation constants, and tuning values remain defined by the code that implements each feature.

## 1. Scope

The firmware is a modular monolith built around a framework-independent C++ application core. ESPHome supplies provisioning, Wi-Fi, the native API, OTA, entities, fonts, time, logging, and code generation; project code owns device policy, rendering, and the panel adapter.

The firmware replaces the ESP32 application. It does not replace the panel MCU firmware, implement the Divoom app or cloud protocols, or provide a generic board abstraction. Physical interfaces, pin assignments, electrical constraints, and the panel wire protocol are documented in [hardware.md](hardware.md).

## 2. Architecture

### 2.1 Runtime shape

ESPHome YAML is the compile-time composition root. Its schemas validate the configuration, code generation constructs application-lifetime objects, and typed references connect those objects before startup. There is no runtime dependency injection container, service locator, or plugin loader.

`pixoo::FirmwareApp` is the single owner of lifecycle, user-intent, and overlay policy state. Renderer buffers, dashboard animation, weather snapshots, and DSP state remain with their respective components. `FirmwareApp` decides:

- whether the display is off, waiting for panel initialization, showing the boot presentation, running, or disabled by a latched panel fault;
- when the selected dashboard and any overlay must render;
- how power, manual and effective brightness, solar scheduling, buttons, dashboard selection, notifications, reactions, sounds, reboot, and factory reset interact;
- when microphone capture is required; and
- when a rendered frame is presented to the panel.

`FirmwareApp` has no ESPHome, ESP-IDF, FreeRTOS, HTTP, or GPIO types in its public interface. `FirmwareAppComponent` converts application-policy inputs into commands for `RenderWorker`. ESPHome's main loop runs on core 0; the worker owns `FirmwareApp` on core 1 and services it at a 5 ms interval.

```text
Application-policy inputs from entities, API actions, and GPIO buttons
        │
        ▼
FirmwareAppComponent (core 0) ◄────┐
        │ commands               │ outputs and state
        ▼                        │
RenderWorker (core 1) ────────────┘
        │ owns and ticks
        ▼
FirmwareApp
        ├── PanelPort ───────► Pixoo64Panel ─────► panel transport and LED rail gate
        ├── RenderPort ──────► ContentController ─► dashboards and overlays
        │                                           ├► WeatherSource adapter
        │                                           └► NowPlayingSource adapter
        └── Sound, microphone, entity, system, and metrics ports ─► RenderWorker
```

Calls enter through the component and leave through ports:

```text
entities/actions/buttons → worker commands → FirmwareApp → ports → adapters
```

Adapters do not call sibling adapters to implement product policy. An adapter may use framework collaborators internally—for example, the weather adapter uses ESPHome's HTTP client—but coordination between panel, renderer, microphone, sound, and light state remains in `FirmwareApp`.

### 2.2 Ports and adapters

Coarse interfaces are used at boundaries that have a hardware, framework, or test substitute. Most are consumed by `FirmwareApp`; `WeatherSource` and `NowPlayingSource` are content-layer boundaries consumed by their renderers.

| Port | Consumer | Production adapter | Responsibility |
|---|---|---|---|
| `PanelPort` | `FirmwareApp` | `Pixoo64Panel` | Panel power, initialization, brightness, queued frame presentation, and latched transport or power fault status. |
| `RenderPort` | `FirmwareApp` | `ContentController` | Dashboard lookup, boot/update frames, dashboard rendering, notification composition, and reaction composition. |
| `SoundPlayer` | `FirmwareApp` | `RenderWorker` | Queue play/stop requests for the main-task RTTTL adapter. |
| `MicrophonePort` | `FirmwareApp` | `RenderWorker` | Queue capture requests for the main-task microphone adapter. |
| `LightStateSink` | `FirmwareApp` | `RenderWorker` | Queue effective light-state publications; configured light state is carried separately in the worker snapshot. |
| `SolarBrightnessStateSink` | `FirmwareApp` | `RenderWorker` | Queue mode publications for the main-task switch adapter. |
| `SystemPort` | `FirmwareApp` | `RenderWorker` | Request a main-task reboot or preference reset. |
| `FrameMetricsPort` | `FirmwareApp` | `RenderWorker` | Collect regular-frame preparation and deadline metrics for main-task publication. |
| `WeatherSource` | weather rendering layer | `WeatherRouter` | Non-blocking refresh and coherent snapshots from the selected weather provider. |
| `NowPlayingSource` | now-playing rendering layer | `HomeAssistantMediaSource` | Native-API media metadata, visibility-scoped artwork work, and coherent media/artwork snapshots. |

`ContentController` implements both `RenderPort` and `EqualizerLevelsSink`. The microphone adapter publishes levels to the controller, which forwards them to every configured equalizer dashboard. The microphone is therefore bound to the renderer catalog rather than to one selected face.

`FirmwareAppComponent` applies worker outputs through the concrete ESPHome adapters and supplies solar elevation from an ESPHome `sun::Sun` calculator. Only dashboard selection and solar elevation samples keep their latest pending value. User light commands, solar mode and level changes, notifications, reactions, and timing actions share the bounded FIFO. An Off command can cancel overlays and stop sound before an On command, and disabling solar captures the effective level from earlier admitted settings. On queue rejection the adapter reconciles the optimistic solar switch with worker state and retries the persisted day/night levels after earlier admissions have been processed. The component logs a warning when the worker rejects a command because the queue is full or unavailable. Button edges use a separate bounded queue. OTA and reboot requests do not require a command queue slot. The application component requires a finite `update_interval` even without frame metrics, because its polling callback drains worker outputs.

ESPHome's remote-values listener receives merged light state, not the call's original fields. The adapter compares brightness with the last observed entity level, including its own publications, and sends that brightness intent with the power state to the worker. A call that leaves the entity level unchanged is treated as power-only, even when a newer effective level is waiting to be published. The adapter identifies native flash calls from the order of ESPHome's target-reached and remote-value callbacks and cancels them before another call can inherit the temporary values. Neither the flash nor its rollback becomes a worker command. After ESPHome restores brightness and forces the light on at startup (`RESTORE_AND_ON`), the adapter disables automatic saving of remote values and saves only the worker's configured power and manual brightness in that same preference. Effective-brightness publications do not write the preference. Safe reboot, including after a successful firmware OTA, flushes configured light and solar mode from the same stopped-worker snapshot. Factory reset skips that flush.

If a light command cannot enter the queue or is discarded because of a latched panel fault, the component restores the effective entity state on a later main-task update, after the worker has accounted for earlier admissions and any newer admitted light call. The adapter suppresses its own publication callbacks and skips queued light outputs already covered by the worker snapshot. The rejection does not replace or reorder a queued command.

### 2.3 Ownership and lifetime

- ESPHome code generation owns the concrete components for the lifetime of the device application.
- `RenderWorker` constructs and owns one `FirmwareApp` after panel setup.
- The main task captures input snapshots; the worker owns dashboard animation, drawing, and panel operations.
- `FirmwareApp` owns application state and the bounded 16-entry overlay FIFO.
- `ContentController` owns the dashboard catalog and reusable framebuffer storage.
- Dashboard pointers and injected port pointers are non-owning and remain fixed after setup.
- `FrameView` is a borrowed view into renderer-owned storage. `PanelPort::Present` consumes it synchronously and must not retain it.
- Hardware adapters own their peripheral handles, retained transfer storage, workers, queues, and teardown state.
- Cross-task state uses an explicit queue, lock, atomic handoff, or ownership swap; `volatile` is not used as synchronization.

The microphone callback uses a single-producer/single-consumer atomic handoff for completed sample windows. Background workers follow a cooperative stop sequence: request stop, wake the worker, wait for acknowledgement, then release captured state.

### 2.4 Dependency direction

1. `pixoo_protocol` depends only on the C++ standard library.
2. `pixoo_content` contains standalone content-domain models and depends only on the C++ standard library.
3. `pixoo_app` depends on `pixoo_protocol` for frame-output policy and otherwise communicates through its own value types and ports.
4. ESPHome adapters depend inward on application ports, content models, and protocol types.
5. Only YAML and Python code generation name and connect concrete adapters.
6. Production board values originate in `esphome/hardware/pixoo64_rev1.yaml`; component schemas also encode required invariants such as the reserved panel power pin and timer. Protocol and application code contain no board pin assignments.
7. Product state has one owner in `FirmwareApp`; ESPHome entity state is an external representation and input, not a second policy engine.

ESPHome `packages:` organize YAML but do not create runtime boundaries. The files are merged before validation; cross-component wiring belongs in the device composition.

## 3. Repository layers

```text
pixoo_protocol/
  include/ src/        panel command constants, frame encoder, framebuffer,
                       and receive-side UART parser
  test/                protocol and framebuffer unit tests

pixoo_app/
  include/ src/        FirmwareApp, application ports and value types,
                       timezone catalog, sound vocabulary, frame metrics,
                       and FrameOutput policy
  test/                lifecycle, scheduling, button, overlay, sound,
                       output, and metrics tests using fake ports

pixoo_content/
  include/ src/        framework-independent weather, now-playing, equalizer,
                       clock, and DDP models
  test/                content-model, animation, DSP, and clock tests

esphome/
  components/pixoo64/          ESPHome application, panel, weather, now-playing,
                               sound, microphone, and timezone adapters
  components/pixoo64_content/  renderer, dashboards, drawing utilities,
                               notifications, and reactions
  hardware/pixoo64_rev1.yaml   production board profile
  pixoo64.yaml                 deployable composition root
  tests/config_validation/     schema and wiring tests
  tests/render_test/           deterministic host rendering and snapshots
```

### 3.1 `pixoo_protocol`

This layer owns only the panel data contract:

- command IDs and fixed frame geometry in `pixoo_cmd.h`;
- panel-frame encoding in `pixoo_frame.*`;
- the 64×64 RGB framebuffer in `pixoo_framebuffer.*`; and
- the receive-side panel UART parser in `pixoo_uart.*`.

It does not own brightness policy, resend cadence, rendering, GPIOs, or transport handles.

### 3.2 `pixoo_app`

This is the policy layer. `firmware_app.h` defines the ports, application configuration, lifecycle phases, public commands, and `FirmwareApp` state. `app_state.h` contains shared values such as `LightState`, `Notification`, `Reaction`, and `Overlay`.

`FrameOutput` scales frame bytes for brightness and decides whether an unchanged frame must be resent using the interval supplied by its caller. It belongs in this layer rather than `pixoo_protocol`: those transformations and comparisons are presentation behavior, not requirements of the wire format. The production panel adapter owns the concrete maximum resend interval.

The application layer also owns the tested timezone catalog, sound vocabulary, and frame-metrics aggregation. `pixoo_app/src/timezone_catalog.inc` is the canonical X-macro source for all 44 timezone entries and the default. Both the C++ catalog and Python code generation consume it. Code generation strictly validates the source and uses `parse_posix_tz` to emit a flash-resident const `ParsedTimezone` array. The timezone adapter applies an entry with `set_global_tz`; catalog order is persisted as select indexes, and the default is New York.

### 3.3 `pixoo_content`

This layer contains models that can be compiled and tested without ESPHome:

- weather data, WMO mapping, astronomy, refresh policy, condition transitions, and weather animation mechanics;
- now-playing playback sessions and snapshots, metadata publication policy, presentation transitions, playback progress, media/artwork identities, text timing, and deterministic fallback artwork;
- microphone spectrum analysis and equalizer level processing;
- split-flap, analog, binary, digital, and shadow clock animation state; and
- DDP packet validation and frame assembly.

These models do not draw through ESPHome. The concrete dashboard classes under `esphome/components/pixoo64_content/` combine them with fonts, display drawing, clock sources, and configured adapters.

### 3.4 ESPHome integration

`esphome/pixoo64.yaml` selects the ESP32 target, framework, board profile, fonts, services, entities, adapters, and dashboard catalog. The custom component schemas validate references and values before C++ generation.

`FirmwareAppComponent` adapts ESPHome lifecycle and commands. `Pixoo64Panel` implements the panel boundary. `ContentController` is the rendering boundary and owns the configured dashboards. The remaining classes adapt Open-Meteo, Home Assistant weather, media metadata and artwork, RTTTL, I2S microphone capture, and timezone selection.

## 4. Lifecycle and scheduling

`FirmwareApp::Phase` has five states:

| Phase | Meaning |
|---|---|
| `kOff` | Logical display power is off; regular rendering and microphone capture are stopped. |
| `kWaitingInit` | The panel rail is on and the application is waiting for the configured settle deadline before initialization. |
| `kBootAnimation` | The first successful initialization is showing the timed boot presentation. |
| `kRunning` | The selected dashboard and any queued overlay are scheduled normally. |
| `kPanelFault` | A latched panel fault disables the display until reboot. Dashboard visibility services, rendering, microphone capture, overlays, timing, and presentation sounds stop. |

When startup restores the light as on, the initial transition uses the configured cold initialization delay. If startup restores it as off, the first later off→on transition uses the shorter repower delay, as do subsequent repowers. The panel adapter reports time spent in its synchronous power ramp so the application can account for that before the remaining settle wait. A failed initialization without a latched fault remains in `kWaitingInit` and retries at the service interval. A latched fault, including one found during transport servicing, instead transitions to `kPanelFault`; queued commands cannot wake or render the panel. The worker publishes this state to the main task, which reports a persistent component error and logs that a reboot is required, without changing saved light intent.

The worker's 5 ms service interval is only a service opportunity. Actual rendering follows separate deadlines:

- each dashboard supplies a validated positive frame interval through `DashboardSelection`;
- boot frames use `boot_frame_interval_ms`;
- visible timer and stopwatch views, notifications, and reactions use `overlay_frame_interval_ms`; and
- production values for boot and overlays are 33 ms.

Deadlines use wrap-safe unsigned time arithmetic. A delayed poll renders at the current tick and advances the deadline; it does not render a burst of missed frames when worker execution is delayed.

Before OTA flash writes begin, the main task waits for the worker to acknowledge its pause or stop. A running worker suspends microphone capture and attempts a forced update frame before acknowledging; a faulted panel skips the frame. The main task rejects queued capture-enable requests during OTA and services ESPHome's microphone loop until it releases the capture task and driver, then drives the microphone enable line low. After the worker is quiet and capture has stopped, the main task drains pending outputs before stopping RTTTL playback. It services any deferred LEDC update and verifies zero active duty before returning to the blocking uploader. Both microphone and buzzer must be quiet even if the worker is absent or stopped. If the barrier has not completed at the 3-second deadline, the device restarts before writing flash. An OTA error resumes a paused worker and restores capture only if it is still eligible, without clearing a panel fault. The worker latches reboot and factory reset ahead of ordinary outputs, with factory reset taking precedence over a pending reboot. An out-of-band reboot request lets a worker blocked on the ordinary output FIFO abandon the blocked publication and reach the restart latch. OTA alone does not discard ordinary outputs. The main task stops sound before either restart, and shutdown waits for the worker to drain owned panel transfers, release its resources, and stop.

`FirmwareApp` owns Solar Brightness policy; the adapter supplies elevation once per minute, retrying unavailable data each second. Automatic brightness changes neither panel power nor an off-panel overlay's full-brightness wake. Power-only commands from the light entity and the power button preserve both solar mode and the configured manual brightness. A manual brightness adjustment takes over from solar mode, and explicitly switching solar mode off makes the current effective level the new manual level.

A dashboard selection resolves through `RenderPort`'s trusted catalog. The result contains its canonical ID, frame interval, and microphone requirement. The application enables capture only when base content is visible, the requested dashboard requires capture, timing is not full-screen, and no OTA update is active. Retaining an outgoing equalizer during preparation does not keep its microphone enabled.

## 5. Rendering and presentation

### 5.1 Dashboard catalog

Each configured dashboard has a stable ID and implements the shared `Dashboard` interface. ESPHome's typed schema admits the closed dashboard families `ddp`, `now_playing`, `weather`, `equalizer`, and `clock`. Final validation checks that the dashboard-select options match the renderer catalog and that its initial option matches the renderer default. The separate `legacy_options` list maps historical saved indices to stable IDs; IDs absent from the current catalog resolve to the default.

`ContentController` stores non-owning pointers to generated dashboard objects. It resolves IDs, manages dashboard preparation and visibility, advances animation from the application tick, and renders into reusable storage. A pending dashboard replaces the outgoing dashboard on the first base frame for which it is ready. If preparation requests immediate loading, reports a known blocker, or remains unready at the first base frame at or after 3 seconds from the start of preparation, the controller exits the outgoing presentation and disables its visibility-only services. Whenever a dashboard is still preparing and no outgoing presentation remains, the controller draws a shared loading frame with a drifting edge and the dashboard's display label. This also applies to the first dashboard preparation after the boot animation. Preparation continues on the source's existing retry policy until ready or canceled. A source without a distinct blocker signal uses the deadline; lack of a weather snapshot alone does not distinguish an outage from an in-flight fetch. [Now Playing](#54-external-data-and-microphone-work) requests the shared loading frame immediately when it cannot stage the incoming presentation.

Selection changes, hidden base content, and full-screen timing cancel pending preparation and reset the grace period. Full-screen timing disables visibility-only services without exiting the retained presentation. On uncover, the current selection can prepare or replace that presentation; services resume for the dashboard that renders. A minimized timing banner does not change eligibility. A reaction's retained background is not changed by handoff; overlay-only reaction frames defer presentation transitions until the base renders again.

A dashboard that needs wall-clock time receives an ESPHome real-time clock. Its animation still advances from the `now_ms` tick supplied by `FirmwareApp`; this keeps animation deterministic and separates elapsed time from civil time.

Clock, equalizer, and weather dashboards split common policy from presentation:

- `ClockDashboard` delegates animation and drawing to a `WatchFace`.
- `EqualizerDashboard` owns smoothing and peak behavior and delegates to an `EqualizerFace`.
- `WeatherDashboard` builds one view per base frame from a coherent source snapshot and the captured clock. Handoff stages the first view; the `WeatherFace` uses the same view to advance animation and draw. A missing or invalidated snapshot leaves no view, so the controller resumes preparation rather than drawing default weather.

Faces are selected through ordinary dashboard IDs at composition time. There is no second runtime face selector.

### 5.2 Drawing storage

`ContentController` owns the active framebuffer and temporary notification and reaction backgrounds. Shared `BlendCanvas` and `aa_draw` utilities provide coverage-based shapes, gradients, glows, and alpha composition.

Rendering returns a borrowed `FrameView`. The panel adapter consumes it before `Present` returns. Queued SPI transfers use adapter-owned storage, so the renderer may reuse its framebuffer.

### 5.3 Notifications and reactions

One base dashboard is active at a time. Notifications and reactions are transient overlays managed by a bounded FIFO in `FirmwareApp`.

- A notification keeps the base dashboard live beneath a translucent dark backdrop with a soft lower fade and a severity-colored top accent. An empty title produces a one-line message banner; a title produces title and message lines. Its minimum visible time may increase to accommodate the longer text-scroll pass.
- A reaction freezes one clean base frame, derives a blurred and darkened background once, and restores that background before each animated reaction frame.
- The first queued overlay snapshots light state and may wake an off display. When the last overlay expires or the queue is cleared, the application restores the prior state.
- Queue timing, wake/restore behavior, and notification sound coordination belong to `FirmwareApp`; pixel composition belongs to `ContentController`.

The native API can request status for `notify`, `reaction`, and `timer_start`. A bounded main-task table shared by these actions reserves one result slot per ESPHome call ID before submitting to the worker. Calls without a response route do not reserve slots or wait. The worker publishes the result of applying the command or discarding it on shutdown. For overlays, success is the queue admission reported by `FirmwareApp`, not command submission, rendering, or panel presentation. Each automation waits on its own call ID and releases the slot after responding; a pending slot cannot be reused. A client timeout or disconnect does not cancel admission.

### 5.4 External data and microphone work

`WeatherRouter` forwards preparation and visibility demand and snapshot reads to one `WeatherProvider`. Code generation registers providers in the validated order of the persisted select. The main task deactivates the previous provider and invalidates its cache and in-flight work before publishing the next provider pointer to the renderer. A weather snapshot can present data or a setup or missing-data notice. Neither presentation requires a valid clock or forecast coverage. Both weather dashboards draw notices without advancing the weather face.

`OpenMeteoSource` starts its HTTP worker on first demand. Open-Meteo supplies current, hourly, and daily timestamps as Unix seconds. The weather model selects the hourly row whose one-hour interval contains the panel clock's epoch; the observation takes precedence in its own row. The next three elapsed hours bound the forecast columns. The captured panel timezone determines the displayed labels and local calendar month, not forecast selection. A daylight-saving transition can skip or repeat a displayed hour without changing row order. Daily extrema use the API's location-based, fixed-offset 24-hour intervals. Without current coverage the faces label the retained observation and omit hourly columns and daily extrema; see the [manual](manual.md#controls-and-features) for the display states.

`HomeAssistantWeatherSource` publishes a setup notice without requesting data when the entity ID is empty or invalid. For a configured entity, it reads the condition and attributes through native-API one-shot requests at the configured refresh interval. If a state request times out without a usable condition and there is no cached observation, it publishes a missing-data notice and continues retrying on demand. It normalizes temperatures to Celsius and publishes current conditions independently of forecasts. The observation window runs from receipt through the refresh interval plus the three-second state timeout. Outside that window a covering hourly row can supply current conditions. Supported hourly and daily `weather.get_forecasts` actions have separate call IDs. Response templates limit the series to 12 hours and two Home Assistant local calendar days, with explicit daily end times across daylight-saving transitions. A disconnect cancels pending actions and retains the time-bounded snapshot; a provider, entity or location change clears it.

`HomeAssistantMediaSource` owns native-API client selection and subscriptions, clock reads, configuration persistence, artwork URL resolution, and asynchronous artwork work. `PlaybackSession` processes the delivered fields, tracks the initial sweep and reconnects, and owns position parsing, metadata publication, and missing-field requests. It publishes metadata and settled status together through the source's synchronized snapshot buffer.

Artwork fetching is eligible during preparation and visibility. The source checks eligibility and generation under its publication lock before accepting an artwork result. One attempt owns the fetch/decode handoff until the main task consumes its completion, so retry admission follows the applied result. The source publishes decoded images through fixed slots. When an encoded body is cached, exact body comparison reuses an image when only its URL changed. The PSRAM cache retains only the received bytes; if shrinking an oversized transfer allocation fails, the decoded image still publishes without an encoded cache.

On a live track change, the session requests `entity_picture` once if the metadata update omitted it. No reply leaves the new track's artwork unknown; confirmation of the same reference reuses its artwork revision and any decoded image. The presentation model retains the displayed track while its replacement's artwork is unknown, pending, or cannot yet be copied from the published slot. During a live track replacement, an explicit absence defers fallback until two seconds after the presentation first observes the replacement. Position updates do not extend the interval. Ready images and definitive download or decode failures bypass the delay. If the source goes stale with artwork pending, it preserves the stale timestamp and pending-at-disconnect state across artwork completions. The presentation restores the retained front before advancing transitions, marks it stale, and freezes its estimated progress at that timestamp. If a ready snapshot arrives with artwork still pending, the model reanchors the retained progress at that render tick without adding time spent disconnected.

For configured sources, entry requires completion of the initial Home Assistant attribute sweep and no staged metadata publication. Neither the end of the attribute sweep nor a quiet period establishes that an omitted cover is absent. Artwork remains unknown until the picture attribute supplies a value. At handoff the renderer uses one settled, ready snapshot to stage the initial metadata and cover in its existing front buffer. When artwork is ready, the copy checks both identity and revision and pins the source slot only for the copy. A slot mismatch keeps the incoming dashboard on the shared loading screen until a coherent copy succeeds or the source resolves otherwise. The first visible frame uses the staged presentation without reading the source again. Resolved artwork absence, unsupported images, and decode failures use deterministic fallback artwork, including during entry.

The main task generates fallback artwork in two-row slices during input capture. An atomic flag transfers exclusive ownership of one PSRAM job between the main task and the renderer. The renderer copies only complete pixels for the requested visual key into a transition buffer. Until then it retains the outgoing presentation or shows the entry loader. If job allocation fails, metadata appears over a solid background.

`artwork_decoder.cpp` retains JPEGDEC 1.8.4 for baseline JPEG and uses libjpeg-turbo 3.2.0 for progressive JPEG. Both paths feed the centered area resampler for the final 64×64 image. `progressive_jpeg.c` consumes every scan, then performs one final scaled output pass; it does not publish partial-scan previews. Its C boundary contains libjpeg's `setjmp`/`longjmp` error handling without crossing C++ object lifetimes. JPEG support is restricted to 8-bit Huffman-coded grayscale, RGB, and YCbCr, with one or three components and ordinary sampling; arithmetic coding, lossless JPEG, and 12-bit precision are unsupported. PNG restrictions and operator-facing format limits are owned by the [manual](manual.md#wi-fi-home-assistant-and-api-credentials).

Progressive decoding retains full-resolution source coefficient arrays even when the output transform is scaled. On ESP32, the project-owned allocator uses PSRAM only, with no internal-RAM fallback or backing store. The hard per-decode budget is 3.25 MiB, including the resampling accumulator, allocation headers, decoder state, row storage, and library allocations. The encoded body has a separate 512 KiB cap. The shared source-dimension ceiling is 4096 pixels per axis, not a guarantee that progressive images fit: coefficient storage can exhaust the budget well below that ceiling. Work is limited to 64 scans and a 10-second decode deadline checked cooperatively alongside cancellation and yielding; checkpoints are not a preemptive latency bound.

The target pins the managed `espressif/libjpeg-turbo` component to `==3.2.0~1`. The project's complete memory backend replaces `jmemnobs`; the package's PSRAM-allocation wrappers are disabled. Host builds use the same upstream version through the [contributor build setup](../CONTRIBUTING.md#setup). Attribution and retained upstream notices are in [THIRD_PARTY_LICENSES.md](../THIRD_PARTY_LICENSES.md#libjpeg-turbo-320).

Open-Meteo and artwork share bounded HTTP retrieval: it rejects oversized advertised bodies, reads capped chunks to transfer completion, and ends the response before JSON parsing or image validation/decoding. A shared `HttpRequestGate` serializes ESPHome's HTTP client only from `get()` through `container->end()`; it does not cover parsing or decoding. Final validation requires a 5-second transport timeout and disables redirects; certificate verification is configurable. Production HTTPS verifies the hostname and certificate chain using ESPHome's common public CA bundle. The bundle resides in flash, but TLS handshakes and record buffers use runtime memory. The production ESP-IDF configuration does not check certificate validity dates.

`DdpDashboard` services a non-blocking IPv4 UDP socket on port 4048 from its ESPHome component loop on core 0, independently of rendering ticks. At most one DDP dashboard may be configured. `SetVisibleServices()` requests reception changes; the main loop opens or closes the socket and resets the receiver. Suspension discards unread frames but retains the last rendered image. `OnHide()` clears that image on presentation exit. Each service pass permits at most 32 read attempts and checks a 1,000 µs budget before each read. Exhausting either limit requests another main-loop pass; an empty queue does not. The budget is cooperative, not preemptive. Socket failures retry after one second while reception is enabled. The ESP32 UDP receive mailbox holds 32 datagrams; a full mailbox drops input.

The receiver accepts DDP v1 ordinary writes to destination 1, RGB24 type `0x0B` or legacy type `0x01`, with at most 1,440 payload bytes. Timecodes, queries, replies, storage commands, and other types or destinations are rejected. Valid byte-offset writes update an assembly buffer; PUSH publishes it, including a zero-length PUSH. Partial writes retain other pixels. Sequence numbers do not group images; there is no completeness check, retransmission, or image queue.

The standalone model owns two 12,288-byte receiver buffers. Three additional slots pass published images to the render worker, which reads one immutable slot while the main task copies into a free slot. All five buffers are retained in PSRAM after first entry, with no internal-RAM fallback. Allocation failure leaves black content, a warning, and no listener. Operator behavior and network exposure are documented in the [manual](manual.md#controls-and-features).

The microphone callback fills four retained sample-window slots in PSRAM, one slot at a time. The main loop analyzes up to three completed windows per poll and returns their slots only after analysis. If no slot is free when starting a window, the callback drops the rest of that input batch without waiting or overwriting queued samples. The equalizer processor averages the selected spectra and returns normalized levels for the adapter to publish. Rendering never waits for a new audio window.

## 6. Panel boundary

`Pixoo64Panel` implements the hardware-facing `PanelPort`. Physical interfaces, wire framing, pins, rates, and electrical constraints belong to [hardware.md](hardware.md). At the software boundary the adapter:

- translates power, initialization, brightness, and presentation requests into the panel operations;
- consumes each borrowed `FrameView` before returning and queues ordinary frames for SPI DMA;
- rejects a non-forced presentation while a previous transfer remains outstanding without latching a fault; the application can present again at the next deadline;
- waits for completion on forced presentation and before power-off or teardown;
- retains transfer and previous-frame storage instead of allocating during presentation;
- exposes synchronous power-on time to the application lifecycle;
- owns hardware-resource setup and idempotent teardown state;
- cuts LED power and latches a fault on power or transport driver failures, including failed SPI submission, control transfer, or chip-select operation; and
- rejects further requests to power or drive the panel after a latched fault or once shutdown begins.

The final DMA completion callback releases chip select. `FirmwareApp` owns when power and initialization occur. `FrameOutput` owns brightness scaling and unchanged-frame comparison; `Pixoo64Panel` supplies the production maximum resend interval.

`Pixoo64Panel` exclusively owns the active-high LED rail gate. Component setup drives GPIO22 low before the worker starts. The worker configures ESP-IDF LEDC with zero duty on classic ESP32 channel 8 (low-speed channel 0, timer 0), at 1 kHz. The worker raises duty in nominal 1 ms steps over the board profile's 120 ms soft-start, then latches a steady high level and reports actual elapsed time to `FirmwareApp`. Cold-start and repower settle delays remain application policy. Power-off drains queued SPI transfers before latching the gate low. On a runtime fault the adapter forces the gate back to plain GPIO low; teardown leaves it low and releases the timer. If the driver cannot establish ownership of a DMA descriptor, the adapter attempts to cut LED power and immediately restarts rather than risk reusing or freeing memory still owned by the driver. Failure to force the gate low also triggers an immediate restart.

The GPIO is not an ESPHome output. Configured ESPHome LEDC outputs must specify a channel and cannot use channel 8 or channel 9, which share the panel's timer. The RTTTL buzzer remains an ESPHome output on the separate high-speed channel 0.

## 7. Configuration ownership

| Kind | Examples | Owner | Rebuild required? |
|---|---|---|---|
| Hardware profile | GPIOs, polarity, transport and audio rates, power ramp | `esphome/hardware/pixoo64_rev1.yaml` and component schema | Yes |
| Build composition | Board/framework, fonts, adapters, dashboard catalog, frame intervals | `esphome/pixoo64.yaml` | Yes |
| Deployment secrets | Native API/OTA encryption key, fallback-AP password | local `esphome/secrets.yaml` | Yes |
| Provisioned state | Wi-Fi credentials | ESPHome/NVS | No |
| Runtime settings | Light state, solar enable and levels, dashboard, timezone, weather provider, entity, location and refresh interval, now-playing entity and Home Assistant base URL, sound enable | persisted entities and adapter preferences | No |
| Product policy | Lifecycle delays, brightness and solar scheduling, button behavior, overlay queue and restore rules | `pixoo_app` | Yes |
| Runtime state | Current phase, deadlines, framebuffers, weather cache, DSP windows | application and adapter memory | No |

The board profile is the production source of pins, button polarity, transport rates, microphone stream values, and panel-ramp values. Python schemas validate those values and enforce cross-component invariants before injecting them into C++. Adapters repeat checks where a framework mismatch could otherwise drive an unsupported hardware configuration.

Now Playing configuration actions call `HomeAssistantMediaSource` directly. OTA callbacks use `RenderWorker`’s pause/resume mechanism rather than its application command queue. Deployment and operation are documented in the [manual](manual.md); development-time configuration is documented in [CONTRIBUTING.md](../CONTRIBUTING.md).

## 8. Extension rules

- Keep cross-feature policy in `FirmwareApp`; do not coordinate sibling adapters directly.
- Add a port only for a real external boundary or useful host-test substitute.
- Keep board pins and rates in the validated hardware profile.
- Add a dashboard through the typed schema and stable renderer catalog. Update the dashboard-select catalog in the same composition change.
- Express dashboard capabilities, such as microphone use, as metadata rather than string checks.
- Advance animation from the supplied tick time. Use a wall clock only for civil time data.
- Keep backend-specific names behind closed value types; public callers do not pass arbitrary RTTTL or provider-specific strings.
- Reuse retained frame and working storage in render and presentation paths.
- Keep framework-independent policy and models covered by native tests; use host rendering only for integration behavior that depends on fonts and drawing.

External raw-frame input is confined to the DDP dashboard and follows the normal renderer and panel-output path. Network arrival does not trigger presentation or bypass application policy. There is no Home Assistant raw-frame streaming API.

Contributor-facing rules for YAML logic, required checks, generators, and visual snapshot updates are in [CONTRIBUTING.md](../CONTRIBUTING.md).

## 9. Test boundaries

The architecture keeps most behavior below framework boundaries so each layer can be tested at its natural level:

| Boundary | Verification |
|---|---|
| `pixoo_protocol` | Native tests for frame encoding, framebuffer geometry, and UART parsing. |
| `pixoo_app` | Native tests for lifecycle and product policy using fake ports. |
| `pixoo_content` | Native tests for weather, now-playing, DSP, clock, and DDP models; Home Assistant callback replay through `PlaybackSession` and the shared native-API selection and subscription mapping. |
| ESPHome composition | Configuration tests for schemas, references, and expected invalid wiring. |
| Host integration | Deterministic render snapshots; weather provider routing, normalization and coverage; now-playing first-frame handoff, configuration, artwork-policy, and bounded JPEG/PNG decoder fixtures; light intent and flash rejection through real ESPHome light callbacks; power toggles, persistence, and rejection reconciliation with simulated publications and preferences. |
| Hardware adapters | ESP32 target compilation plus behavior on the documented board. |

The commands and snapshot-update procedure are owned by [CONTRIBUTING.md](../CONTRIBUTING.md#required-checks).

## 10. Runtime metrics

Performance metrics share a 30-second window starting with the first regular frame.

| Metric | Meaning |
|---|---|
| Frame preparation average/max | Rendering through nonblocking submission; forced transfer waits are excluded. |
| Rendered FPS | Successfully built complete images, including unchanged and busy-rejected images. |
| Sent FPS | Full-frame transfers collected as completed, not confirmed panel refreshes. |
| Late frames | Skipped scheduled slots and failed or late timed frames, using the active cadence. |
| Busy drops | Presentations rejected while the previous transfer remains outstanding; unchanged-frame suppression is not counted. |

Operator-facing logs, privacy behavior, and current limitations are documented in the [manual](manual.md).
