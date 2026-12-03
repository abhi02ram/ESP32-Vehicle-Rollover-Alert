/*
  ============================================================================
  ESP32 Vehicle Rollover Alert System
  ============================================================================
  Board  : ESP32 DevKit V1 (select "ESP32 Dev Module" or "DOIT ESP32 DEVKIT V1")
  Sensor : Ball tilt switch (2-pin) or ball tilt module (3-pin) on GPIO 4
  Alerts : Telegram Bot API over HTTPS (WiFiClientSecure + HTTPClient)

  What it does:
    1. Reads the tilt sensor every 10 ms and debounces it (50 ms).
    2. If the sensor stays in the FLIPPED state for 2 s, a rollover is confirmed
       and ONE Telegram alert is queued.
    3. If the sensor then stays UPRIGHT for 3 s, recovery is confirmed and ONE
       Telegram recovery message is queued.
    4. Queued messages are sent when Wi-Fi is available. Failed sends are
       retried with an increasing delay (exponential backoff), so nothing is
       lost during short Wi-Fi or Telegram outages and the API is not flooded.
    5. Wi-Fi is reconnected automatically without blocking the sensor logic.

  Credentials live in secrets.h (NOT committed to Git). Copy
  secrets.example.h to secrets.h and fill in your own values.

  NOTE: This code has not been tested on real hardware by the author of these
  changes. Test it yourself using the procedure in README.md before relying
  on it.
  ============================================================================
*/

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include "secrets.h"

// Stop compilation with a clear message if secrets.h is incomplete.
#if !defined(WIFI_SSID) || !defined(WIFI_PASSWORD) || !defined(TELEGRAM_BOT_TOKEN) || !defined(TELEGRAM_CHAT_ID)
#error "secrets.h must #define WIFI_SSID, WIFI_PASSWORD, TELEGRAM_BOT_TOKEN and TELEGRAM_CHAT_ID. Copy secrets.example.h to secrets.h and edit it."
#endif

// ----------------------------------------------------------------------------
// Pin configuration
// ----------------------------------------------------------------------------
constexpr int TILT_SENSOR_PIN = 4;  // Ball tilt sensor signal pin (unchanged)

// ----------------------------------------------------------------------------
// Sensor logic configuration  (READ THIS if alerts fire the wrong way round)
// ----------------------------------------------------------------------------
// The pin uses the ESP32's internal pull-up resistor (INPUT_PULLUP):
//
//   * 2-pin ball switch wired between GPIO 4 and GND:
//       - Switch CLOSED (ball touching contacts)  -> pin reads LOW
//       - Switch OPEN   (ball rolled away)        -> pin reads HIGH
//     Most ball switches are CLOSED when upright and OPEN when tipped over,
//     so FLIPPED_STATE = HIGH is the usual setting.
//
//   * 3-pin module (VCC / GND / signal): the module drives the signal pin
//     itself. Whether it outputs HIGH or LOW when tilted depends on the
//     module, so check it with the Serial Monitor (see README "Testing").
//
// If the Serial Monitor shows "FLIPPED" while the sensor is upright, change
// FLIPPED_STATE to LOW. Mounting orientation also matters: the sensor must be
// mounted so that the vehicle's normal position closes (or opens) it reliably.
constexpr int FLIPPED_STATE = HIGH;
constexpr int SENSOR_PIN_MODE = INPUT_PULLUP;

// Friendly name included in every Telegram message (not a secret).
const char* const DEVICE_NAME = "Vehicle 1";

// ----------------------------------------------------------------------------
// Timing configuration (milliseconds)
// ----------------------------------------------------------------------------
constexpr unsigned long SENSOR_SAMPLE_INTERVAL_MS = 10;     // How often the pin is read
constexpr unsigned long RAW_DEBOUNCE_MS           = 50;     // Pin must be stable this long to count
constexpr unsigned long FLIP_CONFIRM_MS           = 2000;   // Flipped continuously for 2 s => rollover
constexpr unsigned long RECOVERY_CONFIRM_MS       = 3000;   // Upright continuously for 3 s => recovered

