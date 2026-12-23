/*
 * =====================================================================
 * TERMOSTATO WiFi ESP8266 — Versione estesa
 * DHT22 + OLED 0.96" + Relè + 3 pulsanti + Web Server
 * WiFiManager + OTA + MQTT + Auth + LittleFS + RTC DS3231 + Log CSV
 * Deep Sleep + NTP + Schedulazione giorni/orari + Persistenza
 * =====================================================================
 * 
 * Pinout:
 *   D1 (GPIO5)  -> OLED SCL + DS3231 SCL
 *   D2 (GPIO4)  -> OLED SDA + DS3231 SDA
 *   D3 (GPIO0)  -> Pulsante +
 *   D4 (GPIO2)  -> Pulsante -
 *   D5 (GPIO14) -> Relè IN
 *   D6 (GPIO12) -> DHT22 DATA
 *   D7 (GPIO13) -> Pulsante SET
 *   D0 (GPIO16) -> RST  (OBBLIGATORIO per deep sleep)
 * 
 * Librerie richieste:
 *   - WiFiManager (tzapu)
 *   - ArduinoOTA (core ESP8266)
 *   - PubSubClient (Nick O'Leary)
 *   - RTClib (Adafruit) per DS3231
 *   - DHT sensor library (Adafruit)
 *   - Adafruit SSD1306 + GFX
 *   - ArduinoJson (Benoit Blanchon)
 *   - LittleFS (core ESP8266)
 */

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <WiFiManager.h>
#include <ArduinoOTA.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <RTClib.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <time.h>

// ========== CONFIGURAZIONE ==========
// WiFi: gestito da WiFiManager (nessuna credenziale hardcoded)
// Access Point di configurazione
const char* AP_NAME     = "Termostato-AP";
const char* AP_PASSWORD = "config1234";  // min 8 caratteri

// OTA
const char* OTA_HOSTNAME = "termostato";
const char* OTA_PASSWORD = "ota12345";

// MQTT
const char* MQTT_SERVER   = "192.168.1.100";  // IP del broker
const uint16_t MQTT_PORT  = 1883;
const char* MQTT_USER     = "";               // vuoto se nessuna auth
const char* MQTT_PASSWORD = "";
const char* MQTT_CLIENT_ID = "termostato-esp8266";
const char* MQTT_TOPIC_STATE   = "termostato/state";
const char* MQTT_TOPIC_SET     = "termostato/set";
const char* MQTT_TOPIC_SETPOINT = "termostato/setpoint";
const char* MQTT_TOPIC_MODE    = "termostato/mode";
const char* MQTT_TOPIC_POWER   = "termostato/power";

// Web auth
const char* WEB_USER = "admin";
const char* WEB_PASS = "admin123";

// Fuso orario
const char* TZ_STRING = "CET-1CEST,M3.5.0,M10.5.0/3";

// NTP
const char* NTP_SERVER1 = "pool.ntp.org";
const char* NTP_SERVER2 = "time.nist.gov";

// ========== PINOUT ==========
#define DHTPIN       12
#define DHTTYPE      DHT22
#define RELAY_PIN    14
#define BTN_SET      13
#define BTN_PLUS     0
#define BTN_MINUS    2
#define OLED_SDA     4
#define OLED_SCL     5

// ========== PARAMETRI ==========
#define RELAY_ACTIVE_LOW   false
#define HYSTERESIS         0.5f
#define SETPOINT_MIN       10.0f
#define SETPOINT_MAX       30.0f
#define SETPOINT_DEFAULT   20.0f

#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT 64
#define OLED_RESET    -1
#define OLED_ADDR     0x3C

const unsigned long SENSOR_INTERVAL    = 2000;
const unsigned long DISPLAY_INTERVAL   = 500;
const unsigned long DEBOUNCE_MS        = 200;
const unsigned long DISPLAY_TIMEOUT_MS = 30000;
const unsigned long DEEP_SLEEP_US      = 30ULL * 60ULL * 1000000ULL;
const unsigned long LOG_INTERVAL       = 60000;   // log ogni 60 s
const unsigned long MQTT_RECONNECT_MS  = 5000;

const uint16_t WEB_PORT = 80;

// ========== EEPROM ==========
#define EEPROM_MAGIC 0xABCF
#define EEPROM_SIZE  sizeof(Config)

