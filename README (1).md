# ESP32 Vehicle Rollover Alert System

An ESP32 DevKit V1 reads a ball tilt sensor and sends a **Telegram message** when a vehicle rolls over, then a **second message** when the vehicle is upright again.

> ⚠️ **Hobby / educational project.** It has **not** been validated as a safety device, and this version of the code has not been tested on real hardware. Do not rely on it as your only way to detect an accident. Test it yourself (see [Testing](#8-testing-procedure)) before use.

---

## Features

- Rollover confirmed only after the sensor reports *flipped* continuously for **2 seconds**
- Recovery confirmed only after the sensor reports *upright* continuously for **3 seconds**
- Two-stage false-trigger protection: a 50 ms switch debounce plus the 2 s / 3 s confirmation windows
- Exactly **one** rollover message and **one** recovery message per event (no duplicates)
- Automatic Wi-Fi reconnection that does not block the sensor logic
- Telegram retry queue with exponential backoff (5 s → 10 s → 20 s → 40 s → 60 s max) and support for Telegram's `retry_after` rate limit
- Messages created while offline are delivered later, with a note saying they are late
- Correct JSON escaping of message text
- Credentials kept in a separate, git-ignored `secrets.h`
- Uses only libraries bundled with the ESP32 Arduino core (no extra installs)

---

## Repository layout

```
rollover_alert/
├── rollover_alert.ino    # Main sketch
├── secrets.example.h     # Credential template (copy to secrets.h)
├── secrets.h             # YOUR credentials - created by you, never committed
├── .gitignore
├── LICENSE               # MIT License
├── SETUP.txt             # Detailed step-by-step setup guide
└── README.md
```

The Arduino IDE requires the `.ino` file to be inside a folder with the **same name** (`rollover_alert`).

---

## 1. Components

| Qty | Component | Notes |
|-----|-----------|-------|
| 1 | ESP32 DevKit V1 (ESP-WROOM-32) | 30- or 38-pin version both work |
| 1 | Ball tilt sensor | Either a bare 2-pin ball switch (e.g. SW-520D) **or** a 3-pin ball tilt module (VCC / GND / signal) |
| – | Jumper wires | Female-female or as needed for your board |
| 1 | USB cable | Must support data, not charge-only. Micro-USB or USB-C depending on board |
| 1 | Power source in the vehicle | e.g. a 5 V USB car adapter feeding the DevKit's USB port |
| – | 2.4 GHz Wi-Fi with internet | e.g. a phone hotspot or in-vehicle router. **ESP32 does not support 5 GHz** |

No buzzer, LED, or external resistor is required.

---

## 2. Pin connections

### Option A: 2-pin ball switch

| Ball switch pin | ESP32 DevKit V1 pin |
|-----------------|---------------------|
| Pin 1 (either leg) | **GPIO 4** (labelled `D4` or `G4`) |
| Pin 2 (other leg) | **GND** |

A bare ball switch has no polarity. The ESP32's internal pull-up resistor is enabled in code, so no external resistor is needed.

### Option B: 3-pin ball tilt module

| Module pin | ESP32 DevKit V1 pin |
|------------|---------------------|
| VCC (+) | **3V3** |
| GND (−) | **GND** |
| Signal (S / DO / OUT) | **GPIO 4** |

> Power the module from **3V3, not 5V/VIN**. ESP32 GPIO pins are not 5 V tolerant, and a module powered from 5 V may output 5 V on its signal pin.

Pin labels differ between modules. Check the markings on yours.

---

## 3. Sensor active HIGH / LOW explained

The sketch uses `INPUT_PULLUP` on GPIO 4 and this setting:

```cpp
constexpr int FLIPPED_STATE = HIGH;
```

**2-pin switch:** the pull-up holds the pin HIGH. When the ball closes the contacts, the pin is pulled to GND and reads **LOW**.

| Ball switch | Pin reads |
|-------------|-----------|
| Closed (ball resting on contacts) | LOW |
| Open (ball rolled away) | HIGH |

Most ball switches are **closed when upright** and **open when upside-down**, so `FLIPPED_STATE = HIGH`.

**3-pin module:** the module drives the signal pin itself. Some output HIGH when tilted and some output LOW.

**How to check yours:** open the Serial Monitor and tilt the sensor. The sketch prints lines like:

```
[SENSOR] Debounced reading: UPRIGHT (pin = LOW)
```

If it says `FLIPPED` while the sensor is upright, change `FLIPPED_STATE` to `LOW` and upload again.

**Mounting:** the reading depends on how the sensor is mounted. Fix it firmly so that the vehicle's normal driving position gives a stable *UPRIGHT* reading. A ball switch only senses roughly "upright vs. tipped beyond its angle". It cannot measure the exact angle, so a vehicle lying on its side may or may not trigger it depending on mounting.

---

## 4. Create the Telegram bot

1. In Telegram, open a chat with **@BotFather** and send `/newbot`. Follow the prompts.
2. Copy the **bot token** it gives you (looks like `123456789:ABC...`).
3. Open a chat with your new bot and press **Start** (or send `/start`). Bots cannot message you until you have done this.
4. In a browser, open:
   `https://api.telegram.org/bot<YOUR_TOKEN>/getUpdates`
   Find `"chat":{"id":123456789,...}`. That number is your **chat ID**.
   (For a group: add the bot to the group, send a message there, and use the group's ID, which starts with `-`.)

---

## 5. Configure secrets

1. Copy `secrets.example.h` to `secrets.h` in the `rollover_alert` folder.
2. Edit `secrets.h`:

```cpp
#define WIFI_SSID          "MyHotspot"
#define WIFI_PASSWORD      "my-password"
#define TELEGRAM_BOT_TOKEN "123456789:ABCdefGhIJKlmNoPQRstuVWxyz"
#define TELEGRAM_CHAT_ID   "987654321"
```

`secrets.h` is listed in `.gitignore`, so Git ignores it. If you see `#error "secrets.h must #define ..."` when compiling, the file is missing or one of the four `#define` lines is missing.

Optionally, change `DEVICE_NAME` in `rollover_alert.ino` (for example `"Delivery Van 3"`). It appears in every message.

---

## 6. Arduino IDE setup and upload

Instructions are for Arduino IDE 2.x. IDE 1.8.x is similar.

1. **Install the Arduino IDE** from <https://www.arduino.cc/en/software>.
2. **Add ESP32 board support:**
   - *File → Preferences → Additional boards manager URLs*, add:
     `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
   - *Tools → Board → Boards Manager*, search **esp32**, and install **"esp32 by Espressif Systems"**.
3. **Install the USB driver if needed.** Most DevKit V1 boards use a **CP210x** or **CH340** USB-serial chip. If no port appears when the board is plugged in, install the driver for your chip from Silicon Labs or WCH.
4. **Open the sketch:** *File → Open* → `rollover_alert/rollover_alert.ino`. `secrets.h` should appear as a tab next to it.
5. **Select the board:** *Tools → Board → esp32 →* **ESP32 Dev Module** (or **DOIT ESP32 DEVKIT V1**).
6. **Select the port:** *Tools → Port →* the COM port (Windows) or `/dev/ttyUSB*` / `/dev/cu.*` (Linux/macOS) that appears when the board is plugged in.
7. Click **Verify** (✓) to compile, then **Upload** (→).
   - If upload stalls at `Connecting.....`, **hold the BOOT button** on the board until the upload starts, then release it.
8. Open *Tools → Serial Monitor* and set the baud rate to **115200**. Press the board's **EN/RST** button to see the start-up log.

Expected start-up output (your IP will differ):

```
=== ESP32 Vehicle Rollover Alert System ===
[SENSOR] Initial reading: UPRIGHT (pin = LOW)
[WIFI] Connecting...
[WIFI] Connected. IP: 192.168.1.42
```

---

## 7. How it works

```
UPRIGHT ──flipped──▶ FLIP_PENDING ──flipped for 2 s──▶ FLIPPED  → rollover message queued
   ▲                      │                               │
   │              upright (cancel:                     upright
   │              bump / vibration)                       ▼
   └──────── upright for 3 s ◀──────────────────── RECOVERY_PENDING
             → recovery message queued                    │
                                            flipped again → back to FLIPPED (no new alert)
```

- **Debounce:** the raw pin must be stable for 50 ms before a change is accepted. This filters ball "chatter".
- **Confirmation timers** use `millis()`. There are no long `delay()` calls in the sensor logic.
- **Queue:** each confirmed event adds one message. A message leaves the queue only when Telegram returns HTTP 200. Failures are retried with backoff. HTTP 400/401/403/404, which usually mean a wrong token or chat ID, are retried every 5 minutes and print a hint to the Serial Monitor.
- **Wi-Fi:** auto-reconnect is enabled. If still disconnected, a fresh connection attempt starts every 15 s without waiting for it to finish.

---

## 8. Testing procedure

Do all tests on the bench first, with the Serial Monitor open at 115200 baud and Telegram open on your phone.

### Test 1: Sensor polarity
1. Hold the sensor in its normal upright orientation. The log should show `UPRIGHT`.
2. Turn it upside down. The log should show `FLIPPED`.
3. If it is reversed, change `FLIPPED_STATE` (see section 3) and re-upload.

### Test 2: False-trigger rejection
1. Tilt the sensor upside down for about **1 second**, then return it upright.
2. Expected: `[STATE] Tilt was too short - ignored (bump or vibration).` and **no** Telegram message.
3. Tap or shake the sensor while upright. Expected: no rollover confirmation.

### Test 3: Rollover alert
1. Turn the sensor upside down and hold it there for **more than 2 seconds**.
2. Expected log: `[ALERT] Rollover confirmed!`, then `[TELEGRAM] Message sent.`
3. Expected Telegram: one message starting **"ALERT: Vehicle rollover detected!"**
4. Keep it flipped for 30 seconds or more. Expected: **no** further messages.

### Test 4: Brief upright during rollover
1. While flipped (after Test 3), turn it upright for about **1 second**, then flip it back.
2. Expected: `Upright was too short - still flipped.` with no recovery message and no second rollover alert.

### Test 5: Recovery message
1. Turn the sensor upright and keep it there for **more than 3 seconds**.
2. Expected log: `[ALERT] Recovery confirmed.`, then `[TELEGRAM] Message sent.`
3. Expected Telegram: one message starting **"RECOVERED: Vehicle is upright again."**

### Test 6: Wi-Fi loss and retry
1. Switch off your hotspot or router.
2. Flip the sensor for more than 2 s. Expected: the rollover is confirmed and queued, and the log shows `[WIFI] Not connected. Retrying...` every 15 s.
3. Turn it upright for more than 3 s. Expected: the recovery is queued too.
4. Switch the Wi-Fi back on. Expected: the ESP32 reconnects and sends **both** messages in order. If more than 60 s have passed, each message includes a *"Delivered late..."* note.

### Test 7: Wrong credentials
1. Put a deliberately wrong `TELEGRAM_CHAT_ID` in `secrets.h` and upload.
2. Trigger a rollover. Expected: an HTTP 400 error in the log plus a hint to check the token and chat ID, then a retry in 5 minutes. The board keeps monitoring the sensor.
3. Restore the correct value.

### Test 8: In-vehicle check (stationary)
With the vehicle parked and the engine off, mount the sensor and confirm it reads `UPRIGHT`. Then drive normally (with a passenger watching a laptop, never the driver) over bumps and around corners, and confirm there are no false rollover alerts. Never stage a real rollover.

---

## 9. Limitations

- **Ball switches are crude.** They detect "tipped beyond some angle", not an exact angle. Strong vibration, steep slopes, or hard cornering *might* hold the ball off its contacts for 2 s. An accelerometer/IMU (e.g. MPU6050) would be more reliable.
- **Needs Wi-Fi with internet.** Most vehicles have no Wi-Fi unless you provide a hotspot. A crash may also destroy the hotspot or power supply. A GSM/LTE module would be needed for independent connectivity.
- **No location** is included in messages (there is no GPS).
- **Power:** if vehicle power is cut in the crash, the ESP32 turns off. Consider a small backup battery.
- **Brief blocking during sends:** an HTTPS request can take several seconds (up to the 10 s timeout). The sensor is not sampled during that time. The confirmation timers still work afterwards, but a tilt shorter than the send time may be missed.
- **Queue size:** up to 6 unsent messages are stored. If it fills during a very long outage, the oldest is dropped. Messages are kept in RAM, so a power loss clears the queue.
- **Times are device uptime**, not real-world clock time (there is no NTP sync). The uptime counter wraps after about 49.7 days. The timing logic handles this correctly, but the displayed uptime restarts from zero.
- Not tested on hardware by the author of these changes. Not certified for any safety use.

---

## 10. Security notes

- **`client.setInsecure()`** disables TLS certificate verification. Traffic is still encrypted, but someone controlling your network could impersonate `api.telegram.org` and capture your **bot token**. For better security, use `client.setCACert(...)` with the correct root certificate for `api.telegram.org`. You would need to update it if Telegram changes its certificate chain.
- **Never commit `secrets.h`.** If you accidentally push your bot token, revoke it immediately with @BotFather (`/revoke`) and generate a new one. Removing it from Git history alone is not enough.
- The bot token is never printed to the Serial Monitor. However, credentials are stored in plain text in the ESP32's flash, so anyone with physical access to the board can read them. ESP32 flash encryption can mitigate this, but it is an advanced topic.
- Anyone with your bot token can send messages as your bot. Keep it private.

---

## License

This project is released under the [MIT License](LICENSE).

The software is provided "as is", without warranty of any kind. It is not a certified safety device.