constexpr unsigned long WIFI_RETRY_INTERVAL_MS    = 15000;  // Wait between manual reconnect attempts
constexpr uint16_t      HTTP_TIMEOUT_MS           = 10000;  // Max time for one Telegram request

constexpr unsigned long TELEGRAM_RETRY_MIN_MS     = 5000;   // First retry after 5 s
constexpr unsigned long TELEGRAM_RETRY_MAX_MS     = 60000;  // Backoff never exceeds 60 s
constexpr unsigned long TELEGRAM_CONFIG_ERROR_RETRY_MS = 300000; // 5 min if token/chat ID is wrong
constexpr unsigned long TELEGRAM_MIN_GAP_MS       = 1100;   // Gap between consecutive messages
constexpr unsigned long LATE_DELIVERY_NOTE_MS     = 60000;  // Mention delay if sent >60 s late

// ----------------------------------------------------------------------------
// Vehicle state machine
// ----------------------------------------------------------------------------
//   UPRIGHT --(flipped)--> FLIP_PENDING --(2 s flipped)--> FLIPPED  [rollover alert]
//      ^                       |                              |
//      |                  (upright: cancel)              (upright)
//      |                       v                              v
//      +----(3 s upright)---------------------------- RECOVERY_PENDING [recovery msg]
//                                                       |
//                                              (flipped again: back to FLIPPED,
//                                               no new alert)
enum class VehicleState : uint8_t { UPRIGHT, FLIP_PENDING, FLIPPED, RECOVERY_PENDING };

VehicleState vehicleState = VehicleState::UPRIGHT;
unsigned long stateTimerStart = 0;

// Debounced sensor state
int lastRawReading = LOW;
unsigned long lastRawChangeTime = 0;
bool sensorFlipped = false;           // Debounced: true = sensor says flipped
unsigned long lastSensorSampleTime = 0;

// ----------------------------------------------------------------------------
// Notification queue
// ----------------------------------------------------------------------------
// Each confirmed event is added to the queue exactly once, which is what
// prevents duplicate notifications. Messages leave the queue only after
// Telegram answers HTTP 200.
enum class AlertType : uint8_t { ROLLOVER, RECOVERY };

struct PendingAlert {
  AlertType type;
  unsigned long detectedAt;  // millis() when the event was confirmed
};

constexpr uint8_t ALERT_QUEUE_SIZE = 6;
PendingAlert alertQueue[ALERT_QUEUE_SIZE];
uint8_t queueHead = 0;
uint8_t queueCount = 0;

uint8_t sendAttempts = 0;              // Failed attempts for the message at the head
unsigned long lastSendAttemptTime = 0;
unsigned long nextSendDelay = 0;       // Wait this long after lastSendAttemptTime

// Wi-Fi bookkeeping
unsigned long lastWiFiAttemptTime = 0;
bool wifiWasConnected = false;

// ----------------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------------

// Escape text so it is safe inside a JSON string value.
// Handles quotes, backslashes and control characters (newline, tab, etc.).
// UTF-8 characters (bytes >= 0x80) pass through unchanged, which JSON allows.
String jsonEscape(const String& input) {
  String out;
  out.reserve(input.length() + 16);

  for (size_t i = 0; i < input.length(); i++) {
    char c = input[i];
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b";  break;
      case '\f': out += "\\f";  break;
      case '\n': out += "\\n";  break;
      case '\r': out += "\\r";  break;
      case '\t': out += "\\t";  break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[7];
          snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
          out += buf;
        } else {
          out += c;
        }
    }
  }
  return out;
}

// Turn a millis() value into "Xd HH:MM:SS" for human-readable messages.
String formatUptime(unsigned long ms) {
  unsigned long totalSeconds = ms / 1000;
  unsigned long days    = totalSeconds / 86400;
  unsigned long hours   = (totalSeconds % 86400) / 3600;
  unsigned long minutes = (totalSeconds % 3600) / 60;
  unsigned long seconds = totalSeconds % 60;

  char buf[32];
  snprintf(buf, sizeof(buf), "%lud %02lu:%02lu:%02lu", days, hours, minutes, seconds);
  return String(buf);
}

