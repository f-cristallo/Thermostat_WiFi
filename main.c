/*
 * =====================================================================
 * TERMOSTATO WiFi ESP8266
 * DHT22 + OLED 0.96" + Relè + 3 pulsanti + Web Server
 * Deep Sleep + NTP + Schedulazione oraria + Persistenza EEPROM
 * =====================================================================
 * 
 * Pinout:
 *   D1 (GPIO5)  -> OLED SCL
 *   D2 (GPIO4)  -> OLED SDA
 *   D3 (GPIO0)  -> Pulsante +
 *   D4 (GPIO2)  -> Pulsante -
 *   D5 (GPIO14) -> Relè IN
 *   D6 (GPIO12) -> DHT22 DATA
 *   D7 (GPIO13) -> Pulsante SET
 *   D0 (GPIO16) -> RST  (OBBLIGATORIO per deep sleep)
 * 
 * Librerie richieste:
 *   - DHT sensor library (Adafruit)
 *   - Adafruit SSD1306
 *   - Adafruit GFX Library
 *   - ESP8266WiFi, ESP8266WebServer (incluse nel core)
 *   - EEPROM (inclusa nel core)
 */

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <EEPROM.h>
#include <time.h>

// ========== CONFIGURAZIONE UTENTE ==========
const char* WIFI_SSID     = "TUA_RETE";
const char* WIFI_PASSWORD = "TUA_PASSWORD";

// Fuso orario: CET/CEST (Europa centrale)
// Per altri fusi modificare questa stringa (formato POSIX TZ)
const char* TZ_STRING = "CET-1CEST,M3.5.0,M10.5.0/3";

// Server NTP
const char* NTP_SERVER1 = "pool.ntp.org";
const char* NTP_SERVER2 = "time.nist.gov";

// ========== PINOUT ==========
#define DHTPIN       12      // D6 = GPIO12
#define DHTTYPE      DHT22
#define RELAY_PIN    14      // D5 = GPIO14
#define BTN_SET      13      // D7 = GPIO13
#define BTN_PLUS     0       // D3 = GPIO0
#define BTN_MINUS    2       // D4 = GPIO2
#define OLED_SDA     4       // D2 = GPIO4
#define OLED_SCL     5       // D1 = GPIO5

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

// Timing
const unsigned long SENSOR_INTERVAL    = 2000;   // 2 s
const unsigned long DISPLAY_INTERVAL   = 500;    // 0.5 s
const unsigned long DEBOUNCE_MS        = 200;    // 200 ms
const unsigned long DISPLAY_TIMEOUT_MS = 30000;  // 30 s -> spegne display
const unsigned long DEEP_SLEEP_US      = 30ULL * 60ULL * 1000000ULL; // 30 min

// Web server
const uint16_t WEB_PORT = 80;

// EEPROM
#define EEPROM_MAGIC 0xABCD
#define EEPROM_SIZE  sizeof(Config)

// ========== SCHEDULAZIONE ORARIA ==========
struct Schedule {
  uint8_t hour;
  uint8_t minute;
  float setpoint;
};

// Tabella di schedulazione (modificare a piacere)
// Ogni voce si applica dall'ora/minuto indicati fino alla voce successiva
const Schedule schedules[] = {
  {  6,  0, 20.0f },   // dalle 06:00 -> 20°C
  {  8,  0, 19.0f },   // dalle 08:00 -> 19°C
  { 17,  0, 21.0f },   // dalle 17:00 -> 21°C
  { 22, 30, 17.0f }    // dalle 22:30 -> 17°C (notte)
};
const int SCHEDULE_COUNT = sizeof(schedules) / sizeof(schedules[0]);

// ========== STRUTTURA PERSISTENTE ==========
struct Config {
  uint16_t magic;
  float    setpoint;
  bool     autoMode;
};

// ========== OGGETTI GLOBALI ==========
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
DHT dht(DHTPIN, DHTTYPE);
ESP8266WebServer server(WEB_PORT);

Config config;

// Stato runtime
float temperature   = 0.0f;
float humidity      = 0.0f;
bool  relayOn       = false;
bool  sensorValid   = false;
bool  displayOn     = true;

// Timing
unsigned long lastSensorRead    = 0;
unsigned long lastDisplayUpdate = 0;
unsigned long lastActivity      = 0;
unsigned long lastBtnPress      = 0;

