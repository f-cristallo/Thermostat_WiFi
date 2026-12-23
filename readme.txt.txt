PARTE 2 — Manuale d'uso
1. Panoramica
Termostato WiFi per caldaia con:

Controllo locale: 3 pulsanti + display OLED

Controllo remoto: web browser (autenticato) + MQTT (Home Assistant/Domoticz)

Programmazione settimanale: fasce orarie per giorni della settimana

Risparmio energetico: deep sleep 30 min con risveglio automatico

Log storico: CSV scaricabile dal web

Aggiornamenti: OTA via WiFi

Configurazione WiFi: captive portal senza ricompilare

2. Primo avvio
Flasha il codice via USB (Arduino IDE, board NodeMCU 1.0).

Al primo avvio, se non ci sono credenziali WiFi salvate, l'ESP crea l'access point Termostato-AP con password config1234.

Connettiti con smartphone/PC a Termostato-AP.

Apri il browser su 192.168.4.1 (captive portal).

Seleziona la tua rete, inserisci la password, salva.

L'ESP si riconnette e mostra l'IP sul display (via Serial).

Accedi al web server: http://<IP> con utente admin e password admin123.

3. Display OLED
text
┌─────────────────────────────┐
│ 21.5C              48%      │  Temperatura + Umidità
│ Set: 20.0C         AUTO     │  Setpoint + Modalità
│ Caldaia: ON                 │  Stato relè
│ Lun 14:32                   │  Giorno + Ora
└─────────────────────────────┘
--.-C se il sensore non risponde

SPENTO se enabled = false

Dopo 30 s di inattività (caldaia spenta) il display si spegne

4. Pulsanti fisici
Pulsante	Display acceso	Display spento
SET	Se spento → riattiva; se attivo → AUTO↔OFF	Solo sveglia display
+	Setpoint +0.5°C	Solo sveglia display
−	Setpoint −0.5°C	Solo sveglia display
5. Pagina web
Accessibile su http://<IP> (autenticazione Basic: admin / admin123).

Contenuto:

Temperatura, umidità, setpoint, stato caldaia, modalità

Stato RTC e NTP

Pulsanti − / + per setpoint

Pulsante AUTO/OFF

Pulsante Spegni/Accendi termostato

Link Scarica log CSV

Endpoint:

Endpoint	Descrizione
/	Pagina di controllo
/set?val=21.5	Imposta setpoint (10–30°C)
/mode	Toggle AUTO ↔ OFF
/power	Toggle termostato attivo/spento
/log	Scarica /log.csv
6. MQTT (Home Assistant / Domoticz)
Topic in sottoscrizione (per controllare il termostato):

Topic	Payload	Azione
termostato/set	21.5	Imposta setpoint
termostato/mode	ON / OFF	AUTO / OFF
termostato/power	ON / OFF	Termostato attivo/spento
Topic in pubblicazione (stato):

Topic	Payload
termostato/state	JSON: {"temperature":21.5,"humidity":48,"setpoint":20,"relay":true,"autoMode":true,"enabled":true,"sensorValid":true}
Configurazione: modifica MQTT_SERVER con l'IP del tuo broker. Se il broker richiede autenticazione, compila MQTT_USER e MQTT_PASSWORD.

