<p align="center">
  <img src="docs/images/hero.png" alt="Three SmallTV-Ultra displays showing glucose readings, next to the phone settings page" width="100%">
</p>

<h1 align="center">smalltv-cgm-display</h1>

<p align="center">
  <b>Your FreeStyle Libre glucose, big and color-coded, on a tiny desk display.</b><br>
  Firmware for the GeekMagic SmallTV-Ultra (ESP8266, 240×240). It reads LibreLinkUp over WiFi.
</p>

<p align="center">
  <a href="../../releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/danielsmithsd/smalltv-cgm-display?style=flat-square"></a>
  <a href="LICENSE"><img alt="License: GPL-3.0" src="https://img.shields.io/badge/license-GPL--3.0-blue?style=flat-square"></a>
  <img alt="ESP8266" src="https://img.shields.io/badge/ESP8266-Arduino%203.1.2-00979D?style=flat-square">
  <img alt="Updates over WiFi" src="https://img.shields.io/badge/updates-over%20WiFi-success?style=flat-square">
</p>

> [!WARNING]
> **This is not a medical device.** It is a hobby project that uses an unofficial API,
> which can change or stop working at any time. Do not base treatment decisions on it,
> and do not use it instead of the alarms in your Libre app. This project is not
> affiliated with Abbott or GeekMagic.

---

## What it looks like

All of the images below show made-up demo data. The screen images come from the
firmware's own drawing code, rendered on a computer
([`tools/screen-render`](tools/screen-render)). The web pages are the device's real
HTML and CSS, captured at phone size.

| In range | Rising fast, above high | Urgent low |
|:---:|:---:|:---:|
| <img src="docs/images/screen-in-range.png" width="240" alt="112 mg/dL, steady, +2"> | <img src="docs/images/screen-rising.png" width="240" alt="196 mg/dL, rising quickly, +18, yellow frame"> | <img src="docs/images/screen-urgent-low.png" width="240" alt="52 mg/dL, falling quickly, -9, red frame, URGENT LOW"> |
| Green number, trend arrow and the change over about 5 minutes. | A flashing frame in the range color. | Red frame, and the backlight flashes. |

| mmol/L | No recent data | WiFi setup |
|:---:|:---:|:---:|
| <img src="docs/images/screen-mmol.png" width="240" alt="6.4 mmol/L, rising, +0.3"> | <img src="docs/images/screen-stale.png" width="240" alt="Grey 143, 23 min ago - STALE"> | <img src="docs/images/screen-setup.png" width="240" alt="Setup screen: join CGM-Setup"> |
| Pick mg/dL or mmol/L on the settings page. | After 15 minutes with no reading the number turns grey and the screen says **STALE**. | On first boot, the screen tells you what to do next. |

| Sparkline, in range | Sparkline, rising | Sparkline, urgent low |
|:---:|:---:|:---:|
| <img src="docs/images/screen-spark-in-range.png" width="240" alt="112 with a 3-hour sparkline, middle line 123"> | <img src="docs/images/screen-spark-rising.png" width="240" alt="196 with a rising sparkline"> | <img src="docs/images/screen-spark-urgent-low.png" width="240" alt="52 with a falling sparkline, red frame"> |
| Under the number, show the last 3 hours instead of the trend and change. | The line takes the color of each range it passes through. | The dashed line marks the middle of the graph, labeled with its value. |

### The settings page

Open `http://cgm-display.local` on any phone or computer on your WiFi. The reading
at the top updates live.

<p align="center">
  <img src="docs/images/ui-phone.png" width="300" alt="Settings page on a phone: live reading, snooze buttons, units and ranges, alert toggles">
  &nbsp;&nbsp;
  <img src="docs/images/ui-alert.png" width="300" alt="Settings page during an urgent low, snoozed for 12 minutes">
</p>

<details>
<summary><b>See the whole page</b> (screen, account, advanced and device sections)</summary>
<p align="center"><img src="docs/images/ui-settings.png" width="360" alt="The full settings page"></p>
</details>

<details>
<summary><b>WiFi setup and recovery pages</b></summary>
<p align="center">
  <img src="docs/images/ui-wifi-setup.png" width="300" alt="WiFi setup page">
  &nbsp;&nbsp;
  <img src="docs/images/ui-recovery.png" width="300" alt="Recovery mode page">
