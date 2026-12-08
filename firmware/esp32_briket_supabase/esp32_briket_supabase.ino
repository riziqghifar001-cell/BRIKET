#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include "config.h"

// =========================================================
// 1. KONFIGURASI WIFI & SUPABASE
// =========================================================
const char* SUPABASE_URL      = "https://ejfftyrdmcrdkqvxxhxy.supabase.co";
const char* SUPABASE_ANON_KEY = "sb_publishable_Zf7P8fH6ULcn2ll90UVMBA_IG7umqkn";

// =========================================================
// 2. KONFIGURASI PIN HARDWARE ESP32
// =========================================================
#define PIN_RELAY_WIPER   25   // Relay 1 (CH-1): Motor Pemotong Wiper
#define PIN_RELAY_AC      26   // Relay 2 (CH-2): Kontaktor / Motor AC Ekstruder
#define PIN_SENSOR_PROX   18   // Sensor E18-D80NK NPN (INPUT_PULLUP)
#define PIN_EMERGENCY     33   // Saklar Push-Lock Darurat ke GND (INPUT_PULLUP)
#define PIN_BUZZER        14   // Buzzer Alarm Darurat & Indikator Deteksi
#define PIN_BTN_START     27   // Tombol Fisik START (aktif LOW ke GND)
#define PIN_BTN_STOP      32   // Tombol Fisik STOP  (aktif LOW ke GND)

#define RELAY_ACTIVE_LOW  true
#define PROX_ACTIVE_LOW   true
#define EMERG_ACTIVE_LOW  true

// =========================================================
// 3. PARAMETER TIMING PROSES BRIKET
// =========================================================
const unsigned long CUT_PAUSE_MS      = 1500;
const unsigned long WIPER_RUN_MS      = 100;
const unsigned long PROX_DEBOUNCE_MS  = 50;
const unsigned long SYNC_INTERVAL_MS  = 1500;
const unsigned long DETECT_BEEP_MS    = 120;

enum MachineState {
  STATE_STOPPED,
  STATE_RUNNING,
  STATE_CUTTING,
  STATE_EMERGENCY
};

Preferences prefs;
portMUX_TYPE stateMux = portMUX_INITIALIZER_UNLOCKED;

volatile MachineState currentState = STATE_STOPPED;
volatile uint32_t briketCount      = 0;
volatile bool ch1WiperOn           = false;
volatile bool ch2AcOn              = false;
volatile bool emergencyActive      = false;
volatile bool syncImmediate        = true;

unsigned long cutStartMs           = 0;
unsigned long detectBeepUntilMs    = 0;
bool proxLatched                   = false;
unsigned long lastProxChangeMs     = 0;
bool lastRawProx                   = false;

void setRelay(uint8_t pin, bool on) {
  if (RELAY_ACTIVE_LOW) {
    digitalWrite(pin, on ? LOW : HIGH);
  } else {
    digitalWrite(pin, on ? HIGH : LOW);
  }
}

void saveCountToNVS(uint32_t val) {
  prefs.putUInt("count", val);
}

const char* stateToString(MachineState st) {
  switch (st) {
    case STATE_RUNNING:   return "RUNNING";
    case STATE_CUTTING:   return "CUTTING";
    case STATE_EMERGENCY: return "EMERGENCY";
    default:              return "STOPPED";
  }
}

void applyOutputs(MachineState st, unsigned long now) {
  if (st == STATE_EMERGENCY) {
    ch1WiperOn = false;
    ch2AcOn    = false;
    setRelay(PIN_RELAY_WIPER, false);
    setRelay(PIN_RELAY_AC, false);
    digitalWrite(PIN_BUZZER, ((now / 150) % 2 == 0) ? HIGH : LOW);
  } else if (st == STATE_CUTTING) {
    ch2AcOn = false;
    setRelay(PIN_RELAY_AC, false);

    bool wiperShouldRun = (now - cutStartMs) < WIPER_RUN_MS;
    ch1WiperOn = wiperShouldRun;
    setRelay(PIN_RELAY_WIPER, wiperShouldRun);
    digitalWrite(PIN_BUZZER, (now < detectBeepUntilMs) ? HIGH : LOW);
  } else if (st == STATE_RUNNING) {
    ch1WiperOn = false;
    ch2AcOn    = true;
    setRelay(PIN_RELAY_WIPER, false);
    setRelay(PIN_RELAY_AC, true);
    digitalWrite(PIN_BUZZER, (now < detectBeepUntilMs) ? HIGH : LOW);
  } else {
    ch1WiperOn = false;
    ch2AcOn    = false;
    setRelay(PIN_RELAY_WIPER, false);
    setRelay(PIN_RELAY_AC, false);
    digitalWrite(PIN_BUZZER, (now < detectBeepUntilMs) ? HIGH : LOW);
  }
}