// ========== SCHEDULAZIONE ==========
#define DAY_SUN  (1 << 0)
#define DAY_MON  (1 << 1)
#define DAY_TUE  (1 << 2)
#define DAY_WED  (1 << 3)
#define DAY_THU  (1 << 4)
#define DAY_FRI  (1 << 5)
#define DAY_SAT  (1 << 6)

#define DAY_WEEKDAY  (DAY_MON|DAY_TUE|DAY_WED|DAY_THU|DAY_FRI)
#define DAY_WEEKEND  (DAY_SAT|DAY_SUN)
#define DAY_ALL      (DAY_WEEKDAY|DAY_WEEKEND)

struct Schedule {
  uint8_t dayMask;
  uint8_t hour;
  uint8_t minute;
  float   setpoint;
};

const Schedule schedules[] = {
  { DAY_WEEKDAY,  6,  0, 20.0f },
  { DAY_WEEKDAY,  8,  0, 19.0f },
  { DAY_WEEKDAY, 17,  0, 21.0f },
  { DAY_WEEKDAY, 22, 30, 17.0f },
  { DAY_WEEKEND,  7, 30, 20.0f },
  { DAY_WEEKEND, 23, 30, 17.0f }
};
const int SCHEDULE_COUNT = sizeof(schedules) / sizeof(schedules[0]);

// ========== CONFIG PERSISTENTE ==========
struct Config {
  uint16_t magic;
  float    setpoint;
  bool     autoMode;
  bool     enabled;
};

// ========== OGGETTI ==========
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
DHT dht(DHTPIN, DHTTYPE);
ESP8266WebServer server(WEB_PORT);
WiFiClient espClient;
PubSubClient mqtt(espClient);
RTC_DS3231 rtc;
Config config;

// ========== STATO RUNTIME ==========
float temperature   = 0.0f;
float humidity      = 0.0f;
bool  relayOn       = false;
bool  sensorValid   = false;
bool  displayOn     = true;
bool  rtcValid      = false;
bool  ntpSynced     = false;

unsigned long lastSensorRead    = 0;
unsigned long lastDisplayUpdate = 0;
unsigned long lastActivity      = 0;
unsigned long lastBtnPress      = 0;
unsigned long lastLog           = 0;
unsigned long lastMqttReconnect = 0;

// =====================================================================
// EEPROM
// =====================================================================
void loadConfig() {
  EEPROM.begin(EEPROM_SIZE);
  EEPROM.get(0, config);
  if (config.magic != EEPROM_MAGIC) {
    config.magic    = EEPROM_MAGIC;
    config.setpoint = SETPOINT_DEFAULT;
    config.autoMode = true;
    config.enabled  = true;
    EEPROM.put(0, config);
    EEPROM.commit();
  }
  EEPROM.end();
}

void saveConfig() {
  EEPROM.begin(EEPROM_SIZE);
  EEPROM.put(0, config);
  EEPROM.commit();
  EEPROM.end();
}

// =====================================================================
// RTC DS3231
// =====================================================================
bool initRTC() {
  if (!rtc.begin()) {
    Serial.println(F("DS3231 non trovato"));
    return false;
  }
  if (rtc.lostPower()) {
    Serial.println(F("DS3231 perso alimentazione, impostare ora"));
    return false;
  }
  return true;
}

// Legge l'ora: preferisce RTC, fallback NTP
time_t getCurrentTime() {
  if (rtcValid) {
    DateTime now = rtc.now();
    return now.unixtime();
  }
  return time(nullptr);
}

void syncRTCFromNTP() {
  time_t now = time(nullptr);
  if (now > 24 * 3600 && rtcValid) {
    rtc.adjust(DateTime(now));
    Serial.println(F("RTC sincronizzato da NTP"));
  }
}

// =====================================================================
// RELÈ
// =====================================================================
void setRelay(bool on) {
  relayOn = on;
  if (RELAY_ACTIVE_LOW) {
    digitalWrite(RELAY_PIN, on ? LOW : HIGH);
  } else {
    digitalWrite(RELAY_PIN, on ? HIGH : LOW);
  }
}

// =====================================================================
// DHT22
// =====================================================================
void readSensor() {
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (isnan(t) || isnan(h)) {
    delay(100);
    t = dht.readTemperature();
    h = dht.readHumidity();
  }
  if (isnan(t) || isnan(h)) {
    sensorValid = false;
    return;
  }
  sensorValid = true;
  temperature = t;
  humidity    = h;
}

