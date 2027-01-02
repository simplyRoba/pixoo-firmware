# Changelog

## [4.2.0](https://github.com/simplyRoba/pixoo-firmware/compare/v4.1.0...v4.2.0) (2027-01-02)


### Features

* add Home Assistant as a selectable weather provider ([7a03b1f](https://github.com/simplyRoba/pixoo-firmware/commit/7a03b1f3c2038c4148430192605ade3da867fc56))


### Bug Fixes

* adapt Home Assistant weather to ESPHome 2026.12 ([1d52829](https://github.com/simplyRoba/pixoo-firmware/commit/1d528291fa945237bcb226fcf68989dd188ee003))
* avoid Now Playing frame stalls during artwork changes ([c512583](https://github.com/simplyRoba/pixoo-firmware/commit/c512583414fe9c1dfe607db80db928d39c147674))
* generate private ESPHome credentials instead of shipping shared defaults ([954d722](https://github.com/simplyRoba/pixoo-firmware/commit/954d722125017a98fbd07254bf0fcbf00be24c6e))
* keep Open-Meteo refreshes off the render core ([e9050bd](https://github.com/simplyRoba/pixoo-firmware/commit/e9050bda8d86f6cd46ca4883b9e2928295e4b50b))


### Documentation

* add a pull request template for changes and testing ([d42447c](https://github.com/simplyRoba/pixoo-firmware/commit/d42447ce2255a9eaac7d2f05f119223e83372788))
* add security policy and private reporting instructions ([fb699b9](https://github.com/simplyRoba/pixoo-firmware/commit/fb699b96bbe54f27928744d66a19668b36fdbb99))


### Dependencies

* bump esphome from 2026.11.2 to 2026.12.3 ([e0b2586](https://github.com/simplyRoba/pixoo-firmware/commit/e0b2586b498eb50d1a15b259c7fcded938273d20))

## [4.1.0](https://github.com/simplyRoba/pixoo-firmware/compare/v4.0.0...v4.1.0) (2026-12-18)


### Features

* add a December Christmas tree and rebalance the weather landscape ([1e6aaf7](https://github.com/simplyRoba/pixoo-firmware/commit/1e6aaf7305bb8b95da62086108cd3377c305cd5a))

## [4.0.0](https://github.com/simplyRoba/pixoo-firmware/compare/v3.0.1...v4.0.0) (2026-12-08)


### ⚠ BREAKING CHANGES

* remove Text and Game of Life dashboards ([#29](https://github.com/simplyRoba/pixoo-firmware/issues/29))

### Features

* remove Text and Game of Life dashboards ([#29](https://github.com/simplyRoba/pixoo-firmware/issues/29)) ([c613138](https://github.com/simplyRoba/pixoo-firmware/commit/c613138dca3eafdf6dd0a6217668ab6e36b2578d))
* report notification and reaction queue admission ([ef6e9d5](https://github.com/simplyRoba/pixoo-firmware/commit/ef6e9d5ec9d16a191613fb31f685088c99d15408))
* show dashboard names in an animated edge-glow loader ([a605e6a](https://github.com/simplyRoba/pixoo-firmware/commit/a605e6a9ed2b9bd5c862794a0fed6b9e7c569b8a))


### Bug Fixes

* bound dashboard handoff while sources are unavailable ([1d6b5b1](https://github.com/simplyRoba/pixoo-firmware/commit/1d6b5b185f77013f40c201cb17b8f46ea6b85acc))
* catch up playback progress after Home Assistant reconnects ([9a71704](https://github.com/simplyRoba/pixoo-firmware/commit/9a71704afe7f67e616d9cace3fca4cd3f60c1eab))
* commit the first now-playing title and cover together ([2fe56bb](https://github.com/simplyRoba/pixoo-firmware/commit/2fe56bbb872b41d1505f49b992807b7b49f19e3f))
* confirm shared artwork on track changes ([1058a4e](https://github.com/simplyRoba/pixoo-firmware/commit/1058a4ea6bc260c765453c178ef079536e4d4352))
* detect Home Assistant disconnects in Now Playing ([ecff3db](https://github.com/simplyRoba/pixoo-firmware/commit/ecff3dbd3857ddee2f992f199dce3d8376350704))
* freeze retained now-playing progress on disconnect ([3cb9d6b](https://github.com/simplyRoba/pixoo-firmware/commit/3cb9d6b05b99e2baefd343c3c5278ec6505a06e0))
* give the panel worker exclusive power-channel ownership ([15f28e7](https://github.com/simplyRoba/pixoo-firmware/commit/15f28e7100be37cd1d41eac427d0eab453dd0342))
* keep the dashboard loader while cover art is unresolved ([716f618](https://github.com/simplyRoba/pixoo-firmware/commit/716f618a394abc0180de2dcbeb22055f983c2d66))
* make restart independent of worker output capacity ([d2662b2](https://github.com/simplyRoba/pixoo-firmware/commit/d2662b2c52260b0e8cf2c1e5b95f04e73bca9fca))
* match weather forecasts by absolute timestamp ([f690c18](https://github.com/simplyRoba/pixoo-firmware/commit/f690c18d5a1b0a239965ce77081111c81cbe228c))
* preserve light command order across the render worker ([8b8e4cd](https://github.com/simplyRoba/pixoo-firmware/commit/8b8e4cd7f6641ff2c638f88a765375a875ade5d8))
* preserve manual brightness on solar power changes ([e79e36d](https://github.com/simplyRoba/pixoo-firmware/commit/e79e36dbccddcafba3569569f1b6c2da476a043f))
* preserve user solar brightness command order ([47d22b5](https://github.com/simplyRoba/pixoo-firmware/commit/47d22b56d22c04f463b5c54bcfe736093e01594b))
* prevent HTTP artwork downloads in HTTPS setups ([9efae6f](https://github.com/simplyRoba/pixoo-firmware/commit/9efae6f39121ecf72b5e733fd97fdf1ee93febc6))
* prevent playback position from carrying into the next track ([2697f35](https://github.com/simplyRoba/pixoo-firmware/commit/2697f35473d305e5b68081fee97866ac630c2837))
* reconcile rejected light commands with worker state ([a5fc999](https://github.com/simplyRoba/pixoo-firmware/commit/a5fc9999e24dfdf7f04471792cdbbfde7d1f651f))
* refresh missing playback progress on track changes ([22e9c48](https://github.com/simplyRoba/pixoo-firmware/commit/22e9c4822f735c415167cf874250c7b04c564a94))
* report the actual timer start result ([ef746fc](https://github.com/simplyRoba/pixoo-firmware/commit/ef746fcfa779750c91cb130c3d39193aed500496))
* require encrypted native firmware updates ([37a6319](https://github.com/simplyRoba/pixoo-firmware/commit/37a6319d3e110ca6638a89cc8e187d4175a3f36c))
* reserve microphone samples until analysis finishes ([302f5de](https://github.com/simplyRoba/pixoo-firmware/commit/302f5def3387473541009d6343e096e6577f0707))
* right-size retained artwork bodies ([0bc5254](https://github.com/simplyRoba/pixoo-firmware/commit/0bc5254b6189ccd8f56e0ed1f8bfdb01c48b3869))
* serialize now-playing artwork attempts through completion ([96ad13a](https://github.com/simplyRoba/pixoo-firmware/commit/96ad13ac3954575896194a83d91dc28d1a99bc6f))
* share host composition with weather GIF renderer ([cfb6a2b](https://github.com/simplyRoba/pixoo-firmware/commit/cfb6a2b977629e110c3ac4902b08e4296d19cb05))
* share one weather view across each frame ([adb787a](https://github.com/simplyRoba/pixoo-firmware/commit/adb787aa30992b4775fde3ce0eb67a9998e60c73))
* show the named loader immediately for pending now-playing art ([74ab183](https://github.com/simplyRoba/pixoo-firmware/commit/74ab183691b57a507ea673bfd4e6118501f72548))
* silence the buzzer before OTA upload ([16a2fa3](https://github.com/simplyRoba/pixoo-firmware/commit/16a2fa38696e8f015dbe3ba77c83490863aa4ba4))
* stop dashboard work on a latched panel fault ([92eaef8](https://github.com/simplyRoba/pixoo-firmware/commit/92eaef8bef0ef241fd7ca0ee2866e7b5031923c7))
* stop microphone capture before OTA writes ([6d36d17](https://github.com/simplyRoba/pixoo-firmware/commit/6d36d1735658e478cbf095c620713c1d9f8f43f7))
* suspend covered dashboard services during full-screen timing ([fdd1f79](https://github.com/simplyRoba/pixoo-firmware/commit/fdd1f79c795d3ca910a28a4c919163bde1e3e688))
* verify HTTPS servers for weather and artwork ([a5c2282](https://github.com/simplyRoba/pixoo-firmware/commit/a5c2282020e27f40042ce2d0275c79edc9f66dd7))


### Code Refactoring

* bind panel through typed app component setter ([c6079ca](https://github.com/simplyRoba/pixoo-firmware/commit/c6079cac65deb2cbaeed1ee3cb32b4ec8fa859d1))
* share now-playing playback session with replay tests ([fbddb86](https://github.com/simplyRoba/pixoo-firmware/commit/fbddb8674be690f809e2f85f91718060c59557e5))


### Documentation

* clarify backup, controls, and dashboard behavior ([f34e84e](https://github.com/simplyRoba/pixoo-firmware/commit/f34e84e29faabe0d54a5c35050246d7e9750a790))
* correct panel protocol and firmware behavior references ([32aa25c](https://github.com/simplyRoba/pixoo-firmware/commit/32aa25ce0d49eea62b05969183a027cd825e898e))
* Improve formatting of available dashboards list ([bc7c5c8](https://github.com/simplyRoba/pixoo-firmware/commit/bc7c5c8a0f1be6c3e5b8c51b5e691471af969335))


### Dependencies

* bump esphome from 2026.11.0 to 2026.11.2 ([fd91ba0](https://github.com/simplyRoba/pixoo-firmware/commit/fd91ba0e656afa4de3dab849bf72b89600578618))

## [3.0.1](https://github.com/simplyRoba/pixoo-firmware/compare/v3.0.0...v3.0.1) (2026-11-19)


### Bug Fixes

* let the analog second hand finish its wind after the geared hands ([0a36413](https://github.com/simplyRoba/pixoo-firmware/commit/0a364133804033e62298dd9e85caf331cd16af7e))


### Performance Improvements

* build only the GigaDevice flash driver ([31a04e4](https://github.com/simplyRoba/pixoo-firmware/commit/31a04e43d09e1b96fe2accd06f73b48179a87733))
* take microphone captures without a per-chunk copy ([b79ae52](https://github.com/simplyRoba/pixoo-firmware/commit/b79ae52ad3c0680cb3583db82c25ed9750815ca8))


### Code Refactoring

* drop microphone stop workaround ([db92c4c](https://github.com/simplyRoba/pixoo-firmware/commit/db92c4c63dcffe8e9ef639f7c9ec13d0af620d49))


### Dependencies

* bump esphome to 2026.11.0 ([73f55bb](https://github.com/simplyRoba/pixoo-firmware/commit/73f55bbe301e72d322eea1103468e90cfc07e2eb))

## [3.0.0](https://github.com/simplyRoba/pixoo-firmware/compare/v2.1.0...v3.0.0) (2026-11-16)


### ⚠ BREAKING CHANGES

* Remove pixoo64_content.render_metrics and replace the legacy drawing and end-to-end sensor set with frame preparation, rendered and sent FPS, late-frame, and busy-drop metrics. Update monitoring configuration and Home Assistant entity references accordingly.
* per-kind pause, resume, stop, minimize, and show actions and buttons are replaced by timing_pause, timing_resume, timing_stop, timing_minimize, and timing_show. The timing configuration requires the shared controls and a visible binary sensor.

### Features

* consolidate timing controls and publish visibility ([ceaec4a](https://github.com/simplyRoba/pixoo-firmware/commit/ceaec4ad5b339cf19ccecbc179589e97f2cde9e2))
* replace legacy monitoring with async frame metrics ([0dd072d](https://github.com/simplyRoba/pixoo-firmware/commit/0dd072d68b6e2b84175c5ece99461acc8169040b))
* run rendering and queued panel DMA on a dedicated core ([e23e970](https://github.com/simplyRoba/pixoo-firmware/commit/e23e9700cb5680edb9a649d9da59f009d65eb296))
* show timer and stopwatch banners by default ([6da5e1e](https://github.com/simplyRoba/pixoo-firmware/commit/6da5e1e58093daf13ee65c76e9fed4bff330f2c8))


### Bug Fixes

* build host JPEG decoder with the Ninja toolchain ([3e54a07](https://github.com/simplyRoba/pixoo-firmware/commit/3e54a070db9bd37e3a5a1d87d4aeafa32f6bdcf1))
* recover now-playing readiness after Home Assistant startup ([a9857e2](https://github.com/simplyRoba/pixoo-firmware/commit/a9857e2cef6801e4d2a13dead40de5cc2c4f0f9b))


### Performance Improvements

* avoid copying DDP frames on the render task ([fdb6020](https://github.com/simplyRoba/pixoo-firmware/commit/fdb60202e98e8f7e2daaf84c94f2b3e856ecf069))
* limit shadow clock rendering to 25 fps ([9d4aef9](https://github.com/simplyRoba/pixoo-firmware/commit/9d4aef9524cd288aef102c6e3881316107b0f6b2))


### Code Refactoring

* isolate rendering state and snapshot external inputs ([8566833](https://github.com/simplyRoba/pixoo-firmware/commit/85668331ac3e5bb0a528d30d29a0c0094d6e0cb0))
* prepare application ports for queued rendering ([f2fa96f](https://github.com/simplyRoba/pixoo-firmware/commit/f2fa96f06b754a49a3dcebdfc38308fd994b85ba))


### Documentation

* align architecture with asynchronous rendering ([5125741](https://github.com/simplyRoba/pixoo-firmware/commit/51257415e900db162668ae3a685cdd3cec05c36c))


### Dependencies

* bump esphome from 2026.9.1 to 2026.10.2 ([7f3f9a0](https://github.com/simplyRoba/pixoo-firmware/commit/7f3f9a0a71050db6abfeebf89c4fa0a16101cb70))

## [2.1.0](https://github.com/simplyRoba/pixoo-firmware/compare/v2.0.0...v2.1.0) (2026-10-23)


### Features

* add flickering shadow clock ignition ([9aa117f](https://github.com/simplyRoba/pixoo-firmware/commit/9aa117feb0881b4e20466b246a16415e3c621d6c))
* add timer and stopwatch minimize and show actions ([37ad50e](https://github.com/simplyRoba/pixoo-firmware/commit/37ad50e32197bb7324f1027790d7f8edfbc05e7a))
* add translucent notification backdrops ([c8a7b02](https://github.com/simplyRoba/pixoo-firmware/commit/c8a7b02e7db748230afe899805d39bee98890762))


### Bug Fixes

* smooth now-playing text background ([7c285ad](https://github.com/simplyRoba/pixoo-firmware/commit/7c285adef042812aa888799fceedc6f8b2a22880))


### Performance Improvements

* reduce shadow clock shading and transfer overhead ([d6c5fa2](https://github.com/simplyRoba/pixoo-firmware/commit/d6c5fa279a66c610cf50072bca147333835fc155))
* reduce translucent notification compositing work ([47327bd](https://github.com/simplyRoba/pixoo-firmware/commit/47327bdd76f9d53ea0f72a4fb37c33680ca1f965))
* skip redundant shadow clock blocker calculations ([9dcfce0](https://github.com/simplyRoba/pixoo-firmware/commit/9dcfce05a72fa204c47ea788cff6f9782949b195))


### Code Refactoring

* test now-playing presentation without rendering ([d3a874a](https://github.com/simplyRoba/pixoo-firmware/commit/d3a874a66f96e5e527aa1d072284d8b947e52aab))

## [2.0.0](https://github.com/simplyRoba/pixoo-firmware/compare/v1.2.0...v2.0.0) (2026-10-20)


### ⚠ BREAKING CHANGES

* Stopwatch and timer are no longer dashboard selections. timer_start requires duration_seconds; stop closes the timing view instead of pausing. timer_set, timer_reset, and stopwatch_reset are removed.

### Features

* add light-blocking shadow clock markers ([3d4a072](https://github.com/simplyRoba/pixoo-firmware/commit/3d4a0722ba268e52be6a5f3276aaca43c10d0c5d))
* add shadow clock dashboard ([ff044ee](https://github.com/simplyRoba/pixoo-firmware/commit/ff044ee977e8b53f73beeb0e20fac3ec5019281f))
* replace timing dashboards with transient sessions ([c91160b](https://github.com/simplyRoba/pixoo-firmware/commit/c91160bc92d9a6eecdb2d1bf01d0a00340579642))


### Bug Fixes

* align shadow clock hands at a shared centre ([47d6c0a](https://github.com/simplyRoba/pixoo-firmware/commit/47d6c0a0ec7e9b0af61e83d4df5b82e8ecd31d4a))
* extend digital clock fade around the full perimeter ([07a85d7](https://github.com/simplyRoba/pixoo-firmware/commit/07a85d765db95c2be2c0849a25d8f48f8b595190))
* group dashboard dropdown options ([1046701](https://github.com/simplyRoba/pixoo-firmware/commit/10467015fb37f46ddcb5cc1b96cd7bf2ba34f4d9))
* release shadow renderer resources while inactive ([c81ba7a](https://github.com/simplyRoba/pixoo-firmware/commit/c81ba7a2da10409646cd3d0eee05d6edf267423b))
* soften shadow clock seconds occlusion ([9b0b7d7](https://github.com/simplyRoba/pixoo-firmware/commit/9b0b7d723eabeb2eadcc46247a0f1863f2475002))


### Performance Improvements

* bound shadow renderer instruction RAM use ([a6fcf64](https://github.com/simplyRoba/pixoo-firmware/commit/a6fcf642aebffc9badca9b7b28bcc510c854655c))
* reduce shadow renderer internal RAM use ([f84abe2](https://github.com/simplyRoba/pixoo-firmware/commit/f84abe2593f5a85031e83f558ac8c2e3d8643821))


### Dependencies

* update Arduino-ESP32 to 3.3.11 ([c0a0fdf](https://github.com/simplyRoba/pixoo-firmware/commit/c0a0fdfdba99b5ce68ad3925ae402bf3332f7173))

## [1.2.0](https://github.com/simplyRoba/pixoo-firmware/compare/v1.1.0...v1.2.0) (2026-10-17)


### Features

* redesign digital clock with perimeter wake ([ea669dd](https://github.com/simplyRoba/pixoo-firmware/commit/ea669dd07cf6abee11d1326a8614339c8eee9d51))

## [1.1.0](https://github.com/simplyRoba/pixoo-firmware/compare/v1.0.0...v1.1.0) (2026-10-08)


### Features

* add experimental DDP dashboard ([4d806c9](https://github.com/simplyRoba/pixoo-firmware/commit/4d806c9070e554592264393e1d52f962fadf4d97))

## 1.0.0 (2026-10-08)


### Features

- Four clock faces: split-flap, analog, binary, and animated digital.
- Open-Meteo weather forecast and animated landscape dashboards, including day/night scenery and moon phases.
- Home Assistant now-playing dashboard with title, artist, cover artwork, playback progress, scrolling text, and animated transitions.
- Baseline/progressive JPEG and static PNG artwork, with fallback artwork when images are missing or fail.
- Text dashboard with wrapping, paging, and scrolling.
- Microphone-driven equalizer bars and waveform.
- Animated Game of Life.
- Stopwatch and countdown timer with start, stop/resume, reset, and completion alarm.
- Location-based solar brightness scheduling with configurable day/night levels.
- Queued notifications with optional titles, severity, duration, and buzzer sounds.
- Twelve animated reactions.
- Temporary panel wake for notifications and reactions, restoring the previous state afterward.
- Home Assistant controls for power, brightness, dashboard, text, timezone, weather location, refresh interval, and sounds.
- Network-synchronized time and 44 selectable timezones.
- Front-button power, brightness, solar scheduling, and preference-reset controls.
- Wi-Fi captive-portal setup, encrypted ESPHome native API, and password-protected OTA updates.
- Firmware-update display and reboot API action.
- Wi-Fi, memory, boot/reset, and rendering diagnostics.
- Firmware release-version metadata in logs and the native API.
