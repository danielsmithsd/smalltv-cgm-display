# smalltv-cgm-display

Firmware that turns a **GeekMagic SmallTV-Ultra** (ESP8266, 240×240 screen) into a
bedside/desk display for a **FreeStyle Libre** continuous glucose monitor. It reads the
latest value from **LibreLinkUp** over WiFi and shows it large, with a trend arrow, the
change over the last ~5 minutes, and how old the reading is.

> **Not a medical device.** This is a hobby project using an unofficial API that can
> change or stop working at any time. Do not rely on it for treatment decisions, and do
> not use it in place of the alarms in your Libre app. Not affiliated with Abbott or
> GeekMagic.

## Features

- Big color-coded reading (urgent low / low / in range / high / very high), trend arrow
  from LibreLinkUp, change over ~5 minutes, minutes since the reading, clock.
- mg/dL or mmol/L.
- On-screen alerts: flashing frame for low, high and stale data; urgent low also flashes
  the backlight. Steadier at night. Snooze from the web page (urgent low max 15 min).
- Day/night brightness (1–100%) with configurable night hours.
- Settings web page at `http://cgm-display.local` (or the device's IP), dark theme,
  works on a phone, live-updating reading.
- JSON endpoint for Home Assistant or scripts: `/api/glucose`. Diagnostics: `/info`.
- **Can always be updated over WiFi**, in every mode (normal, WiFi setup, recovery).
- **Recovery mode** without opening the case: power-cycle it 3 times quickly, or let it
  crash 4 times in a row, and it starts a bare WiFi network that only offers firmware
  update.
- Restarts itself if it can't get a reading for 30 minutes (keeping the last value on
  screen, marked stale), and if WiFi is gone for 10 minutes.

## Hardware

GeekMagic **SmallTV-Ultra** only (ESP8266 / ESP-12F module, ST7789 240×240 display).
Not the ESP32-based "Pro". The USB-C port is **power only**: there is no USB data
connection.

## You need

A **LibreLinkUp follower account** (a second email address). In the LibreLink app:
*Connected apps → LibreLinkUp → add a connection*, accept the invite in the LibreLinkUp
app, and set a password. The display logs in with that follower account.

## Installing

### From the stock GeekMagic firmware (over WiFi)

1. Download `smalltv-cgm-display-<version>.bin` from
   [Releases](../../releases).
2. Open the stock web page at the IP shown on the device, find the firmware update
   section, and upload the `.bin`. Keep the stock `.bin` from
   [GeekMagicClock/smalltv-ultra](https://github.com/GeekMagicClock/smalltv-ultra) if you
   want to go back.

Untested caveat: current builds are about 540 KB. If the stock updater says there is not
enough space, use the serial method below.

### Over serial (always works)

Because USB is power only, serial flashing means opening the case and wiring to the
ESP-12F module's edge pads with any **3.3 V** USB-to-serial adapter. (An ESP8266
NodeMCU/Wemos dev board works too: tie its RST to GND and use its TX/RX pins
straight-through, TX→TX and RX→RX.)

| Adapter | ESP-12F pad |
|---|---|
| TX | RXD |
| RX | TXD |
| GND | GND |
| GND, during power-up only | GPIO0 (enters flash mode) |

Power the SmallTV from its own USB. Then:

```bash
esptool --port /dev/cu.usbserial-XXXX read-flash 0 0x400000 backup.bin   # keep this private: it contains your WiFi password
esptool --port /dev/cu.usbserial-XXXX write-flash 0x0 smalltv-cgm-display-<version>.bin
```

Disconnect GPIO0 and power-cycle.

## First setup

1. The screen shows **CGM-Setup**. Join that WiFi network from a phone and open
   `http://192.168.4.1`. Pick your 2.4 GHz network and enter its password.
2. The screen shows its IP. Open `http://cgm-display.local` (or the IP), enter the
   LibreLinkUp follower email and password, and save.
3. A reading appears within a minute or two.

## Updating

- Web: open `http://cgm-display.local/update` and upload a `.bin`.
- Command line, from a clone of this repo:

  ```bash
  ./build.sh --upload cgm-display.local
  ```

  This builds, uploads, then waits until the device reports the new build ID.

An upload that is too large, cut off or corrupted is rejected and the current firmware
keeps running. After "Update Success", leave it powered for ~30 s while it installs.

## Recovery mode

If a build misbehaves, unplug and replug the power **3 times, each within 10 seconds of
the last**. The boot screen counts `recovery 1/3`, `2/3`. On the third boot it shows
**RECOVERY MODE** and starts an open WiFi network **CGM-Recovery**: join it and open
`http://192.168.4.1/update`. If it can reach your saved WiFi it is also reachable at its
usual address. Recovery mode also starts by itself after 4 crash-reboots in a row, and
exits after 5 minutes with no web activity. It runs no glucose code, and can erase all
settings if a bad setting is the problem.

## JSON API

`GET /api/glucose` (CORS enabled):

```json
{"mgdl":176,"mmol":9.8,"display":"176","trend":3,"trend_text":"steady",
 "timestamp":1797573600,"age_min":2,"stale":false,"delta_mgdl":3,"delta_display":"+3",
 "range":"in","units":"mg/dL","status":"OK","alert":"none","snoozed":false}
```

`trend`: 1 falling quickly, 2 falling, 3 steady, 4 rising, 5 rising quickly.
`range`: `ulow`, `low`, `in`, `high`, `vhigh`. `alert`: `none`, `urgent_low`, `low`,
`high`, `stale`.

`GET /info` returns version, build, mode, uptime, memory, WiFi signal, reset reason and
update space.

## Building

```bash
./build.sh                         # -> cgm-display-firmware.bin
./build.sh --upload <ip-or-host>   # build and update over WiFi
```

The first run creates `.venv/` with PlatformIO and downloads the ESP8266 toolchain.
Built with the ESP8266 Arduino core 3.1.2, Adafruit GFX + ST7789, ArduinoJson 7.

## Security and limits

- LibreLinkUp's TLS certificate is not validated (not enough memory on the ESP8266).
- The follower password and WiFi password are stored in plain text in flash.
- `/update` has no password: anyone on your network can flash the device.
- The LibreLinkUp API is unofficial and rate limited; keep the poll interval at 60 s or
  more.

## License

[GPL-3.0-or-later](LICENSE).