const char* stateName(VehicleState s) {
  switch (s) {
    case VehicleState::UPRIGHT:          return "UPRIGHT";
    case VehicleState::FLIP_PENDING:     return "FLIP_PENDING";
    case VehicleState::FLIPPED:          return "FLIPPED";
    case VehicleState::RECOVERY_PENDING: return "RECOVERY_PENDING";
  }
  return "UNKNOWN";
}

void setVehicleState(VehicleState newState, unsigned long now) {
  Serial.printf("[STATE] %s -> %s\n", stateName(vehicleState), stateName(newState));
  vehicleState = newState;
  stateTimerStart = now;
}

// ----------------------------------------------------------------------------
// Wi-Fi (non-blocking)
// ----------------------------------------------------------------------------
void startWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);   // Let the ESP32 reconnect by itself when possible
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWiFiAttemptTime = millis();
  Serial.println("[WIFI] Connecting...");
}

// Called every loop. Never waits: it only checks status and, if the
// connection has been down for a while, starts a new connection attempt.
void maintainWiFi(unsigned long now) {
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiWasConnected) {
      wifiWasConnected = true;
      Serial.print("[WIFI] Connected. IP: ");
      Serial.println(WiFi.localIP());
    }
    return;
  }

  if (wifiWasConnected) {
    wifiWasConnected = false;
    lastWiFiAttemptTime = now;  // Give auto-reconnect a chance first
    Serial.println("[WIFI] Connection lost.");
  }

  if (now - lastWiFiAttemptTime >= WIFI_RETRY_INTERVAL_MS) {
    lastWiFiAttemptTime = now;
    Serial.println("[WIFI] Not connected. Retrying...");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
}

// ----------------------------------------------------------------------------
// Sensor reading and debounce
// ----------------------------------------------------------------------------
// A ball switch "chatters" when the ball moves. The raw pin must stay at the
// same level for RAW_DEBOUNCE_MS before we accept it as the new sensor state.
void updateSensor(unsigned long now) {
  int raw = digitalRead(TILT_SENSOR_PIN);

  if (raw != lastRawReading) {
    lastRawReading = raw;
    lastRawChangeTime = now;
  }

  if (now - lastRawChangeTime >= RAW_DEBOUNCE_MS) {
    bool flipped = (raw == FLIPPED_STATE);
    if (flipped != sensorFlipped) {
      sensorFlipped = flipped;
      Serial.printf("[SENSOR] Debounced reading: %s (pin = %s)\n",
                    flipped ? "FLIPPED" : "UPRIGHT",
                    raw == HIGH ? "HIGH" : "LOW");
    }
  }
}

// ----------------------------------------------------------------------------
// Notification queue management
// ----------------------------------------------------------------------------
void resetRetryState() {
  sendAttempts = 0;
  nextSendDelay = 0;
}

void queueAlert(AlertType type, unsigned long now) {
  if (queueCount == ALERT_QUEUE_SIZE) {
    // Only possible during a long outage with many rollover/recovery cycles.
    // Drop the oldest so the newest (current) state is always reported.
    Serial.println("[QUEUE] Full - dropping oldest unsent message.");
    queueHead = (queueHead + 1) % ALERT_QUEUE_SIZE;
    queueCount--;
    resetRetryState();
  }

  uint8_t index = (queueHead + queueCount) % ALERT_QUEUE_SIZE;
  alertQueue[index].type = type;
  alertQueue[index].detectedAt = now;
  queueCount++;

  Serial.printf("[QUEUE] %s message queued (%u pending).\n",
                type == AlertType::ROLLOVER ? "Rollover" : "Recovery", queueCount);
}

