# Installation and operation guide

This guide covers the replacement firmware in this repository. It replaces the mainboard ESP32 firmware only; it does not reflash the panel MCU. Read the [hardware reference](hardware.md) before connecting a programmer.

> [!WARNING]
> Installing this firmware is not a beginner flashing procedure. You must be able to identify the documented board revision and test pads, distinguish 3.3 V logic from 5 V power, verify wiring before applying power, and recover an ESP32 through ROM download mode. Incorrect wiring, voltage, flash image, offset, or handling can permanently damage the mainboard or panel, or leave the device unbootable. Stop if any connection, measurement, or instruction is uncertain.

## Requirements and safety

The documented target is a Pixoo64 with the mainboard and panel revisions listed in the [README](../README.md#compatibility). Compatibility with other revisions is unknown.

You need:

- a USB-C power supply for the display;
- a 3.3 V USB-UART adapter and jumper wires for the mainboard `TX`, `RX`, `GND`, and `IO0` pads;
- a host that can run the repository's documented [production build](../CONTRIBUTING.md#production-build).

Disconnect power before attaching wires. Connect a common ground and cross the serial lines: adapter TX to board RX, adapter RX to board TX. Use **3.3 V logic**; do not connect a 5 V UART signal to the board. Power the display through USB-C only—leave the adapter power/VCC disconnected. The USB-C port is power-only, so it is not a serial connection. Avoid shorts around the test pads and do not operate the panel from an inadequate power source.

## Backup before any write

Before writing to flash, make a full backup of this display's flash memory. If you need to restore the display, use only that backup. A dump may contain plaintext credentials; keep it private and do not commit or publish it.

1. Put the ESP32 in ROM download mode: bridge `IO0` to `GND`, cold-power the display through USB-C while holding the bridge, then release it.
2. Capture the full flash and its SHA-256 checksum:

   ```bash
   ./tools/esptool-readonly.sh --port /dev/tty.usbserial-0001 --dump --dump-baud 230400
   ```

   The helper checks the security state and detected flash size before dumping. Review its output; if it cannot establish that flash encryption and Secure Boot are disabled, it refuses the dump. Those states were observed on the documented sample, not guaranteed for every unit. **Stop:** If the helper reports Secure Boot or flash encryption enabled, this build is unsupported and must not be flashed.
3. Verify the checksum file emitted beside the backup:

   ```bash
   shasum -a 256 -c /path/to/full-flash.bin.sha256
   ```

Do not flash until the command reports `OK` and the backup is stored safely.

## First flash

Create the environment and local deployment secrets using the contributor [setup procedure](../CONTRIBUTING.md#setup), then follow the [production-build procedure](../CONTRIBUTING.md#production-build).

Write the factory image reported by that build at offset `0x0` while the board is in ROM download mode:

```bash
.venv/bin/python -m esptool --port /dev/tty.usbserial-0001 --baud 230400 \
  write-flash 0x0 <factory-image-from-your-build>.bin
```

Use the factory-image path printed by your successful build. Confirm the image and port before writing. Keep USB-C power connected throughout the transfer. After a successful write, disconnect USB-C power, confirm that `IO0` is no longer connected to `GND`, then reconnect USB-C power for a normal cold boot. Judge boot success only after this power cycle. If the device still does not boot, return to ROM download mode and restore only the verified full backup created by you from that same unit.

## Wi-Fi, Home Assistant, and API credentials

After a successful first boot, the fallback access point is named `Pixoo64 Setup`. Its password is the `fallback_ap_password` that you set in `esphome/secrets.yaml`. Join it and use the captive portal to enter Wi-Fi credentials. ESPHome stores the station credentials in device preferences and can reopen the fallback portal when it cannot use the saved network.

Home Assistant, other native-API clients, and the [ESPHome updater](#ota-update) use the device's `api_encryption_key`. The updater will not send firmware without an encrypted connection authenticated with that key. Keep `esphome/secrets.yaml` private and back it up securely.

### Home Assistant controls and API actions

Use `Pixoo64 Panel` for power and brightness (native light flash requests are ignored). Home Assistant also provides `Solar Brightness`, `Day Brightness`, `Night Brightness`, dashboard and timezone selectors, location and weather-refresh settings, a sound switch, and diagnostic sensors.

- **Send a notification:** Call `notify` with `message`, `title`, `severity`, `duration` (whole seconds), and `sound`. The message and title can each be up to 256 bytes. An empty `title` gives a one-line banner; otherwise the title appears above the message. Set `severity` to `info`, `success`, `warning`, or `error`. For `sound`, pass an empty string for silence or use `chirp`, `success`, `pling1`, `pling2`, `pling3`, `pling4`, `alarm1`, `alarm2`, or `alarm3`.
- **Show a reaction:** Call `reaction` with `reaction` set to `laughing`, `love`, `crying`, `angry`, `poop`, `approve`, `disapprove`, `celebrate`, `thinking`, `surprised`, `fire`, or `eyes`. Use `clear_overlay_queue` to clear notifications and reactions.
- **Use a timer or stopwatch:** Call `timer_start` with `duration_seconds` (an integer from 1 to 5,999), or call `stopwatch_start`. Both use `timing_pause`, `timing_resume`, `timing_stop`, `timing_minimize`, and `timing_show`.
- **Choose weather data:** `Weather Provider` defaults to `Open-Meteo`, which uses `Latitude` and `Longitude`. To use Home Assistant, set `Weather Entity` to an existing entity ID such as `weather.forecast_home`, then select `Home Assistant`. Both settings persist without a reboot. The saved coordinates still control the landscape sky and Solar Brightness.
- **Enable Home Assistant forecasts:** In Home Assistant, open **Settings → Devices & services → ESPHome**, configure the display, and enable **Allow the device to perform Home Assistant actions**. This grants the device permission to call actions beyond weather. Without it, current conditions still work. Hourly columns and daily highs and lows require the entity to support the corresponding [forecast type](https://www.home-assistant.io/integrations/weather/#list-of-actions).
- **Configure Now Playing:** Call `now_playing_configure` with one `media_player.*` entity as `entity_id` and the Home Assistant base URL as `home_assistant_url`. The display uses this URL for relative artwork links; it cannot infer it from the native API connection. Supply an absolute `http://` or `https://` URL, including any reverse-proxy path prefix but no query, fragment, or embedded credentials. Use `now_playing_clear` to clear these settings. Either action reboots the display on success.
- **Restart the display:** `reboot` restarts it without clearing saved preferences.

Clients can call `notify` and `reaction` without a response or request status. Success means the display accepted the overlay into its queue, not that it has appeared on screen. If a call times out or disconnects, it may still be accepted; retrying can queue a duplicate. `tools/notify-pixoo.py` requests status, exits nonzero when admission fails or cannot be confirmed, and does not send an overlay to firmware that does not advertise status support. Its `--clear` command sends the request without waiting for confirmation.

### Now Playing artwork

When you open Now Playing for a playing track, the screen stays on `Loading` if Home Assistant hasn't sent the artwork field. If it sends an empty field, the dashboard opens with a generated 64×64 fallback cover. A failed download or unsupported image also uses a generated cover.

When a track changes, the display keeps the previous title and cover together while the new cover loads. If Home Assistant briefly clears the artwork field, the display allows up to two seconds from the track change for a cover link to arrive before preparing a fallback.

Playback metadata arrives over the encrypted native API. The display fetches pending artwork only while Now Playing is preparing to open or is on screen. With an HTTPS base URL, it shows the fallback cover for an HTTP artwork URL without making a request. An HTTP base URL permits both HTTP and HTTPS artwork.

JPEG and PNG files must be no larger than 512 KiB and no wider or taller than 4096 pixels.

- **JPEG:** Baseline and progressive JPEG support 8-bit Huffman-coded grayscale, RGB, and YCbCr images with one or three components and ordinary sampling. Arithmetic-coded, lossless, and 12-bit JPEGs are unsupported.
- **Progressive JPEG:** The decoder reads all scans before displaying the image. It accepts up to 64 scans and uses at most 3.25 MiB of decode memory. Full-resolution buffers can exceed that budget even for a small file well below the dimension limit. The decoder checks its 10-second deadline periodically, so 10 seconds is not a guaranteed upper bound on decode time.
- **PNG:** Animated or interlaced PNGs and those with an alpha channel or `tRNS` transparency are unsupported.

## Controls and features

`Solar Brightness` is an opt-in schedule, not a lux sensor. Using SNTP and the saved location, it blends from Night Brightness (20% by default) at -6° to Day Brightness (100% by default) at +6° solar elevation. Both accept 5–100%. Missing time or location keeps the current brightness; the schedule never changes power. Turning the panel on or off leaves Solar Brightness and the saved manual level unchanged. Changing brightness manually turns Solar Brightness off; switching Solar Brightness off directly saves the current level as the manual level.

**Power button:** Release after 50 ms to 2 seconds to toggle the panel. Release after **10 to 60 seconds** to reset ESPHome preferences and reboot. Both ranges include their endpoints; other hold times do nothing. After a reset, check your Wi-Fi setup and saved settings. Exactly what gets cleared depends on ESPHome.

**Brightness button:** A press of 50–1,999 ms cycles through 25%, 50%, 75%, and 100% brightness; manual adjustment disables Solar Brightness. Releasing the button after **2–10 seconds** toggles Solar Brightness without changing power. Other hold lengths do nothing. While a timer or stopwatch is full-screen without an overlay, a short brightness press pauses or resumes it, and a 2–10-second hold stops and closes it. A short press dismisses a finished timer.

Available dashboards are:

- now-playing
- forecast weather
- landscape weather
- equalizer bars
- equalizer waveform
- split-flap clock
- analog clock
- binary clock
- digital clock
- shadow clock
- DDP

Both weather dashboards use the same [weather settings](#home-assistant-controls-and-api-actions). Equalizer views use the panel microphone. If a saved dashboard is no longer in the catalog, the display starts on the analog clock.

If the dashboard you select isn't ready, the previous dashboard can stay on screen for up to about three seconds. If the new dashboard still isn't ready then, you'll see `Loading` and its name. `Loading` appears without that wait if you selected Now Playing, the dashboard reports it's unavailable, or there's no previous dashboard to show. The selected dashboard opens when it's ready; you don't need to select it again.

Selecting a dashboard that does not use the microphone turns the microphone off immediately, even if the previous equalizer is still on screen.

If Home Assistant disconnects while Now Playing is waiting for new artwork, the displayed track keeps its title and cover, shows an amber warning, and stops advancing its progress bar.

The landscape weather dashboard shows a decorated Christmas tree and gifts throughout December in the panel’s timezone. Snow appears only when the weather calls for it. Without a synchronized clock, the dashboard shows the regular tree.

Weather forecast hours are labeled in the selected panel timezone. If the panel clock has not synchronized, `NO CLOCK` marks the last received conditions and the forecast hours are hidden. `STALE` marks expired conditions with no covering forecast. `NO COVERAGE` means the clock falls outside the available data without the cache having expired. Neither state presents old forecast hours as upcoming. `Weather Refresh Interval` controls how often a dashboard requests new data while preparing or visible. A fresh Home Assistant reading needs no hourly forecast.

Timer and stopwatch start as a banner over the selected dashboard. A successful `timer_start` response confirms the timer started, not that its banner has reached the screen. A timeout or disconnect does not cancel the request; check `Timing Mode` and `Timing State` before retrying. Timing Pause, Resume, Stop, Minimize, and Show buttons/actions control the active session. Minimize selects the banner; Show selects the full-screen view. Notifications and reactions temporarily replace the banner. Timer completion opens full-screen and sounds the alarm. Full-screen timing suspends DDP reception and now-playing artwork fetching; the banner does not. `Timing Visible` is on for full-screen timing, not banner mode, independent of panel power or covering notifications.

Select `ddp` to display images from a DDP sender. Configure the sender with the display's IPv4 address, UDP port 4048, destination ID 1, and 4,096 RGB pixels arranged as 64 rows of 64 pixels, left-to-right from the top-left corner.

Entry starts black. If full-screen timing covers DDP, the last displayed image returns when DDP is uncovered. Stopping the sender leaves the last image until you switch dashboards or turn the display off. Lost or reordered packets can leave stale regions; there is no retransmission. The supported [DDP packet contract](firmware.md#54-external-data-and-microphone-work) is documented in the firmware reference.

## OTA update

OTA updates require the development environment and real `esphome/secrets.yaml` described in [CONTRIBUTING.md](../CONTRIBUTING.md#setup). The computer and display must be able to reach each other over the network. Keep the display on stable USB-C power for the complete update.

From the repository root, build, upload over the network, and follow the rebooted device log with:

```bash
.venv/bin/esphome run esphome/pixoo64.yaml --device pixoo64.local
```

When rotating the API key, retain the current key securely, set the new key in `esphome/secrets.yaml`, and add `--prompt-ota-key` to the command above. Enter the current key at the prompt to authorize the upload. After reboot, use the new key to reauthenticate the existing ESPHome entry in Home Assistant and update any other API clients.

If mDNS does not resolve `pixoo64.local`, replace it with the device's IPv4 address. Confirm that the upload reaches 100%, the device reboots, and logs reconnect before treating the update as complete. An operational display renders a firmware-update message when the OTA writer starts. Do not interrupt power during the upload.

Use the generated OTA application image only through ESPHome's network upload; do not write it at UART offset `0x0`. A failed update that does not return to the network may require the restore procedure below.

## Restore

Enter ROM download mode and write only the complete, checksum-verified backup created by you from that same unit:

```bash
.venv/bin/python -m esptool --port /dev/tty.usbserial-0001 --baud 230400 \
  write-flash 0x0 <your-full-flash-backup>.bin
```

Do not substitute an image from this repository or another device for that backup. This repository supplies no stock firmware. After the write succeeds, disconnect USB-C power, confirm that `IO0` is no longer connected to `GND`, and reconnect USB-C power to boot the restored image.

## Logs

For logs over the network or an attached 3.3 V UART adapter:

```bash
.venv/bin/esphome logs esphome/pixoo64.yaml --device pixoo64.local
.venv/bin/esphome logs esphome/pixoo64.yaml --device /dev/tty.usbserial-0001
```

The configured serial logger uses 115200 baud. The USB-C connector itself does not provide serial data.

## Troubleshooting

- **No serial response or flash connection:** confirm ROM download mode, common ground, crossed TX/RX wiring, a 3.3 V adapter, and USB-C power. Do not connect adapter VCC.
- **Configuration/build fails:** follow the clean-environment and production-build steps in [CONTRIBUTING.md](../CONTRIBUTING.md).
- **No Wi-Fi connection:** join `Pixoo64 Setup` with your configured fallback password and submit new station credentials through the captive portal.
- **Resets under load:** use a suitable USB-C power supply and check the panel power connections. The production configuration limits Wi-Fi transmit power because full power caused brownouts on the documented mainboard.
- **Logs report `Panel fault: display disabled until reboot`:** the firmware has shut off the LEDs and stopped dashboard and microphone activity. Power and dashboard controls cannot restore the display. Use the `reboot` API action; if the same error returns, disconnect power and check the power supply and panel connections before trying again.
- **Weather is unavailable:** check Wi-Fi and `Weather Provider`. For Open-Meteo, check the coordinates and Internet access. For Home Assistant, `SET WEATHER ENTITY` means the entity ID is missing or invalid. Enter a `weather.*` ID in `Weather Entity`. If you see `NO DATA` above `WEATHER ENTITY`, check that the entity exists and has a current state. The dashboard retries automatically. If only forecasts are missing, check [action permission and forecast support](#home-assistant-controls-and-api-actions).
- **Solar Brightness does not change:** verify SNTP time has synchronized and Latitude and Longitude are valid. This is a solar schedule, not a response to room lighting.
- **Now-playing shows unconfigured:** invoke `now_playing_configure` with a valid `media_player.*` entity and the Home Assistant HTTP base URL to use for relative artwork references.
- **Metadata appears without cover artwork:** check the resolved artwork URL from the display's network. It must return HTTP 200 without a redirect. For HTTPS, the certificate must match the URL hostname and the server must supply a chain trusted by the firmware's bundled public certificate authorities. Self-signed certificates and private certificate authorities are not trusted by the production build. The response must satisfy the [artwork format and resource limits](#now-playing-artwork). Progressive JPEG can fail the decode-memory or work limits even when its encoded body is small; re-encode or resize the image if necessary.

## Privacy and limitations

The configuration contains no Divoom cloud client, MQTT client, or web server. DDP input is unauthenticated and unencrypted; any sender that can reach UDP port 4048 can supply pixels while the DDP dashboard is visible. Use only on a trusted network and do not expose this port to the Internet. DDP does not grant control over dashboard selection, panel power, brightness, or native-API actions.

Open-Meteo requests go to `https://api.open-meteo.com/v1/forecast` and include latitude and longitude rounded to four decimal places plus weather query fields. The request sends no credentials. With Home Assistant selected, the display reads the configured entity and requests supported forecasts through the encrypted native API. It does not fall back to Open-Meteo.

Solar Brightness uses local SNTP time and the persisted location only; it sends no solar, ambient-light, or Home Assistant `sun` requests.

Now-playing metadata uses the encrypted native API. The configured entity ID and Home Assistant base URL persist in device preferences. Artwork requests use the relative or absolute URL supplied by Home Assistant; signed query values are not written to logs. The `http_request` logger tag is disabled because upstream transport errors can log complete URLs; adapter diagnostics omit queries. Open-Meteo and HTTPS artwork use the shared client's [certificate verification](firmware.md#54-external-data-and-microphone-work). The client follows no redirects, and plain HTTP artwork remains unencrypted. SNTP is enabled; its server is not specified here.

Current limitations include no SD-card reading, no Home Assistant raw-frame API, no Divoom app/cloud compatibility, no panel-MCU reflashing, and no full-operation HTTP cancellation. Hardware compatibility beyond the documented target is unknown.