7. OTA (aggiornamento firmware)
In Arduino IDE, seleziona la porta termostato (IP) (appare dopo che l'ESP è connesso).

Password OTA: ota12345.

Carica il nuovo sketch normalmente.

8. Schedulazione oraria
Modifica l'array schedules[] nel codice. Ogni voce ha:

dayMask: giorni attivi (DAY_WEEKDAY, DAY_WEEKEND, DAY_ALL, o singolo giorno)

hour, minute: inizio fascia

setpoint: temperatura

Regole: la voce si applica dall'ora indicata fino alla voce successiva dello stesso giorno. Se oggi non ci sono voci prima dell'ora corrente, eredita l'ultima voce del giorno precedente.

9. Deep sleep
Condizioni per entrare in sleep (30 min):

enabled = true

Caldaia spenta

Display spento

WiFi connesso

Inattività ≥ 35 s

Se la caldaia è accesa, il deep sleep non parte (controllo continuo).
Se enabled = false, il deep sleep non parte (riattivabile da web/MQTT).

10. Log CSV
Ogni 60 secondi viene appeso un record a /log.csv in LittleFS:

text
timestamp,temperature,humidity,setpoint,relay
1700000000,21.5,48,20.0,1
Scaricabile dal web (/log) o via MQTT (non incluso). Il file cresce fino a esaurimento spazio Flash: cancellalo periodicamente o aggiungi una rotazione.

11. Risoluzione problemi
Sintomo	Causa	Soluzione
AP Termostato-AP non appare	WiFiManager non parte	Verifica wm.autoConnect() in setup
Web 401 Unauthorized	Credenziali errate	admin / admin123
MQTT non connette	IP broker errato	Modifica MQTT_SERVER
OTA non appare in IDE	Hostname/password errati	termostato / ota12345
Log vuoto	LittleFS non montato	Verifica LittleFS.begin()
RTC assente	DS3231 non collegato	I2C su D1/D2, indirizzo 0x68
Crash per memoria	Troppe librerie attive	Disattiva log CSV o MQTT TLS


PARTE 3 — Manuale tecnico
1. Architettura
Superloop cooperativo con task non bloccanti basati su millis(). Il deep sleep resetta il ciclo: setup() viene rieseguito a ogni risveglio.

Flusso di setup
text
setup()
  ├─ pinMode / setRelay(false)
  ├─ Wire.begin + display.begin
  ├─ dht.begin
  ├─ loadConfig()          [EEPROM]
  ├─ initLittleFS()        [LittleFS]
  ├─ initRTC()             [DS3231]
  ├─ WiFiManager.autoConnect()  [captive portal]
  ├─ syncNTP() + syncRTCFromNTP()
  ├─ checkSchedule()
  ├─ ArduinoOTA.begin()
  ├─ mqtt.setServer/setCallback
  ├─ server.on(...) + server.begin()
  ├─ readSensor()
  └─ updateThermostat()
Flusso di loop
text
loop()
  ├─ server.handleClient()      [web]
  ├─ ArduinoOTA.handle()        [OTA]
  ├─ handleButtons()            [pulsanti]
  ├─ mqttReconnect() + mqtt.loop()  [MQTT]
  ├─ ogni 2 s: readSensor + updateThermostat + mqttPublishState
  ├─ ogni 0.5 s: updateDisplay
  ├─ ogni 60 s: appendLog
  ├─ se inattivo 30 s + caldaia spenta: displayOff
  └─ se inattivo 35 s + condizioni: goToDeepSleep
2. Descrizione funzioni
loadConfig() / saveConfig()
EEPROM con flag magic = 0xABCF. loadConfig inizializza ai default se magic non corrisponde. saveConfig scrive Config (setpoint, autoMode, enabled).

initRTC() / getCurrentTime() / syncRTCFromNTP()
DS3231 su I2C. initRTC verifica presenza e lostPower(). getCurrentTime preferisce RTC, fallback time(nullptr). syncRTCFromNTP allinea RTC all'ora NTP dopo sync riuscito.

setRelay(bool)
Comanda il pin relè rispettando RELAY_ACTIVE_LOW. Aggiorna relayOn.

readSensor()
DHT22 con retry singolo su NaN. Se fallisce, sensorValid = false.

updateThermostat()
Priorità: !enabled → !autoMode → !sensorValid → isteresi ±0.5°C.

handleButtons()
Debounce 200 ms. Opzione A: se !displayOn, prima pressione solo displayOn_(). Altrimenti esegue azione.

displayOn_() / displayOff_()
Comandi SSD1306_DISPLAYON / SSD1306_DISPLAYOFF via ssd1306_command().

syncNTP()
configTime() asincrono + polling time(nullptr) (max 20×500 ms). Imposta TZ con setenv + tzset. Restituisce ntpSynced.

checkSchedule()
Usa getCurrentTime() (RTC o NTP). Cerca ultima voce attiva oggi; se assente, eredita dal giorno precedente. Aggiorna config.setpoint e salva.

initLittleFS() / appendLog()
LittleFS.begin() monta il filesystem. appendLog apre /log.csv in append, scrive header se vuoto, poi record timestamp,temp,hum,setpoint,relay.

mqttCallback() / mqttReconnect() / mqttPublishState()
mqttCallback gestisce messaggi in arrivo su /set, /mode, /power. mqttReconnect tenta connessione ogni 5 s, sottoscrive i topic di controllo. mqttPublishState serializza JSON con StaticJsonDocument<256> e pubblica su /state.

checkAuth() / handler web
server.authenticate(WEB_USER, WEB_PASS) protegge tutte le route. handleRoot genera HTML; handleSet/Mode/Power eseguono azioni e redirect 302; handleLog invia il CSV con streamFile.

goToDeepSleep()
Spegne display e relè, pubblica offline su MQTT, poi ESP.deepSleep(30 min, WAKE_RF_DEFAULT).

3. API e librerie
Core ESP8266
API	Uso
WiFi.mode/begin/status/localIP	Gestione WiFi
ESP.deepSleep(us, mode)	Deep sleep
configTime/setenv/tzset/time/localtime	NTP e fuso
millis()/delay()/pinMode/digitalRead/digitalWrite	Arduino core
isnan()	Validazione DHT
WiFiManager
API	Uso
WiFiManager wm	Oggetto
wm.setConfigPortalTimeout(180)	Timeout portal 180 s
wm.setConnectTimeout(30)	Timeout connessione 30 s
wm.autoConnect(AP, pwd)	Connessione o AP captive
ArduinoOTA
API	Uso
ArduinoOTA.setHostname/setPassword	Config
ArduinoOTA.onStart/onEnd/onError	Callback
ArduinoOTA.begin()	Avvio
ArduinoOTA.handle()	Da chiamare nel loop
PubSubClient
API	Uso
mqtt.setServer(ip, port)	Broker
mqtt.setCallback(fn)	Callback messaggi
mqtt.setBufferSize(512)	Buffer payload
mqtt.connect(id, user, pwd)	Connessione
mqtt.subscribe(topic)	Sottoscrizione
mqtt.publish(topic, payload)	Pubblicazione
mqtt.loop()	Processa messaggi
mqtt.connected() / mqtt.state()	Stato
RTClib (DS3231)
API	Uso
rtc.begin()	Inizializzazione
rtc.lostPower()	Verifica perdita alimentazione
rtc.now()	DateTime corrente
rtc.adjust(DateTime)	Imposta ora
LittleFS
API	Uso
LittleFS.begin()	Mount
LittleFS.open(path, mode)	Apre file
File.println/print	Scrittura
File.size()	Dimensione
server.streamFile(f, mime)	Invio HTTP
ArduinoJson
API	Uso
StaticJsonDocument<256>	Documento fisso
doc["key"] = value	Scrittura
serializeJson(doc, buf)	Serializzazione
Web server
API	Uso
server.on(path, handler)	Route
server.begin/handleClient	Ciclo
server.authenticate(user, pwd)	Basic auth
server.requestAuthentication()	Invia 401
server.hasArg/arg	Parametri
server.send/sendHeader	Risposta
server.streamFile	File
OLED / DHT
API	Uso
display.begin/clearDisplay/display	OLED
display.setTextSize/Color/Cursor/print	Testo
display.ssd1306_command	Sleep/wake
dht.begin/readTemperature/readHumidity	DHT22
4. Gestione tempo e overflow
Pattern millis() - last >= INTERVAL (sottrazione unsigned) in tutti i timer. Sicuro al wrap (≈49,7 giorni). millis() si azzera al deep sleep, ma i last* sono reinizializzati in setup().

5. Gestione energia
Stato	Consumo
Attivo, WiFi + display	~70–80 mA (picchi 300 mA TX)
Attivo, display OFF	~30 mA
Deep sleep	~20 µA
Deep sleep condizionato a enabled && !relayOn && !displayOn && WiFi && inattività ≥35 s.

6. Sicurezza
Meccanismo	Implementazione
Web auth	Basic (admin/admin123)
OTA auth	Password (ota12345)
AP config	Password (config1234)
Sensore guasto	isnan() → relè OFF
EEPROM vergine	Flag magic
Relè in sleep	setRelay(false) prima di sleep
Timeout WiFi	WiFiManager 30 s
Timeout NTP	20×500 ms
Validazione setpoint	Range 10–30°C
7. Limiti noti
RAM: ~80KB totali. Con tutte le librerie attive il margine è ridotto. Se riscontri crash, disattiva appendLog() o mqttPublishState().

MQTT TLS: non implementato (overhead crittografico eccessivo su ESP8266). Usa broker locale senza TLS o valuta ESP32.

Log CSV: cresce illimitatamente. Aggiungi rotazione o cancellazione periodica.

Schedulazione: hardcoded nel codice. Per modificarla da web servirebbe salvare schedules[] in LittleFS/EEPROM.

Autenticazione Basic: username+password lunghi (>~45 caratteri combinati) possono fallire su alcune versioni del core ESP8266 . Usa credenziali corte.

WiFiManager: il portal captive richiede che il client rimanga connesso all'AP. Su alcuni dispositivi potrebbe non apparire automaticamente: naviga manualmente su 192.168.4.1 .

8. Riferimenti librerie
Libreria	Versione	Note
ESP8266 Core	≥ 3.0.0	WiFi, WebServer, EEPROM, LittleFS, OTA
WiFiManager	≥ 0.8	Captive portal 
PubSubClient	≥ 2.8	MQTT 
RTClib	≥ 2.0	DS3231
Adafruit SSD1306	≥ 2.5	OLED
Adafruit GFX	≥ 1.11	Grafica
Adafruit DHT	≥ 1.4	DHT22
ArduinoJson	≥ 6.0	JSON