</p>
</details>

---

## Features

**On the screen**
- A big reading in color: urgent low, low, in range, high and very high
- The trend arrow from LibreLinkUp, plus how much the reading changed in about 5 minutes
- How old the reading is (minutes, then hours, then days), and a clock
- **Time zone:** pick from a list of common zones in plain words, or a UTC offset with a daylight saving rule. Daylight saving time always switches by itself.
- **Below the number**, pick the trend arrow and change, a 3-hour sparkline, or both alternating every 10 seconds. After a restart, the sparkline fills in at once from LibreLinkUp's recent history.
- mg/dL or mmol/L
- Separate day and night brightness, each 1–100%, with night hours you choose. The lowest setting is 1%, so the screen never turns off by accident.
- **Night colors:** at night every color is drawn closer to black (5–100%, default 40%), so you can leave it on all night. The urgent-low frame stays full bright.

**Alerts**
- Low, high and no-data alerts flash a frame around the screen. Urgent low also flashes the backlight.
- At night, the frame stays steady instead of flashing. You choose whether urgent low still flashes at night.
- Snooze for 15 min, 30 min, 1 hr or 2 hr from the web page. An urgent low snooze ends after 15 minutes at most.

**Built so you don't brick it**
- **Always updatable over WiFi**, in every mode: normal, WiFi setup and recovery
- **Recovery mode** without opening the case: power-cycle it 3 times quickly. It also starts by itself after 4 crashes in a row.
- An upload that is too large, cut off or corrupted is rejected, and the current firmware keeps running
- **Automatic updates** from this repo's releases, once a day at an hour you choose. Releases are signed, and the display installs a download only if its signature checks out.
- Checking for new readings pauses while an upload is in progress
- If no reading arrives for 30 minutes, or WiFi is down for 10 minutes, it restarts itself. The last value stays on screen, marked stale.

**For tinkerers**
- `http://cgm-display.local`, found on your network by name (mDNS)
- A JSON API at `/api/glucose` for Home Assistant, scripts or a status bar
- Diagnostics at `/info`
- One command to build, upload and confirm the update: `./build.sh --upload cgm-display.local`

---

## Hardware

You need a **GeekMagic SmallTV-Ultra**, the model with an ESP8266 / ESP-12F module and
an ST7789 240×240 screen. The ESP32-based "Pro" model won't work.

