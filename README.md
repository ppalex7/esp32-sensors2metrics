# ESP32 sensors → Yandex Monitoring

The firmware reads SCD40 and either BMP580 or BME280 and sends sensor metrics to Yandex Monitoring.

## Flash layout (no OTA)

The project uses a single `factory` application partition, no OTA slots and no OTA metadata partition. NVS is retained for Wi-Fi and device settings, as is the PHY initialization partition. For a new configuration, `sdkconfig.defaults` selects 4 MiB flash and `partitions/4mb.csv`.

| Flash capacity | Custom partition CSV | Application size |
| --- | --- | ---: |
| 2 MiB | `partitions/2mb.csv` | 1984 KiB |
| 4 MiB | `partitions/4mb.csv` | 4032 KiB |
| 8 MiB | `partitions/8mb.csv` | 8128 KiB |
| 16 MiB | `partitions/16mb.csv` | 16320 KiB |

If the board has a different flash capacity, or you already have a local `sdkconfig`, use `idf.py menuconfig`:

1. Set **Serial flasher config → Flash size** to the actual capacity of the board.
2. Under **Partition Table**, select **Custom partition table CSV** and the corresponding file from the table above. Use the default partition table offset, `0x8000`.
3. Build and use `idf.py flash` for the first update, so the partition table and bootloader are flashed as well as the application. Do not use `app-flash` alone when changing the layout.

Changing a partition layout can affect previously stored flash data. Normally only the firmware needs updating after the new layout is installed; **do not erase the entire flash** unless you also want to clear the stored device labels (and other NVS settings).

## Build-time settings

Copy `main/credentials.h.example` to `main/credentials.h` and set the Wi-Fi credentials and Monitoring token locally. Configure the Monitoring folder ID, pressure sensor and GPIOs as before. The `location` and `room` build settings are available only when the local HTTP server is disabled.

For a local defaults file, use `sdkconfig.defaults.local` (ignored by Git), e.g. `idf.py -D SDKCONFIG_DEFAULTS='sdkconfig.defaults;sdkconfig.defaults.local' build`.

## Local status and configuration

Connect to the same Wi-Fi network as the device. Open `http://<esp32-ip>/` (the IP address is printed in the serial log after connecting). The page shows the most recent valid measurement values and their readiness flags, the SCD40's new-data flag from the latest polling cycle, uptime, and the stored `location` and `room` labels. Measurements refresh automatically every five seconds; typing into the form is not interrupted by refreshes.

Fill in both labels and click **Save**. On first installation of this firmware, previously compiled-in labels are not migrated; enter them on the page once. The firmware commits the pair to NVS as a single record and uses it for the next monitoring submission, without restarting. Both labels are required; an empty or whitespace-only value disables monitoring submissions, but measurement, the local page and the watchdog continue to operate. Values survive normal resets and firmware updates that preserve NVS.

Labels can contain up to 128 UTF-8 bytes each. Leading/trailing ASCII whitespace is trimmed.

The HTTP page is intended for a trusted local network; it has no authentication or TLS. Do not expose the device HTTP port to the Internet or an untrusted network.

### Disable the local web server

In `idf.py menuconfig`, open **Local web server → Enable local HTTP server** (`CONFIG_LOCAL_WEB_SERVER_ENABLED`, enabled by default). Turning it off excludes the web handlers, status snapshots and embedded HTML from the application and prevents any local HTTP server from starting. Sensor readings and outgoing monitoring requests continue to work.

For battery-powered devices, disable the HTTP server and enter `location` and `room` under **Yandex.Monitoring configuration** in `menuconfig`. The web-disabled build only uses these compiled-in labels and does not read or overwrite the labels in NVS. Monitoring is skipped if either configured label is empty or invalid. Neither the page nor the local JSON API is available with the web server disabled.

When the HTTP server is enabled, both build settings are hidden and ignored, even if they were previously saved in `sdkconfig`. The firmware uses only the labels stored in NVS. Switching between the two build modes does not overwrite the saved NVS labels.

### Local HTTP API

- `GET /api/status`: current labels, measurements (`value` and `ready`), SCD40 data readiness, uptime and whether labels permit sending.
- `POST /api/labels`: set both labels with `Content-Type: application/json`, e.g. `{"location":"home","room":"living_room"}`. Returns the saved values or an HTTP error if validation or NVS saving fails. An empty string is accepted to disable submission.

### SCD40 temperature offset calibration

With **Local web server → Enable SCD40 temperature offset calibration** enabled (the default), the status page offers a manual calibration button. Let the assembled device reach thermal equilibrium in its normal operating mode before using it. BMP580/BME280 is treated as the reference thermometer; its own temperature accuracy and self-heating affect the result.

The sensor task waits up to 60 seconds for a fresh, valid reading from both sensors. It stops SCD40 measurement, reads the existing offset, calculates `new offset = old offset + SCD40 temperature - reference temperature`, and rejects values outside the recommended 0–20 °C range. It verifies the raw offset before issuing `persist_settings` to save it in the sensor's own EEPROM, then resumes low-power periodic measurements. The alert shows temperatures, old/new offsets in °C and hexadecimal, and whether persistence succeeded. A new SCD40 sample can take approximately 30 seconds after restarting measurements. Calibration is manual because EEPROM writes are limited.