// Flag per capire se siamo al primo avvio dopo deep sleep
bool firstBoot = true;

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
// SENSORE DHT22
// =====================================================================
void readSensor() {
  float t = dht.readTemperature();
  float h = dht.readHumidity();

  // DHT22 a volte restituisce NaN: riprova una volta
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
// CONTROLLO TERMOSTATO
// =====================================================================
void updateThermostat() {
  if (!config.autoMode) {
    setRelay(false);
    return;
  }
  if (!sensorValid) {
    // Sensore guasto -> spegni per sicurezza
    setRelay(false);
    return;
  }

  if (!relayOn && temperature < config.setpoint - HYSTERESIS) {
    setRelay(true);
  } else if (relayOn && temperature > config.setpoint + HYSTERESIS) {
    setRelay(false);
  }
}

// =====================================================================
// PULSANTI
// =====================================================================
void handleButtons() {
  if (millis() - lastBtnPress < DEBOUNCE_MS) return;

  if (digitalRead(BTN_SET) == LOW) {
    config.autoMode = !config.autoMode;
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
// DISPLAY OLED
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

  // Riga 1: temperatura + umidità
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

  // Riga 2: setpoint + modalità
  display.setTextSize(1);
  display.setCursor(0, 24);
  display.print("Set: ");
  display.print(config.setpoint, 1);
  display.print("C");
  display.setCursor(86, 24);
  display.print(config.autoMode ? "AUTO" : "OFF");

  // Riga 3: stato caldaia
  display.setCursor(0, 38);
  display.print("Caldaia: ");
  display.print(relayOn ? "ON" : "OFF");

  // Riga 4: ora + stato WiFi
  display.setCursor(0, 54);
  time_t now = time(nullptr);
  if (now > 24 * 3600) {
    struct tm* ti = localtime(&now);
    if (ti) {
      char buf[8];
      snprintf(buf, sizeof(buf), "%02d:%02d", ti->tm_hour, ti->tm_min);
      display.print(buf);
      display.print("  ");
    }
  }
  if (WiFi.status() == WL_CONNECTED) {
    display.print(WiFi.localIP().toString());
  } else {
    display.print("WiFi OFF");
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
  return now >= 24 * 3600;
}

// =====================================================================
// SCHEDULAZIONE ORARIA
// =====================================================================
void checkSchedule() {
  time_t now = time(nullptr);
  if (now < 24 * 3600) return;  // orario non valido

  struct tm* ti = localtime(&now);
  if (!ti) return;

  int currentMinutes = ti->tm_hour * 60 + ti->tm_min;
  float newSetpoint = config.setpoint;
  bool found = false;

  for (int i = 0; i < SCHEDULE_COUNT; i++) {
    int schedMinutes = schedules[i].hour * 60 + schedules[i].minute;
    if (currentMinutes >= schedMinutes) {
      newSetpoint = schedules[i].setpoint;
      found = true;
    }
  }
  // Se prima della prima voce: usa l'ultima voce (giorno precedente)
  if (!found && SCHEDULE_COUNT > 0) {
    newSetpoint = schedules[SCHEDULE_COUNT - 1].setpoint;
  }

  if (newSetpoint != config.setpoint) {
    config.setpoint = newSetpoint;
    saveConfig();
  }
}

// =====================================================================
// WEB SERVER
// =====================================================================
void handleRoot() {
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
  html += config.autoMode ? F("AUTO") : F("OFF");
  html += F("</div></div>");

  html += F("<div class='card'>");
  html += F("<a href='/set?val=");
  html += String(config.setpoint - 0.5f, 1);
  html += F("' class='btn btn-off'>&minus;</a>");
  html += F("<a href='/set?val=");
  html += String(config.setpoint + 0.5f, 1);
  html += F("' class='btn btn-on'>+</a><br>");
  html += F("<a href='/mode' class='btn btn-mode'>");
  html += config.autoMode ? F("Spegni (OFF)") : F("Accendi (AUTO)");
  html += F("</a></div></body></html>");

  server.send(200, "text/html", html);
  lastActivity = millis();
}

void handleSet() {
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
  config.autoMode = !config.autoMode;
  saveConfig();
  lastActivity = millis();
  server.sendHeader("Location", "/");
  server.send(302, "text/plain", "");
}

// =====================================================================
// SLEEP
// =====================================================================
void goToDeepSleep() {
  displayOff_();
  setRelay(false);  // sicurezza: caldaia spenta durante sleep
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

  // Pin
  pinMode(RELAY_PIN, OUTPUT);
  setRelay(false);
  pinMode(BTN_SET,   INPUT_PULLUP);
  pinMode(BTN_PLUS,  INPUT_PULLUP);
  pinMode(BTN_MINUS, INPUT_PULLUP);

  // OLED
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

  // DHT
  dht.begin();

  // Config da EEPROM
  loadConfig();

  // WiFi
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print(F("WiFi"));
  unsigned long wifiStart = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 15000) {
    delay(500);
    Serial.print('.');
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print(F(" IP: "));
    Serial.println(WiFi.localIP());
    syncNTP();
    checkSchedule();
  } else {
    Serial.println(F(" WiFi non connesso"));
  }

  // Web server
  server.on("/",     handleRoot);
  server.on("/set",  handleSet);
  server.on("/mode", handleMode);
  server.begin();

  // Prima lettura
  readSensor();
  updateThermostat();

  lastActivity    = millis();
  lastSensorRead  = millis();
  lastDisplayUpdate = millis();

  firstBoot = false;
}

// =====================================================================
// LOOP
// =====================================================================
void loop() {
  server.handleClient();
  handleButtons();

  unsigned long now = millis();

  // Lettura sensore
  if (now - lastSensorRead >= SENSOR_INTERVAL) {
    lastSensorRead = now;
    readSensor();
    updateThermostat();
    // Se cambia lo stato relè, consideralo attività
    if (relayOn) lastActivity = now;
  }

  // Aggiornamento display
  if (now - lastDisplayUpdate >= DISPLAY_INTERVAL) {
    lastDisplayUpdate = now;
    updateDisplay();
  }

  // Spegni display dopo inattività
  if (displayOn && (now - lastActivity >= DISPLAY_TIMEOUT_MS) && !relayOn) {
    displayOff_();
  }

  // Riaccendi display su qualsiasi pulsante (gestito in handleButtons)
  if (displayOn == false && (millis() - lastActivity < 1000)) {
    displayOn_();
  }

  // Deep sleep: solo se nessuna attività, caldaia spenta, display già spento
  if (!displayOn && !relayOn && WiFi.status() == WL_CONNECTED
      && (now - lastActivity >= DISPLAY_TIMEOUT_MS + 5000)) {
    goToDeepSleep();
  }
}