// =====================================================================
// TERMOSTATO
// =====================================================================
void updateThermostat() {
  if (!config.enabled) { setRelay(false); return; }
  if (!config.autoMode) { setRelay(false); return; }
  if (!sensorValid) { setRelay(false); return; }
  if (!relayOn && temperature < config.setpoint - HYSTERESIS) {
    setRelay(true);
  } else if (relayOn && temperature > config.setpoint + HYSTERESIS) {
    setRelay(false);
  }
}

// =====================================================================
// PULSANTI (Opzione A)
// =====================================================================
void handleButtons() {
  if (millis() - lastBtnPress < DEBOUNCE_MS) return;

  bool anyPressed = (digitalRead(BTN_SET)   == LOW) ||
                    (digitalRead(BTN_PLUS)  == LOW) ||
                    (digitalRead(BTN_MINUS) == LOW);
  if (!anyPressed) return;

  if (!displayOn) {
    displayOn_();
    lastActivity = millis();
    lastBtnPress = millis();
    return;
  }

  if (digitalRead(BTN_SET) == LOW) {
    if (!config.enabled) config.enabled = true;
    else config.autoMode = !config.autoMode;
    saveConfig();
    lastBtnPress = millis();
    lastActivity = millis();
    return;
  }
  if (digitalRead(BTN_PLUS) == LOW) {
    if (config.setpoint < SETPOINT_MAX) {
      config.setpoint += 0.5f;
      saveConfig();
    }
    lastBtnPress = millis();
    lastActivity = millis();
    return;
  }
  if (digitalRead(BTN_MINUS) == LOW) {
    if (config.setpoint > SETPOINT_MIN) {
      config.setpoint -= 0.5f;
      saveConfig();
    }
    lastBtnPress = millis();
    lastActivity = millis();
    return;
  }
}

// =====================================================================
// DISPLAY
// =====================================================================
void displayOn_() {
  if (!displayOn) {
    display.ssd1306_command(SSD1306_DISPLAYON);
    displayOn = true;
  }
}

void displayOff_() {
  if (displayOn) {
    display.ssd1306_command(SSD1306_DISPLAYOFF);
    displayOn = false;
  }
}

void updateDisplay() {
  if (!displayOn) return;

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  display.setTextSize(2);
  display.setCursor(0, 0);
  if (sensorValid) {
    display.print(temperature, 1);
    display.print("C");
    display.setTextSize(1);
    display.setCursor(86, 8);
    display.print(humidity, 0);
    display.print("%");
  } else {
    display.print("--.-C");
  }

  display.setTextSize(1);
  display.setCursor(0, 24);
  display.print("Set: ");
  display.print(config.setpoint, 1);
  display.print("C");
  display.setCursor(86, 24);
  if (!config.enabled) display.print("SPENTO");
  else display.print(config.autoMode ? "AUTO" : "OFF");

  display.setCursor(0, 38);
  display.print("Caldaia: ");
  display.print(relayOn ? "ON" : "OFF");

  display.setCursor(0, 54);
  time_t now = getCurrentTime();
  if (now > 24 * 3600) {
    struct tm* ti = localtime(&now);
    if (ti) {
      const char* giorni[] = {"Dom","Lun","Mar","Mer","Gio","Ven","Sab"};
      display.print(giorni[ti->tm_wday]);
      display.print(' ');
      char buf[8];
      snprintf(buf, sizeof(buf), "%02d:%02d", ti->tm_hour, ti->tm_min);
      display.print(buf);
    }
  }
  display.display();
}

// =====================================================================
// NTP
// =====================================================================
bool syncNTP() {
  configTime(0, 0, NTP_SERVER1, NTP_SERVER2);
  setenv("TZ", TZ_STRING, 1);
  tzset();

  time_t now = time(nullptr);
  int retry = 0;
  while (now < 24 * 3600 && retry < 20) {
    delay(500);
    now = time(nullptr);
    retry++;
  }
  ntpSynced = (now >= 24 * 3600);
  if (ntpSynced) syncRTCFromNTP();
  return ntpSynced;
}

