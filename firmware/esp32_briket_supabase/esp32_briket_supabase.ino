#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <WebServer.h>
#include <esp_system.h>
#include "config.h"

// =========================================================
// 1. KONFIGURASI WIFI & SUPABASE
// =========================================================
const char* SUPABASE_URL      = "https://ejfftyrdmcrdkqvxxhxy.supabase.co";
const char* SUPABASE_ANON_KEY = "sb_publishable_Zf7P8fH6ULcn2ll90UVMBA_IG7umqkn";
const char* SUPABASE_ROOT_CA = R"PEM(
-----BEGIN CERTIFICATE-----
MIIDdTCCAl2gAwIBAgILBAAAAAABFUtaw5QwDQYJKoZIhvcNAQEFBQAwVzELMAkG
A1UEBhMCQkUxGTAXBgNVBAoTEEdsb2JhbFNpZ24gbnYtc2ExEDAOBgNVBAsTB1Jv
b3QgQ0ExGzAZBgNVBAMTEkdsb2JhbFNpZ24gUm9vdCBDQTAeFw05ODA5MDExMjAw
MDBaFw0yODAxMjgxMjAwMDBaMFcxCzAJBgNVBAYTAkJFMRkwFwYDVQQKExBHbG9i
YWxTaWduIG52LXNhMRAwDgYDVQQLEwdSb290IENBMRswGQYDVQQDExJHbG9iYWxT
aWduIFJvb3QgQ0EwggEiMA0GCSqGSIb3DQEBAQUAA4IBDwAwggEKAoIBAQDaDuaZ
jc6j40+Kfvvxi4Mla+pIH/EqsLmVEQS98GPR4mdmzxzdzxtIK+6NiY6arymAZavp
xy0Sy6scTHAHoT0KMM0VjU/43dSMUBUc71DuxC73/OlS8pF94G3VNTCOXkNz8kHp
1Wrjsok6Vjk4bwY8iGlbKk3Fp1S4bInMm/k8yuX9ifUSPJJ4ltbcdG6TRGHRjcdG
snUOhugZitVtbNV4FpWi6cgKOOvyJBNPc1STE4U6G7weNLWLBYy5d4ux2x8gkasJ
U26Qzns3dLlwR5EiUWMWea6xrkEmCMgZK9FGqkjWZCrXgzT/LCrBbBlDSgeF59N8
9iFo7+ryUp9/k5DPAgMBAAGjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNVHRMBAf8E
BTADAQH/MB0GA1UdDgQWBBRge2YaRQ2XyolQL30EzTSo//z9SzANBgkqhkiG9w0B
AQUFAAOCAQEA1nPnfE920I2/7LqivjTFKDK1fPxsnCwrvQmeU79rXqoRSLblCKOz
yj1hTdNGCbM+w6DjY1Ub8rrvrTnhQ7k4o+YviiY776BQVvnGCv04zcQLcFGUl5gE
38NflNUVyRRBnMRddWQVDf9VMOyGj/8N7yy5Y0b2qvzfvGn9LhJIZJrglfCm7ymP
AbEVtQwdpf5pLGkkeB6zpxxxYu7KyJesF12KwvhHhm4qxFYxldBniYUr+WymXUad
DKqC5JlR3XC321Y9YeRq4VzW9v493kHMB65jUr9TU/Qr6cf9tveCX4XSQRjbgbME
HMUfpIBvFSDJ3gyICh3WZlXi/EjJKSZp4A==
-----END CERTIFICATE-----
)";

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
const unsigned long WIFI_PORTAL_HOLD_MS = 5000;
const unsigned long WIFI_CONNECT_TIMEOUT_MS = 30000;
const unsigned long WIFI_PORTAL_CLOSE_DELAY_MS = 10000;

enum MachineState {
  STATE_STOPPED,
  STATE_RUNNING,
  STATE_CUTTING,
  STATE_EMERGENCY
};