void commandStart() {
  portENTER_CRITICAL(&stateMux);
  if (!emergencyActive && currentState == STATE_STOPPED) {
    currentState = STATE_RUNNING;
    proxLatched = false;
    syncImmediate = true;
    Serial.println("[CMD] -> START (RUNNING)");
  }
  portEXIT_CRITICAL(&stateMux);
}

void commandStop() {
  portENTER_CRITICAL(&stateMux);
  if (!emergencyActive && currentState != STATE_STOPPED) {
    currentState = STATE_STOPPED;
    syncImmediate = true;
    Serial.println("[CMD] -> STOP (STOPPED)");
  }
  portEXIT_CRITICAL(&stateMux);
}

void commandResetCount() {
  portENTER_CRITICAL(&stateMux);
  briketCount = 0;
  syncImmediate = true;
  portEXIT_CRITICAL(&stateMux);
  saveCountToNVS(0);
  Serial.println("[CMD] -> RESET_CNT (count = 0)");
}

String extractJsonField(const String& json, const String& key) {
  String pattern = "\"" + key + "\":";
  int idx = json.indexOf(pattern);
  if (idx < 0) return "";
  idx += pattern.length();
  while (idx < (int)json.length() && (json[idx] == ' ' || json[idx] == '\"')) {
    idx++;
  }
  int endIdx = idx;
  while (endIdx < (int)json.length() &&
         json[endIdx] != '\"' &&
         json[endIdx] != ',' &&
         json[endIdx] != '}' &&
         json[endIdx] != ']') {
    endIdx++;
  }
  return json.substring(idx, endIdx);
}

void supabaseSyncTask(void* pvParameters) {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.printf("[WIFI] Menghubungkan ke %s ...\n", WIFI_SSID);

  unsigned long lastSyncMs = 0;
  unsigned long lastWifiLogMs = 0;
  bool initialCloudPulled = false;

  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      unsigned long now = millis();
      if (now - lastWifiLogMs > 4000) {
        lastWifiLogMs = now;
        Serial.printf("[WIFI] Belum terhubung (status=%d). Cek SSID/Password.\n", (int)WiFi.status());
      }
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }

    static bool ipPrinted = false;
    if (!ipPrinted) {
      ipPrinted = true;
      Serial.print("[WIFI] Terhubung! IP ESP32: ");
      Serial.println(WiFi.localIP());
    }

    unsigned long now = millis();
    bool force = false;

    portENTER_CRITICAL(&stateMux);
    force = syncImmediate;
    portEXIT_CRITICAL(&stateMux);

    if (!force && (now - lastSyncMs < SYNC_INTERVAL_MS)) {
      vTaskDelay(pdMS_TO_TICKS(80));
      continue;
    }

    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;
    http.setTimeout(6000);

    String endpoint = String(SUPABASE_URL) + "/rest/v1/mesin_briket?id=eq.1";

    if (http.begin(client, endpoint + "&select=count,cmd")) {
      http.addHeader("apikey", SUPABASE_ANON_KEY);

      int code = http.GET();
      if (code == 200) {
        String body = http.getString();
        String cmdVal = extractJsonField(body, "cmd");
        String cntVal = extractJsonField(body, "count");

        if (!initialCloudPulled && cntVal.length() > 0) {
          uint32_t cloudCount = (uint32_t)cntVal.toInt();
          portENTER_CRITICAL(&stateMux);
          if (briketCount == 0 && cloudCount > 0) {
            briketCount = cloudCount;
            saveCountToNVS(briketCount);
          }
          portEXIT_CRITICAL(&stateMux);
          initialCloudPulled = true;
        }

        if (cmdVal == "START") {
          commandStart();
        } else if (cmdVal == "STOP") {
          commandStop();
        } else if (cmdVal == "RESET_CNT") {
          commandResetCount();
        }
      } else {
        Serial.printf("[SB GET] HTTP %d -> %s\n", code, http.errorToString(code).c_str());
      }
      http.end();
    } else {
      Serial.println("[SB GET] Gagal http.begin()");
    }

    MachineState snapState;
    uint32_t snapCount;
    bool snapCh1, snapCh2, snapEmerg;

    portENTER_CRITICAL(&stateMux);
    snapState     = currentState;
    snapCount     = briketCount;
    snapCh1       = ch1WiperOn;
    snapCh2       = ch2AcOn;
    snapEmerg     = emergencyActive;
    syncImmediate = false;
    portEXIT_CRITICAL(&stateMux);

    String payload = "{";
    payload += "\"state\":\"" + String(stateToString(snapState)) + "\",";
    payload += "\"count\":" + String(snapCount) + ",";
    payload += "\"ch1_wiper\":" + String(snapCh1 ? "true" : "false") + ",";
    payload += "\"ch2_ac\":" + String(snapCh2 ? "true" : "false") + ",";
    payload += "\"emergency\":" + String(snapEmerg ? "true" : "false") + ",";
    payload += "\"cmd\":\"NONE\"";
    payload += "}";

    if (http.begin(client, endpoint)) {
      http.addHeader("apikey", SUPABASE_ANON_KEY);
      http.addHeader("Content-Type", "application/json");
      http.addHeader("Prefer", "return=minimal");

      int pCode = http.PATCH(payload);
      if (pCode < 200 || pCode >= 300) {
        String resp = http.getString();
        Serial.printf("[SB PATCH] HTTP %d | %s\n", pCode, resp.c_str());
      } else {
        Serial.printf("[SB OK] PATCH %d | state=%s | count=%lu\n", pCode, stateToString(snapState), (unsigned long)snapCount);
      }
      http.end();
    } else {
      Serial.println("[SB PATCH] Gagal http.begin()");
    }

    lastSyncMs = millis();
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== BRIKET PRESS ESP32 BOOT ===");

  pinMode(PIN_RELAY_WIPER, OUTPUT);
  pinMode(PIN_RELAY_AC, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);

  setRelay(PIN_RELAY_WIPER, false);
  setRelay(PIN_RELAY_AC, false);
  digitalWrite(PIN_BUZZER, LOW);

  pinMode(PIN_SENSOR_PROX, PROX_ACTIVE_LOW ? INPUT_PULLUP : INPUT);
  pinMode(PIN_EMERGENCY,   EMERG_ACTIVE_LOW ? INPUT_PULLUP : INPUT);
  pinMode(PIN_BTN_START,   INPUT_PULLUP);
  pinMode(PIN_BTN_STOP,    INPUT_PULLUP);

  prefs.begin("briket_nvs", false);
  briketCount = prefs.getUInt("count", 0);
  Serial.printf("[NVS] Count awal: %lu\n", (unsigned long)briketCount);

  xTaskCreatePinnedToCore(
    supabaseSyncTask,
    "SupabaseSync",
    8192,
    NULL,
    1,
    NULL,
    0
  );
}