// =====================================================================
// SCHEDULAZIONE
// =====================================================================
void checkSchedule() {
  time_t now = getCurrentTime();
  if (now < 24 * 3600) return;

  struct tm* ti = localtime(&now);
  if (!ti) return;

  uint8_t todayBit = 1 << ti->tm_wday;
  int currentMinutes = ti->tm_hour * 60 + ti->tm_min;
  float newSetpoint = config.setpoint;
  bool found = false;

  int bestToday = -1;
  for (int i = 0; i < SCHEDULE_COUNT; i++) {
    if ((schedules[i].dayMask & todayBit) == 0) continue;
    int sm = schedules[i].hour * 60 + schedules[i].minute;
    if (sm <= currentMinutes) {
      if (bestToday < 0 ||
          sm > (schedules[bestToday].hour * 60 + schedules[bestToday].minute)) {
        bestToday = i;
      }
    }
  }

  if (bestToday >= 0) {
    newSetpoint = schedules[bestToday].setpoint;
    found = true;
  } else {
    int yday = (ti->tm_wday + 6) % 7;
    uint8_t yBit = 1 << yday;
    int bestY = -1;
    for (int i = 0; i < SCHEDULE_COUNT; i++) {
      if ((schedules[i].dayMask & yBit) == 0) continue;
      int sm = schedules[i].hour * 60 + schedules[i].minute;
      if (bestY < 0 ||
          sm > (schedules[bestY].hour * 60 + schedules[bestY].minute)) {
        bestY = i;
      }
    }
    if (bestY >= 0) {
      newSetpoint = schedules[bestY].setpoint;
      found = true;
    }
  }

  if (!found) return;
  if (newSetpoint != config.setpoint) {
    config.setpoint = newSetpoint;
    saveConfig();
  }
}

// =====================================================================
// LITTLEFS — LOG CSV
// =====================================================================
void initLittleFS() {
  if (!LittleFS.begin()) {
    Serial.println(F("LittleFS mount fallito"));
    return;
  }
  Serial.println(F("LittleFS OK"));
}

void appendLog() {
  if (!sensorValid) return;
  time_t now = getCurrentTime();
  if (now < 24 * 3600) return;

  File f = LittleFS.open("/log.csv", "a");
  if (!f) return;

  if (f.size() == 0) {
    f.println(F("timestamp,temperature,humidity,setpoint,relay"));
  }
  f.print(now);
  f.print(',');
  f.print(temperature, 1);
  f.print(',');
  f.print(humidity, 0);
  f.print(',');
  f.print(config.setpoint, 1);
  f.print(',');
  f.println(relayOn ? 1 : 0);
  f.close();
}

// =====================================================================
// MQTT
// =====================================================================
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String msg;
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];

  if (String(topic) == MQTT_TOPIC_SET) {
    float val = msg.toFloat();
    if (val >= SETPOINT_MIN && val <= SETPOINT_MAX) {
      config.setpoint = val;
      saveConfig();
    }
  } else if (String(topic) == MQTT_TOPIC_MODE) {
    config.autoMode = (msg == "ON" || msg == "AUTO");
    saveConfig();
  } else if (String(topic) == MQTT_TOPIC_POWER) {
    config.enabled = (msg == "ON");
    saveConfig();
  }
}

void mqttReconnect() {
  if (mqtt.connected()) return;
  if (millis() - lastMqttReconnect < MQTT_RECONNECT_MS) return;
  lastMqttReconnect = millis();

  Serial.print(F("MQTT connect..."));
  bool ok;
  if (strlen(MQTT_USER) > 0) {
    ok = mqtt.connect(MQTT_CLIENT_ID, MQTT_USER, MQTT_PASSWORD);
  } else {
    ok = mqtt.connect(MQTT_CLIENT_ID);
  }

  if (ok) {
    Serial.println(F(" OK"));
    mqtt.subscribe(MQTT_TOPIC_SET);
    mqtt.subscribe(MQTT_TOPIC_MODE);
    mqtt.subscribe(MQTT_TOPIC_POWER);
    mqtt.publish(MQTT_TOPIC_STATE, "online");
  } else {
    Serial.print(F(" fail rc="));
    Serial.println(mqtt.state());
  }
}