**Where to buy:** [GeekMagic SmallTV on Amazon](https://www.amazon.com/dp/B0FCX4JRPC?tag=openclosure-20).
Make sure you pick the **Ultra** model: listings often offer the ESP32 "Pro" alongside it.
<sub>As an Amazon Associate I earn from qualifying purchases.</sub>

> [!NOTE]
> The USB-C port only supplies power; there is no USB data connection. Updates go over
> WiFi. A serial cable is needed only as a last resort (see below).

## Before you start: a LibreLinkUp follower account

The display signs in as a **follower** (a second email address), never as your main
LibreLink account.

1. In the **LibreLink** app, go to *Connected apps → LibreLinkUp* and add a connection.
2. Accept the invitation in the **LibreLinkUp** app and set a password.
3. The display uses that email and password.

---

## Install

### Option A: from the stock GeekMagic firmware, over WiFi (two steps, mostly automatic)

The stock firmware only has room to install about 520 KB at a time, and the full
firmware is bigger. So you install a small **installer** first, and it fetches the
rest from GitHub by itself.

1. Download `smalltv-cgm-display-installer-<version>.bin` from
   [Releases](../../releases/latest).
2. Open the stock web page at the IP address shown on the device. Find the firmware
   update section and upload the installer.
3. The display restarts into the installer, joins the WiFi network the stock firmware
   was using, downloads the latest release from GitHub, checks its signature, and
   installs it. The screen shows each step. This takes about a minute.
   - If it can't join your WiFi, the screen says **Join WiFi network "CGM-Setup"**:
     join it from your phone, open `http://192.168.4.1` and enter your WiFi.
   - If the download fails, it tries again every 5 minutes. You can also open the
     address on its screen and upload `smalltv-cgm-display-<version>.bin` by hand.
4. The full firmware starts and continues with [First setup](#first-setup). It
   remembers your WiFi from the installer.

To be able to go back, keep a copy of the stock firmware from
[GeekMagicClock/smalltv-ultra](https://github.com/GeekMagicClock/smalltv-ultra).

### Option B: over serial (always works)

Open the case and wire any **3.3 V** USB-to-serial adapter to the edge pads of the
ESP-12F module. An ESP8266 dev board such as a NodeMCU or Wemos also works: tie its
RST pin to GND, then connect its TX to TX and RX to RX.

**What you need**

- **A 3.3 V USB-to-serial adapter.** A CP2102 adapter like
  [this one on Amazon](https://www.amazon.com/dp/B0GWDS3VR2?tag=openclosure-20) works.
  If yours has a 3.3 V / 5 V jumper or switch, set it to **3.3 V**: 5 V on the TX line
  can damage the ESP8266.
- **Female-to-female jumper wires** (Dupont), 4 of them, from the adapter's pins.
  [This set on Amazon](https://www.amazon.com/dp/B01EV70C78?tag=openclosure-20) includes them.
- **A way to hold the wires on the module's edge pads:** small
  [test-hook clips](https://www.amazon.com/dp/B08M5GNY47?tag=openclosure-20), or a soldering iron and thin wire. Clips are enough for a
  one-time flash.
- **A small screwdriver or plastic pry tool** to open the case.
- **A [USB-C-to-USB-A adapter](https://www.amazon.com/dp/B098XSKR7W?tag=openclosure-20)** if your computer has only USB-C and the serial
  adapter has a USB-A plug.

You don't need a breadboard. Power the display from its own USB cable, never from the
adapter's 3.3 V or 5 V pin: the adapter can't supply enough current for the WiFi.

<sub>As an Amazon Associate I earn from qualifying purchases.</sub>

| Adapter | ESP-12F pad |
|---|---|
| TX | RXD |
| RX | TXD |
| GND | GND |
| GND, during power-up only | GPIO0 (starts flash mode) |

Power the SmallTV from its own USB cable, then run:

```bash
# Back up first. Keep this file private: it contains your WiFi password.
esptool --port /dev/cu.usbserial-XXXX read-flash 0 0x400000 backup.bin
esptool --port /dev/cu.usbserial-XXXX write-flash 0x0 smalltv-cgm-display-<version>.bin   # the full firmware, no installer needed
```

Disconnect GPIO0 from GND and power-cycle the display.

## First setup

1. The screen says **Join WiFi network "CGM-Setup"**. Join that network from your phone
   and open `http://192.168.4.1`. Choose your 2.4 GHz WiFi network and enter its password.
2. The display restarts and shows its IP address. Open `http://cgm-display.local`, or
   that IP address. Enter the follower email and password, then tap **Save settings**.
3. A reading appears within a minute or two.

## Updating

- **Automatically:** under *Updates* on the settings page, **Install updates
  automatically** is on by default, checking at 4 AM. Once a day at that hour, the
  display asks GitHub for the latest release. If it's newer, the display restarts,
  downloads it, checks its signature and installs it. It skips the check during an
  urgent low. **Check now** does the same right away.
- **From the web page:** under *Device*, tap **Firmware update**, or go to
  `http://cgm-display.local/update`, and upload `smalltv-cgm-display-<version>.bin`.
- **From the command line**, in a copy of this repo:

  ```bash
  ./build.sh --upload cgm-display.local
  ```

  This builds and signs the firmware and checks that it fits in the device's update
  space. It then uploads it and waits until the device reports the new build ID.

After **Update Success**, leave it plugged in for about 30 seconds while it installs.

### Signed firmware

Every release is signed with a private key that never leaves the maintainer's
computer. Firmware the display downloads **by itself** (automatic updates and the
installer) must carry that signature. A download that is unsigned or modified is
refused, and the current firmware keeps running.

Firmware you **upload yourself** (the web page, `build.sh --upload`, or the
installer's upload page) is installed without that check, so your own builds work
as before. `build.sh` signs builds when it finds a key at
`~/.config/smalltv-cgm-display/signing-key.pem` (or `$SIGNING_KEY`). Unsigned builds
work fine for uploading by hand.

## Recovery mode

If an update misbehaves, unplug the display and plug it back in **3 times, each time
within 10 seconds of the last**. The boot screen counts up: `power-cycle again: recovery 1/3`, then `2/3`.

<img align="right" src="docs/images/screen-recovery.png" width="200" alt="Recovery mode screen">

On the third boot, the screen shows **RECOVERY MODE** and the display starts an open
WiFi network called **CGM-Recovery**. Join it and open `http://192.168.4.1/update`. If
the display can reach your saved WiFi, it is also available at its usual address.

- Recovery mode runs no glucose code. It only offers firmware update, restart and
  *Erase all settings*, in case a bad setting is the problem.
- It also starts by itself after 4 crash-restarts in a row.
- It returns to normal mode after 5 minutes with no web activity.

<br clear="right">

---

## More than one display

Install the same firmware on each display. There's nothing to configure:

1. The first display you set up with a LibreLinkUp account becomes the **leader**. It
   is `cgm-display.local` and the only one that logs in to LibreLinkUp.
2. Every display that starts later finds the leader on your WiFi by itself. It becomes
   a **follower**, takes a unique name such as `cgm-display-1a2b3c.local` (shown on its
   screen at startup), and reads from the leader every 30 seconds. A follower needs only
   WiFi; you don't enter a Libre account.
3. Ranges, alerts, snooze, brightness and night hours are set separately on each
   display, so the bedroom one can be dim while the kitchen one stays bright.

If the leader is unplugged, followers keep the last reading on screen, marked stale,
and look for the leader again every 5 minutes. After 30 minutes without data, a
follower restarts. If it has its own LibreLinkUp account, it then takes over as the
leader.

## JSON API

`GET /api/glucose` (CORS is enabled)

```json
{
  "mgdl": 112, "mmol": 6.2, "display": "112",
  "trend": 3, "trend_text": "steady",
  "timestamp": 1700000000, "age_min": 2, "stale": false,
  "delta_mgdl": 2, "delta_display": "+2",
  "range": "in", "units": "mg/dL",
  "status": "OK", "alert": "none", "snoozed": false
}
```

| Field | Values |
|---|---|
| `trend` | `1` falling quickly · `2` falling · `3` steady · `4` rising · `5` rising quickly |
| `range` | `ulow` · `low` · `in` · `high` · `vhigh` |
| `alert` | `none` · `urgent_low` · `low` · `high` · `stale` |

`GET /api/history` returns the sparkline points as `{"points":[[timestamp, mgdl], ...]}`.

`GET /info` returns the role (leader, follower or standalone), the version, build, mode, uptime, free memory, WiFi signal strength,
reset reason and update space.

<details>
<summary>Example: Home Assistant sensor</summary>

```yaml
rest:
  - resource: http://cgm-display.local/api/glucose
    scan_interval: 60
    sensor:
      - name: Glucose
        value_template: "{{ value_json.mgdl }}"
        unit_of_measurement: mg/dL
        json_attributes: [trend_text, delta_display, age_min, range, alert]
```
</details>

## Building from source

```bash
./build.sh                         # writes cgm-display-firmware.bin
./build.sh --upload <ip-or-host>   # builds, then updates the device over WiFi
./build.sh --installer             # builds the small installer
./build.sh --release               # signed firmware + installer in dist/, for a release
```

The first run creates `.venv/`, installs PlatformIO and downloads the ESP8266 toolchain.
The firmware uses the ESP8266 Arduino core 3.1.2, Adafruit GFX with the ST7789 driver,
and ArduinoJson 7.

To redraw the screen images in this README after changing the screen layout, run
`tools/screen-render/render.sh`.

## Security and limits

- The LibreLinkUp TLS certificate is not checked, because the ESP8266 doesn't have
  enough memory.
- The follower password and WiFi password are stored unencrypted in the device's
  flash memory.
- `/update` has no password, so anyone on your network can install firmware on the
  device. Keep it on a network you trust. (Automatic updates install only signed
  releases.)
- The display contacts only Abbott's LibreLinkUp servers, pool.ntp.org (for the clock),
  and GitHub (once a day, for updates; turn **Install updates automatically** off to
  stop that). GitHub's TLS certificate isn't checked either; the firmware signature
  protects downloads.
- The LibreLinkUp API is unofficial and rate limited. Keep **Check every** at 60
  seconds or more.

## License

[GPL-3.0-or-later](LICENSE). The README images contain only made-up demo data.
