> Part of [**app-pixels.com**](https://www.app-pixels.com) — browse + flash this app at [`/apps/sun-moon`](https://www.app-pixels.com/apps/sun-moon).

# sun-moon

**Sun & Moon** · v1.0.0

Sunrise/sunset times and a full-moon countdown for your location — computed on the device (NOAA solar equations + synodic moon phase). WiFi is used only once at boot, to set the clock via NTP.

**Hardware:** Waveshare ESP32-S3 1.8" AMOLED Touch

**Tags:** `#astronomy` `#clock` `#offline`

## Screens
- **SUN** — a horizon dome with the sun's live position and elevation, degree ticks and E/W markers, sunrise/sunset times, daylight length, solar noon, and a live countdown to the next sunrise/sunset.
- **MOON** — the current phase rendered geometrically, days until the next full moon, phase name, illumination, and the next new-moon date.

## Controls
- **PWR** — switch between the Sun and Moon screens
- **BOOT** — preview a future day (today → +1 … +6 → back to today)

## USB mode is built in
Plug the device into a computer over USB-C and the SD card mounts as a normal drive — edit `setup.txt` right there, then unplug. No need to flash the **USB Stick** app first.

## `setup.txt` keys
- `LATITUDE`, `LONGITUDE` — decimal degrees (default Vienna, 48.21 / 16.37).
- `TIMEZONE` — POSIX TZ string (e.g. `CET-1CEST,M3.5.0,M10.5.0/3`), or `UTC_OFFSET` in hours.
- `SSID` / `PASSWORD` (+ `SSID2`/`SSID3`) — WiFi for the one-time NTP sync.
- plus the usual `BRIGHTNESS`, `TIMEOUT`.

Accuracy: sun times ±2 min, full moon ±1 day.

## Build

1. Install [arduino-cli](https://arduino.github.io/arduino-cli/) or Arduino IDE 2.x.
2. Add the ESP32 board package (≥ 3.1.0):

   ```
   arduino-cli core update-index --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
   arduino-cli core install esp32:esp32 --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
   ```

3. Install the required Arduino libraries:

   - Adafruit XCA9554
   - GFX Library for Arduino (moononournation)
   - SensorLib (lewishe)
   - XPowersLib (lewishe)

4. Compile and upload:

   ```
   FQBN='esp32:esp32:esp32s3:USBMode=default,CDCOnBoot=cdc,PSRAM=opi,FlashSize=16M,FlashMode=qio,PartitionScheme=app3M_fat9M_16MB,UploadSpeed=921600,LoopCore=1,EventsCore=1'
   arduino-cli compile -b "$FQBN" --build-path /tmp/sunmoon_build .
   arduino-cli upload  -b "$FQBN" --input-dir /tmp/sunmoon_build -p /dev/ttyACM0 .
   ```

   For browser flashing without a build environment, use the [pre-built binary](https://www.app-pixels.com/apps/sun-moon).

## License

MIT — see [LICENSE](LICENSE). Do whatever you want with it.

---

Part of the [app-pixels.com](https://www.app-pixels.com) catalogue · live listing: https://www.app-pixels.com/apps/sun-moon