void mqttPublishState() {
  if (!mqtt.connected()) return;

  StaticJsonDocument<256> doc;
  doc["temperature"] = temperature;
  doc["humidity"]    = humidity;
  doc["setpoint"]    = config.setpoint;
  doc["relay"]       = relayOn;
  doc["autoMode"]    = config.autoMode;
  doc["enabled"]     = config.enabled;
  doc["sensorValid"] = sensorValid;

  char buf[256];
  serializeJson(doc, buf);
  mqtt.publish(MQTT_TOPIC_STATE, buf);
}

// =====================================================================
// WEB SERVER (con autenticazione)
// =====================================================================
bool checkAuth() {
  if (!server.authenticate(WEB_USER, WEB_PASS)) {
    server.requestAuthentication();
    return false;
  }
  return true;
}

void handleRoot() {
  if (!checkAuth()) return;

  String html = F("<!DOCTYPE html><html><head><meta charset='UTF-8'>"
                  "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                  "<title>Termostato</title><style>"
                  "body{font-family:sans-serif;text-align:center;padding:20px;background:#f0f0f0}"
                  ".card{background:#fff;border-radius:12px;padding:20px;margin:10px auto;"
                  "max-width:400px;box-shadow:0 2px 8px rgba(0,0,0,.1)}"
                  ".temp{font-size:48px;font-weight:bold;color:#333}"
                  ".label{color:#666;font-size:14px}"
                  ".btn{display:inline-block;padding:12px 24px;margin:5px;border:none;"
                  "border-radius:8px;font-size:16px;cursor:pointer;text-decoration:none}"
                  ".btn-on{background:#4CAF50;color:#fff}"
                  ".btn-off{background:#f44336;color:#fff}"
                  ".btn-mode{background:#2196F3;color:#fff}"
                  "</style></head><body>");

  html += F("<div class='card'><div class='label'>Temperatura</div><div class='temp'>");
  html += String(temperature, 1);
  html += F("&deg;C</div><div class='label'>Umidit&agrave;: ");
  html += String(humidity, 0);
  html += F("%</div></div>");

  html += F("<div class='card'><div class='label'>Setpoint</div><div class='temp'>");
  html += String(config.setpoint, 1);
  html += F("&deg;C</div><div class='label'>Caldaia: ");
  html += relayOn ? F("ACCESA") : F("SPENTA");
  html += F("</div><div class='label'>Modalit&agrave;: ");
  if (!config.enabled) html += F("SPENTO");
  else html += config.autoMode ? F("AUTO") : F("OFF");
  html += F("</div><div class='label'>RTC: ");
  html += rtcValid ? F("OK") : F("assente");
  html += F(" | NTP: ");
  html += ntpSynced ? F("OK") : F("no");
  html += F("</div></div>");

  html += F("<div class='card'>");
  html += F("<a href='/set?val=");
  html += String(config.setpoint - 0.5f, 1);
  html += F("' class='btn btn-off'>&minus;</a>");
  html += F("<a href='/set?val=");
  html += String(config.setpoint + 0.5f, 1);
  html += F("' class='btn btn-on'>+</a><br>");

  if (config.enabled) {
    html += F("<a href='/mode' class='btn btn-mode'>");
    html += config.autoMode ? F("Spegni AUTO (OFF)") : F("Accendi AUTO");
    html += F("</a>");
  }

  html += F("<a href='/power' class='btn' style='background:");
  html += config.enabled ? F("#f44336") : F("#4CAF50");
  html += F("'>");
  html += config.enabled ? F("Spegni termostato") : F("Accendi termostato");
  html += F("</a>");

  html += F("<br><a href='/log' class='btn btn-mode'>Scarica log CSV</a>");
  html += F("</div></body></html>");

  server.send(200, "text/html", html);
  lastActivity = millis();
}

void handleSet() {
  if (!checkAuth()) return;
  if (server.hasArg("val")) {
    float val = server.arg("val").toFloat();
    if (val >= SETPOINT_MIN && val <= SETPOINT_MAX) {
      config.setpoint = val;
      saveConfig();
    }
  }
  lastActivity = millis();
  server.sendHeader("Location", "/");
  server.send(302, "text/plain", "");
}

void handleMode() {
  if (!checkAuth()) return;
  config.autoMode = !config.autoMode;
  saveConfig();
  lastActivity = millis();
  server.sendHeader("Location", "/");
  server.send(302, "text/plain", "");
}