API: `POST /api/scd40/calibrate-temperature` with an empty body and `Content-Type: application/json` queues a calibration and returns `202 Accepted` with an `id`. Poll `GET /api/status` for `scd40_temperature_calibration`: `state` is `idle`, `pending`, `running`, `succeeded` or `failed`. The terminal status includes available old/new raw offsets, reference/SCD40 temperatures, `persisted` and any error. A concurrent request returns `409 Conflict`. When calibration is disabled at build time, the endpoint and status field are omitted and the button remains hidden.

### Plant lighting (WeAct ESP32-C6 MINI)

In `idf.py menuconfig`, enable **Plant lighting → Enable plant lighting control (GPIO14)** (`CONFIG_PLANT_LIGHTING_ENABLED`, off by default). The option is only available for the ESP32-C6 target with the local HTTP server enabled. The feature does not change the existing sensor and RGB LED logic.

Use the pin marked **14**, between 13 and 15 on the board header (not the chip's physical pin number). GPIO14 is neither a boot strapping pin nor used by the board LED, USB, UART0 or flash. The firmware drives an active-high low-side, logic-level N-channel MOSFET using LEDC channel 0 with 5 kHz, 13-bit PWM: 0% = off, 100% = on. Keep an external gate-to-source pull-down resistor so the load remains off while the MCU is in reset or being flashed. Use a MOSFET specified for the 3.3 V gate drive, check switching losses at the load current and connect the MCU and power supply grounds. The build rejects a GPIO14 conflict with `DEBUG_PIN`, `I2C_MASTER_SDA` or `I2C_MASTER_SCL`.

The firmware starts SNTP after acquiring Wi-Fi IP, using `pool.ntp.org` by default, and periodically synchronizes system time (normally hourly, via the ESP-IDF setting `CONFIG_LWIP_SNTP_UPDATE_DELAY`). The NTP server and POSIX time zone are configurable in the same menu. The default `MSK-3` is Moscow time (UTC+3, no daylight saving). The local page displays synchronized local time, the target output state, whether a transition is in progress and the current PWM duty percentage.

The lighting section of the page has an operating-mode selector separate from the daily schedule form:

- **Automatic:** the on transition starts when the start time is reached; the off transition starts when the end time is reached. The schedule must be within the same day, with start strictly earlier than end. The independent lighting task checks the time every five seconds, including while the monitoring client is busy or the Internet is temporarily unavailable after a successful synchronization. Subsequent SNTP corrections are reflected in the schedule.
- **Manual:** On and Off start their transitions immediately whenever the current mode is manual, even if automatic mode is saved in NVS. The On button is not available until the first successful SNTP synchronization. Manual commands are rejected by the API in active automatic mode. Switching from automatic to manual sets the target to off.
- **Mode selector:** changes the operating mode immediately without writing to NVS or applying unsaved schedule edits. Returning to automatic mode immediately reevaluates the saved schedule. The page shows the current mode separately from the saved one.
- **Save:** commits the current mode and both times to a single NVS record and applies the new schedule. Saving while already in manual mode does not interrupt the current manual output. The saved settings survive ordinary resets and loss of power (provided NVS is not erased); temporary mode changes do not. First-use defaults are manual/off with a schedule of 08:00–20:00. The manual On/Off state itself is not stored; after any restart the output is off until the first successful SNTP synchronization, and manual mode then requires a new On command.

Both automatic and manual switching use a non-blocking hardware fade with a linear PWM ramp of approximately eight seconds from 0% to 100% or vice versa (512 steps, 78 PWM periods per step; approximately 7.99 seconds). If the target changes during a transition, the current fade is stopped and reversed from its current duty at the same rate, so a partial transition is proportionally shorter. Repeating the same command does not restart the fade. The timer and PWM channel are initialized at zero duty before network startup; no fade is started until the initial SNTP synchronization allows the light to turn on.

When the feature is disabled no lighting GPIO configuration, scheduler, SNTP initialization, lighting API endpoints or visible lighting controls are added.

API (only when enabled; POST requests require `Content-Type: application/json`):

- `GET /api/status`: includes `plant_lighting` with `automatic` (current operating mode), `saved_automatic` (mode restored on restart), `on_minute`, `off_minute` (applied schedule, integer minutes after local midnight), `output_on` (target state), `fading`, `brightness_percent` (current PWM duty), `clock_ready` and `local_time` (or `null` before synchronization).
- `POST /api/plant-light/settings`: e.g. `{"automatic":true,"on_minute":480,"off_minute":1200}`. Rejects invalid times, saves and returns current lighting status.
- `POST /api/plant-light/mode`: `{"automatic":true}` or `{"automatic":false}`. Switches the current operating mode without saving it to NVS and returns lighting status.
- `POST /api/plant-light/manual`: `{"on":true}` or `{"on":false}`. Returns lighting status; `409 Conflict` if automatic mode is active (regardless of the saved mode) or if turning on before synchronization.

All three POST responses wrap the lighting status in `plant_lighting`. As with the rest of the local API, use only on the trusted local network.