void loop() {
  unsigned long now = millis();

  bool rawEmerg = (digitalRead(PIN_EMERGENCY) == (EMERG_ACTIVE_LOW ? LOW : HIGH));

  portENTER_CRITICAL(&stateMux);
  if (rawEmerg && !emergencyActive) {
    emergencyActive = true;
    currentState = STATE_EMERGENCY;
    syncImmediate = true;
    Serial.println("[EMERG] AKTIF -> STATE_EMERGENCY");
  } else if (!rawEmerg && emergencyActive) {
    emergencyActive = false;
    currentState = STATE_STOPPED;
    syncImmediate = true;
    Serial.println("[EMERG] LEPAS -> STATE_STOPPED");
  }
  portEXIT_CRITICAL(&stateMux);

  if (!emergencyActive) {
    if (digitalRead(PIN_BTN_START) == LOW) {
      commandStart();
    } else if (digitalRead(PIN_BTN_STOP) == LOW) {
      commandStop();
    }
  }

  bool rawProx = (digitalRead(PIN_SENSOR_PROX) == (PROX_ACTIVE_LOW ? LOW : HIGH));
  if (rawProx != lastRawProx) {
    lastProxChangeMs = now;
    lastRawProx = rawProx;
  }
  bool stableProx = ((now - lastProxChangeMs) >= PROX_DEBOUNCE_MS) ? rawProx : proxLatched;
  if (!stableProx) {
    proxLatched = false;
  }

  MachineState st;
  portENTER_CRITICAL(&stateMux);
  st = currentState;
  portEXIT_CRITICAL(&stateMux);

  if (st == STATE_RUNNING) {
    if (stableProx && !proxLatched) {
      proxLatched = true;
      cutStartMs = now;
      detectBeepUntilMs = now + DETECT_BEEP_MS;

      uint32_t updatedCount = 0;
      portENTER_CRITICAL(&stateMux);
      briketCount++;
      updatedCount = briketCount;
      currentState = STATE_CUTTING;
      syncImmediate = true;
      portEXIT_CRITICAL(&stateMux);

      saveCountToNVS(updatedCount);
    }
  } else if (st == STATE_CUTTING) {
    if (now - cutStartMs >= CUT_PAUSE_MS) {
      portENTER_CRITICAL(&stateMux);
      if (currentState == STATE_CUTTING) {
        currentState = STATE_RUNNING;
        syncImmediate = true;
      }
      portEXIT_CRITICAL(&stateMux);
    }
  }

  portENTER_CRITICAL(&stateMux);
  st = currentState;
  applyOutputs(st, now);
  portEXIT_CRITICAL(&stateMux);

  static unsigned long lastProxPrintMs = 0;
  if (now - lastProxPrintMs >= 500) {
    lastProxPrintMs = now;
    Serial.printf("[IO RAW] GPIO18=%d GPIO33=%d | state=%s | count=%lu\n",
                  digitalRead(PIN_SENSOR_PROX),
                  digitalRead(PIN_EMERGENCY),
                  stateToString(st),
                  (unsigned long)briketCount);
  }

  delay(2);
}