String buildMessage(const PendingAlert& alert, unsigned long now) {
  String msg;

  if (alert.type == AlertType::ROLLOVER) {
    msg  = "ALERT: Vehicle rollover detected!\n";
    msg += "Device: " + String(DEVICE_NAME) + "\n";
    msg += "The tilt sensor stayed in the flipped position for 2 seconds.\n";
    msg += "Please check on the vehicle and its occupants immediately.\n";
  } else {
    msg  = "RECOVERED: Vehicle is upright again.\n";
    msg += "Device: " + String(DEVICE_NAME) + "\n";
    msg += "The tilt sensor stayed upright for 3 seconds.\n";
  }

  msg += "Detected at device uptime: " + formatUptime(alert.detectedAt);

  unsigned long age = now - alert.detectedAt;
  if (age >= LATE_DELIVERY_NOTE_MS) {
    msg += "\n(Delivered late because of a network problem: sent " +
           formatUptime(age) + " after detection.)";
  }

  return msg;
}

// ----------------------------------------------------------------------------
// Telegram
// ----------------------------------------------------------------------------
// Sends one message. Returns the HTTP status code (200 = success) or a
// negative HTTPClient error code (connection failed, timeout, ...).
// If Telegram asks us to slow down (HTTP 429), retryAfterMs is filled in.
int sendTelegramMessage(const String& text, unsigned long& retryAfterMs) {
  retryAfterMs = 0;

  WiFiClientSecure client;
  // SECURITY NOTE: setInsecure() skips TLS certificate verification. The
  // connection is still encrypted, but the ESP32 cannot prove it is talking
  // to the real api.telegram.org. See README "Security notes".
  client.setInsecure();

  HTTPClient http;
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setTimeout(HTTP_TIMEOUT_MS);

  // The URL contains the bot token, so it is never printed to Serial.
  String url = String("https://api.telegram.org/bot") + TELEGRAM_BOT_TOKEN + "/sendMessage";

  if (!http.begin(client, url)) {
    Serial.println("[TELEGRAM] http.begin() failed.");
    return HTTPC_ERROR_CONNECTION_REFUSED;
  }

  http.addHeader("Content-Type", "application/json");

  String payload = String("{\"chat_id\":\"") + jsonEscape(TELEGRAM_CHAT_ID) +
                   "\",\"text\":\"" + jsonEscape(text) + "\"}";

  int httpCode = http.POST(payload);
  String response = (httpCode > 0) ? http.getString() : String();
  http.end();

  if (httpCode == 200) {
    Serial.println("[TELEGRAM] Message sent.");
  } else if (httpCode < 0) {
    Serial.printf("[TELEGRAM] Request failed: %s\n", HTTPClient::errorToString(httpCode).c_str());
  } else {
    Serial.printf("[TELEGRAM] HTTP %d: %s\n", httpCode, response.c_str());

    if (httpCode == 429) {
      // Telegram replies with e.g. {"parameters":{"retry_after":17}}
      int idx = response.indexOf("\"retry_after\":");
      if (idx >= 0) {
        long seconds = response.substring(idx + 14).toInt();
        if (seconds > 0) {
          retryAfterMs = static_cast<unsigned long>(seconds) * 1000UL;
        }
      }
    }
  }

  return httpCode;
}

// Called every loop. Sends the oldest queued message when Wi-Fi is up and
// any retry delay has passed.
void processAlertQueue(unsigned long now) {
  if (queueCount == 0) return;
  if (WiFi.status() != WL_CONNECTED) return;  // Wait for Wi-Fi; no backoff penalty
  if (nextSendDelay > 0 && now - lastSendAttemptTime < nextSendDelay) return;

  const PendingAlert& alert = alertQueue[queueHead];
  String message = buildMessage(alert, now);

  unsigned long retryAfterMs = 0;
  int httpCode = sendTelegramMessage(message, retryAfterMs);

  // sendTelegramMessage() can take a few seconds, so read the clock again.
  lastSendAttemptTime = millis();

  if (httpCode == 200) {
    queueHead = (queueHead + 1) % ALERT_QUEUE_SIZE;
    queueCount--;
    resetRetryState();
    if (queueCount > 0) {
      nextSendDelay = TELEGRAM_MIN_GAP_MS;  // Stay under Telegram's rate limit
    }
    return;
  }

  // Failure: work out how long to wait before trying again.
  if (sendAttempts < 10) sendAttempts++;

  unsigned long delayMs = TELEGRAM_RETRY_MIN_MS << (sendAttempts - 1);  // 5, 10, 20, 40 s ...
  if (delayMs > TELEGRAM_RETRY_MAX_MS) delayMs = TELEGRAM_RETRY_MAX_MS;

  if (httpCode == 400 || httpCode == 401 || httpCode == 403 || httpCode == 404) {
    // These usually mean a wrong token or chat ID, or the bot was never
    // started/was blocked. Retrying quickly will not help.
    Serial.println("[TELEGRAM] Check TELEGRAM_BOT_TOKEN / TELEGRAM_CHAT_ID in secrets.h,");
    Serial.println("           and make sure you pressed /start in your chat with the bot.");
    delayMs = TELEGRAM_CONFIG_ERROR_RETRY_MS;
  }

  if (retryAfterMs > delayMs) delayMs = retryAfterMs;

  nextSendDelay = delayMs;
  Serial.printf("[TELEGRAM] Will retry in %lu s (attempt %u failed).\n",
                delayMs / 1000, sendAttempts);
}