Preferences prefs;
WebServer wifiSetupServer(80);
portMUX_TYPE stateMux = portMUX_INITIALIZER_UNLOCKED;

volatile MachineState currentState = STATE_STOPPED;
volatile uint32_t briketCount      = 0;
volatile bool ch1WiperOn           = false;
volatile bool ch2AcOn              = false;
volatile bool emergencyActive      = false;
volatile bool syncImmediate        = true;
volatile bool wifiPortalActive     = false;

String wifiSsid;
String wifiPassword;
String pendingWifiSsid;
String pendingWifiPassword;
bool wifiConnectPending = false;
bool wifiConnectionFailed = false;
bool wifiAwaitingDisconnect = false;
unsigned long wifiConnectStartedMs = 0;
unsigned long wifiPortalConnectedMs = 0;
unsigned long stopButtonPressedMs = 0;
bool stopButtonHoldStarted = false;
bool stopButtonHoldTriggered = false;

unsigned long cutStartMs           = 0;
unsigned long detectBeepUntilMs    = 0;
bool proxLatched                   = false;
unsigned long lastProxChangeMs     = 0;
bool lastRawProx                   = false;

void setupWifiPortalRoutes() {
  wifiSetupServer.on("/", HTTP_GET, []() {
    static const char page[] = R"HTML(
<!doctype html>
<html lang="id">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Konfigurasi Wi-Fi Briket</title>
  <style>
    body{font:16px system-ui,sans-serif;max-width:480px;margin:40px auto;padding:0 18px;background:#10141c;color:#f3f5f8}
    h1{font-size:1.5rem}p{color:#b5bdca;line-height:1.5}
    label{display:block;margin:18px 0 6px}
    input{box-sizing:border-box;width:100%;padding:12px;border:1px solid #596273;border-radius:8px;background:#080a0f;color:#fff;font:inherit}
    button{margin-top:20px;padding:12px 18px;border:0;border-radius:8px;background:#10b981;color:#06251b;font:600 1rem system-ui;cursor:pointer}
    #status{min-height:1.5em;color:#fbbf24}
  </style>
</head>
<body>
  <h1>Atur Wi-Fi ESP32</h1>
  <p>Masukkan jaringan Wi-Fi yang akan digunakan mesin. Kredensial disimpan di perangkat dan tidak dikirim ke Supabase.</p>
  <form action="/save" method="post">
    <label for="ssid">Nama Wi-Fi (SSID)</label>
    <input id="ssid" name="ssid" maxlength="32" required autocomplete="off">
    <label for="password">Password Wi-Fi</label>
    <input id="password" name="password" type="password" maxlength="64" autocomplete="new-password">
    <button type="submit">Simpan dan Hubungkan</button>
  </form>
  <p id="status" role="status"></p>
  <script>
    const statusText = document.getElementById('status');
    async function checkStatus() {
      try {
        const response = await fetch('/status');
        const result = await response.json();
        if (result.state === 'connecting') statusText.textContent = 'Mencoba menghubungkan ke Wi-Fi...';
        else if (result.state === 'connected') statusText.textContent = 'Berhasil terhubung. Portal akan ditutup otomatis.';
        else if (result.state === 'failed') statusText.textContent = 'Gagal terhubung. Periksa SSID/password dan coba lagi.';
      } catch (error) {
        statusText.textContent = 'Koneksi portal terputus.';
      }
    }
    setInterval(checkStatus, 1500);
  </script>
</body>
</html>
)HTML";
    wifiSetupServer.send(200, "text/html; charset=utf-8", page);
  });

  wifiSetupServer.on("/status", HTTP_GET, []() {
    const char* state = wifiConnectPending ? "connecting" :
                        (wifiConnectionFailed ? "failed" :
                        (wifiPortalConnectedMs ? "connected" : "idle"));
    wifiSetupServer.send(200, "application/json", String("{\"state\":\"") + state + "\"}");
  });

  wifiSetupServer.on("/save", HTTP_POST, []() {
    String ssid = wifiSetupServer.arg("ssid");
    String password = wifiSetupServer.arg("password");
    if (ssid.length() == 0 || ssid.length() > 32 ||
        password.length() > 64 ||
        (password.length() > 0 && password.length() < 8)) {
      wifiSetupServer.send(400, "text/plain; charset=utf-8",
                           "SSID/password tidak valid. Password Wi-Fi harus kosong atau 8-64 karakter.");
      return;
    }

    pendingWifiSsid = ssid;
    pendingWifiPassword = password;
    wifiConnectPending = true;
    wifiConnectionFailed = false;
    wifiPortalConnectedMs = 0;
    wifiConnectStartedMs = millis();
    wifiAwaitingDisconnect = WiFi.status() == WL_CONNECTED;

    WiFi.disconnect(false, false);
    WiFi.begin(pendingWifiSsid.c_str(), pendingWifiPassword.c_str());
    wifiSetupServer.send(200, "text/html; charset=utf-8",
                         "<!doctype html><html lang=\"id\"><meta charset=\"utf-8\">"
                         "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
                         "<title>Menghubungkan</title><body><h1>Menghubungkan ke Wi-Fi</h1>"
                         "<p>Periksa status di halaman portal. Jika gagal, masukkan ulang kredensial.</p>"
                         "<p><a href=\"/\">Kembali ke pengaturan</a></p></body></html>");
  });

  wifiSetupServer.onNotFound([]() {
    wifiSetupServer.sendHeader("Location", "/", true);
    wifiSetupServer.send(302, "text/plain", "");
  });
}

void startWifiPortal() {
  if (wifiPortalActive) return;

  WiFi.mode(WIFI_AP_STA);
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char apSsid[24];
  snprintf(apSsid, sizeof(apSsid), "BRIKET-SETUP-%02X%02X", mac[4], mac[5]);

  const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
  String apPassword;
  for (int i = 0; i < 12; i++) {
    apPassword += alphabet[esp_random() % (sizeof(alphabet) - 1)];
  }

  if (!WiFi.softAP(apSsid, apPassword.c_str())) {
    Serial.println("[WIFI SETUP] Gagal mengaktifkan hotspot konfigurasi.");
    return;
  }

  wifiSetupServer.begin();
  wifiPortalActive = true;
  wifiConnectionFailed = false;
  wifiPortalConnectedMs = 0;
  Serial.printf("[WIFI SETUP] Hotspot: %s | Password: %s\n", apSsid, apPassword.c_str());
  Serial.println("[WIFI SETUP] Buka http://192.168.4.1 untuk mengatur jaringan.");
}

void serviceWifiPortal() {
  if (!wifiPortalActive) return;
  wifiSetupServer.handleClient();

  if (wifiConnectPending) {
    if (wifiAwaitingDisconnect && WiFi.status() != WL_CONNECTED) {
      wifiAwaitingDisconnect = false;
    }

    if (!wifiAwaitingDisconnect && WiFi.status() == WL_CONNECTED &&
        WiFi.SSID() == pendingWifiSsid) {
      size_t ssidBytes = prefs.putString("wifi_ssid", pendingWifiSsid);
      size_t passwordBytes = prefs.putString("wifi_pass", pendingWifiPassword);
      if (ssidBytes == 0 || passwordBytes == 0) {
        WiFi.disconnect(false, false);
        pendingWifiSsid = "";
        pendingWifiPassword = "";
        wifiConnectPending = false;
        wifiAwaitingDisconnect = false;
        wifiConnectionFailed = true;
        Serial.println("[WIFI SETUP] Gagal menyimpan kredensial ke NVS.");
        return;
      }

      wifiSsid = pendingWifiSsid;
      wifiPassword = pendingWifiPassword;
      pendingWifiSsid = "";
      pendingWifiPassword = "";
      wifiConnectPending = false;
      wifiAwaitingDisconnect = false;
      wifiPortalConnectedMs = millis();
      Serial.println("[WIFI SETUP] Berhasil terhubung; kredensial tersimpan di NVS.");
    } else if (millis() - wifiConnectStartedMs >= WIFI_CONNECT_TIMEOUT_MS) {
      WiFi.disconnect(false, false);
      pendingWifiSsid = "";
      pendingWifiPassword = "";
      wifiConnectPending = false;
      wifiAwaitingDisconnect = false;
      wifiConnectionFailed = true;
      Serial.println("[WIFI SETUP] Gagal terhubung. Portal tetap aktif untuk percobaan ulang.");
    }
  }

  if (wifiPortalConnectedMs &&
      millis() - wifiPortalConnectedMs >= WIFI_PORTAL_CLOSE_DELAY_MS) {
    wifiSetupServer.stop();
    WiFi.softAPdisconnect(true);
    wifiPortalActive = false;
    wifiPortalConnectedMs = 0;
    Serial.println("[WIFI SETUP] Portal ditutup.");
  }
}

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
  if (!emergencyActive && !wifiPortalActive && currentState == STATE_STOPPED) {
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
  unsigned long lastSyncMs = 0;
  unsigned long lastWifiLogMs = 0;
  bool initialCloudPulled = false;
  bool discardStartAfterReconnect = true;

  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      discardStartAfterReconnect = true;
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
    client.setCACert(SUPABASE_ROOT_CA);
    HTTPClient http;
    http.setTimeout(6000);

    String endpoint = String(SUPABASE_URL) + "/rest/v1/mesin_briket?id=eq.1";
    bool cloudReadSucceeded = false;

    if (http.begin(client, endpoint + "&select=count,cmd")) {
      http.addHeader("apikey", SUPABASE_ANON_KEY);

      int code = http.GET();
      if (code == 200) {
        cloudReadSucceeded = true;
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
          if (discardStartAfterReconnect) {
            Serial.println("[CMD] START lama diabaikan setelah koneksi Wi-Fi pulih.");
          } else {
            commandStart();
          }
        } else if (cmdVal == "STOP") {
          commandStop();
        } else if (cmdVal == "RESET_CNT") {
          commandResetCount();
        }
      } else {
        discardStartAfterReconnect = true;
        Serial.printf("[SB GET] HTTP %d -> %s\n", code, http.errorToString(code).c_str());
      }
      http.end();
    } else {
      discardStartAfterReconnect = true;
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
        if (cloudReadSucceeded) {
          discardStartAfterReconnect = false;
        }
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
  wifiSsid = prefs.getString("wifi_ssid", WIFI_SSID);
  wifiPassword = prefs.getString("wifi_pass", WIFI_PASS);

  setupWifiPortalRoutes();
  if (wifiSsid.length() == 0 || wifiSsid == "YOUR_WIFI_SSID") {
    startWifiPortal();
  } else {
    WiFi.mode(WIFI_STA);
    WiFi.begin(wifiSsid.c_str(), wifiPassword.c_str());
    Serial.println("[WIFI] Menghubungkan ke jaringan tersimpan...");
  }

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

  bool startPressed = digitalRead(PIN_BTN_START) == LOW;
  bool stopPressed = digitalRead(PIN_BTN_STOP) == LOW;
  if (!emergencyActive && !wifiPortalActive) {
    if (startPressed) {
      commandStart();
    } else if (stopPressed) {
      commandStop();
    }
  }

  if (!emergencyActive && stopPressed && !startPressed) {
    if (!stopButtonHoldStarted) {
      stopButtonPressedMs = now;
      stopButtonHoldStarted = true;
    }
    if (!stopButtonHoldTriggered && !wifiPortalActive && currentState == STATE_STOPPED &&
        now - stopButtonPressedMs >= WIFI_PORTAL_HOLD_MS) {
      startWifiPortal();
      stopButtonHoldTriggered = true;
    }
  } else {
    stopButtonHoldStarted = false;
    stopButtonHoldTriggered = false;
  }

  serviceWifiPortal();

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