void handlePower() {
  if (!checkAuth()) return;
  config.enabled = !config.enabled;
  saveConfig();
  lastActivity = millis();
  server.sendHeader("Location", "/");
  server.send(302, "text/plain", "");
}

void handleLog() {
  if (!checkAuth()) return;
  if (!LittleFS.exists("/log.csv")) {
    server.send(404, "text/plain", "Log non trovato");
    return;
  }
  File f = LittleFS.open("/log.csv", "r");
  server.streamFile(f, "text/csv");
  f.close();
  lastActivity = millis();
}

// =====================================================================
// SLEEP
// =====================================================================
void goToDeepSleep() {
  displayOff_();
  setRelay(false);
  if (mqtt.connected()) {
    mqtt.publish(MQTT_TOPIC_STATE, "offline");
    mqtt.disconnect();
  }
  Serial.println(F("Deep sleep 30 min..."));
  Serial.flush();
  ESP.deepSleep(DEEP_SLEEP_US, WAKE_RF_DEFAULT);
}

// =====================================================================
// SETUP
// =====================================================================
void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.println(F("\n=== Termostato avvio ==="));

  pinMode(RELAY_PIN, OUTPUT);
  setRelay(false);
  pinMode(BTN_SET,   INPUT_PULLUP);
  pinMode(BTN_PLUS,  INPUT_PULLUP);
  pinMode(BTN_MINUS, INPUT_PULLUP);

  Wire.begin(OLED_SDA, OLED_SCL);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println(F("OLED non trovato"));
  }
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(F("Avvio..."));
  display.display();

  dht.begin();
  loadConfig();
  initLittleFS();

  rtcValid = initRTC();
  if (!rtcValid) {
    Serial.println(F("RTC non disponibile, uso NTP"));
  }

  // WiFiManager
  WiFiManager wm;
  wm.setConfigPortalTimeout(180);
  wm.setConnectTimeout(30);
  bool wifiOk = wm.autoConnect(AP_NAME, AP_PASSWORD);

  if (wifiOk) {
    Serial.print(F("WiFi OK, IP: "));
    Serial.println(WiFi.localIP());
    syncNTP();
    checkSchedule();
  } else {
    Serial.println(F("WiFi fallito, modalità locale"));
  }

  // OTA
  ArduinoOTA.setHostname(OTA_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() { Serial.println(F("OTA start")); });
  ArduinoOTA.onEnd([]() { Serial.println(F("OTA end")); });
  ArduinoOTA.onError([](ota_error_t e) {
    Serial.printf("OTA error[%u]\n", e);
  });
  ArduinoOTA.begin();

  // MQTT
  mqtt.setServer(MQTT_SERVER, MQTT_PORT);
  mqtt.setCallback(mqttCallback);
  mqtt.setBufferSize(512);

  // Web server
  server.on("/",      handleRoot);
  server.on("/set",   handleSet);
  server.on("/mode",  handleMode);
  server.on("/power", handlePower);
  server.on("/log",   handleLog);
  server.begin();

  readSensor();
  updateThermostat();

  lastActivity      = millis();
  lastSensorRead    = millis();
  lastDisplayUpdate = millis();
  lastLog           = millis();
}

// =====================================================================
// LOOP
// =====================================================================
void loop() {
  server.handleClient();
  ArduinoOTA.handle();
  handleButtons();

  if (WiFi.status() == WL_CONNECTED) {
    mqttReconnect();
    mqtt.loop();
  }

  unsigned long now = millis();

  if (now - lastSensorRead >= SENSOR_INTERVAL) {
    lastSensorRead = now;
    readSensor();
    updateThermostat();
    if (relayOn) lastActivity = now;
    mqttPublishState();
  }

  if (now - lastDisplayUpdate >= DISPLAY_INTERVAL) {
    lastDisplayUpdate = now;
    updateDisplay();
  }

  if (now - lastLog >= LOG_INTERVAL) {
    lastLog = now;
    appendLog();
  }

  if (displayOn && (now - lastActivity >= DISPLAY_TIMEOUT_MS) && !relayOn) {
    displayOff_();
  }

  if (config.enabled && !displayOn && !relayOn &&
      WiFi.status() == WL_CONNECTED &&
      (now - lastActivity >= DISPLAY_TIMEOUT_MS + 5000)) {
    goToDeepSleep();
  }
}