// ----------------------------------------------------------------------------
// Rollover / recovery state machine
// ----------------------------------------------------------------------------
void updateVehicleState(unsigned long now) {
  switch (vehicleState) {
    case VehicleState::UPRIGHT:
      if (sensorFlipped) {
        setVehicleState(VehicleState::FLIP_PENDING, now);
      }
      break;

    case VehicleState::FLIP_PENDING:
      if (!sensorFlipped) {
        Serial.println("[STATE] Tilt was too short - ignored (bump or vibration).");
        setVehicleState(VehicleState::UPRIGHT, now);
      } else if (now - stateTimerStart >= FLIP_CONFIRM_MS) {
        Serial.println("[ALERT] Rollover confirmed!");
        setVehicleState(VehicleState::FLIPPED, now);
        queueAlert(AlertType::ROLLOVER, now);
      }
      break;

    case VehicleState::FLIPPED:
      if (!sensorFlipped) {
        setVehicleState(VehicleState::RECOVERY_PENDING, now);
      }
      break;

    case VehicleState::RECOVERY_PENDING:
      if (sensorFlipped) {
        // Went back to flipped before 3 s: still the same rollover, no new alert.
        Serial.println("[STATE] Upright was too short - still flipped.");
        setVehicleState(VehicleState::FLIPPED, now);
      } else if (now - stateTimerStart >= RECOVERY_CONFIRM_MS) {
        Serial.println("[ALERT] Recovery confirmed.");
        setVehicleState(VehicleState::UPRIGHT, now);
        queueAlert(AlertType::RECOVERY, now);
      }
      break;
  }
}

// ----------------------------------------------------------------------------
// Arduino entry points
// ----------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(500);  // One-time pause so the Serial Monitor can attach

  Serial.println();
  Serial.println("=== ESP32 Vehicle Rollover Alert System ===");

  pinMode(TILT_SENSOR_PIN, SENSOR_PIN_MODE);

  // Start from the sensor's real state so we do not log a fake change.
  // If the vehicle is already flipped at power-on, the normal 2 s
  // confirmation still applies and an alert is sent.
  lastRawReading = digitalRead(TILT_SENSOR_PIN);
  lastRawChangeTime = millis();
  sensorFlipped = (lastRawReading == FLIPPED_STATE);
  Serial.printf("[SENSOR] Initial reading: %s (pin = %s)\n",
                sensorFlipped ? "FLIPPED" : "UPRIGHT",
                lastRawReading == HIGH ? "HIGH" : "LOW");

  startWiFi();
}

void loop() {
  unsigned long now = millis();

  if (now - lastSensorSampleTime >= SENSOR_SAMPLE_INTERVAL_MS) {
    lastSensorSampleTime = now;
    updateSensor(now);
    updateVehicleState(now);
  }

  maintainWiFi(now);
  processAlertQueue(now);  // May take a few seconds while an HTTPS request runs

  delay(1);  // Tiny pause to let background Wi-Fi tasks run smoothly
}
