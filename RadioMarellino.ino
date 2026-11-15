#include <WiFi.h>
#include <WebServer.h>
#include <Audio.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <RotaryEncoder.h>
#include <OneButton.h>
#include <Adafruit_NeoPixel.h>
#include <vector>
#include "esp_sleep.h"
#include "esp_system.h"
#include <ESPmDNS.h>
#include <ElegantOTA.h>
// ── Versione Firmware ─────────────────────────────────────────────────────────
#define FW_VERSION "1.3.0"
// ── Struttura stazione ────────────────────────────────────────────────────────
struct Station {
    String name;
    String url;
    String nameLang;  // es. "it", "en", "de"
};

// Vettore globale stazioni in RAM
std::vector<Station> stations;
// ── Debug ─────────────────────────────────────────────────────────────────────
//#define DEBUGGAME
// ──────────────────────────────────────────────────────────────────────────────
#if !defined(ARDUINO_ESP32_DEV) && !defined(ARDUINO_ESP32S3_DEV) && !defined(ARDUINO_YB_ESP32_S3_AMP)
    #error "Scheda non riconosciuta: nessun blocco pin attivo"
#endif
#if defined(ARDUINO_ESP32_DEV)
    // ── Pin I2S (Output puro, ottimi per DAC esterno) ────────────────────────────
    #define I2S_DOUT 25
    #define I2S_BCLK 26
    #define I2S_LRCLK 27
    // ── Pin Encoder Volume (KY-040) ──────────────────────────────────────────────
    #define PIN_DT 18
    #define PIN_CLK 19
    #define PIN_SW 33
    // Pulsante encoder volume → deep sleep (Pin RTC sicuro)
    // ── Pin Encoder Stazioni ───────────────────────────────────────────────────── 
    #define PIN_ST_DT 21 
    #define PIN_ST_CLK 22 
    #define PIN_ST_SW 23 
    // ── Pin wakeup deep sleep (deve coincidere con PIN_SW ed essere RTC) ───────── 
    #define PIN_WAKEUP 33 // Pin RTC (supporta gpio_hold_en in deep sleep)
    // ── LED RGB WS2812B ────────────────────────────────────────────────────────── 
    #define PIN_LED_RGB 32 
    #define NUM_LEDS 8
#endif
#if CONFIG_IDF_TARGET_ESP32
    #define EXT1_WAKE_MODE ESP_EXT1_WAKEUP_ALL_LOW   // ESP32 classico
#else
    #define EXT1_WAKE_MODE ESP_EXT1_WAKEUP_ANY_LOW   // S2/S3 e simili
#endif
#if defined(ARDUINO_ESP32S3_DEV)
    // ── Pin I2S ───────────────────────────────────────────────────────────────────
    #define I2S_DOUT   12
    #define I2S_BCLK   13
    #define I2S_LRCLK  14

    // ── Pin Encoder Volume (KY-040) ───────────────────────────────────────────────
    #define PIN_DT   42
    #define PIN_CLK  41
    #define PIN_SW   9   // Pulsante encoder volume → deep sleep

    // ── Pin Encoder Stazioni ──────────────────────────────────────────────────────
    #define PIN_ST_DT   4
    #define PIN_ST_CLK  5
    #define PIN_ST_SW   10
    //Pin wakeup deep sleep
    #define PIN_WAKEUP  9
    // ── LED RGB WS2812B ───────────────────────────────────────────────────────────
    #define PIN_LED_RGB  48 //48 //7
    #define NUM_LEDS     1 //1  //8
#endif
#if defined(ARDUINO_YB_ESP32_S3_AMP)
    // ── Pin Encoder Volume (KY-040) ───────────────────────────────────────────────
    #define PIN_DT   42
    #define PIN_CLK  41
    #define PIN_SW   9   // Pulsante encoder volume → deep sleep

    // ── Pin Encoder Stazioni ──────────────────────────────────────────────────────
    #define PIN_ST_DT   4
    #define PIN_ST_CLK  5
    #define PIN_ST_SW   10
    //Pin wakeup deep sleep
    #define PIN_WAKEUP  9
    // ── LED RGB WS2812B ───────────────────────────────────────────────────────────
    #define PIN_LED_RGB  7 //48
    #define NUM_LEDS     8 //1
#endif
Adafruit_NeoPixel rgb(NUM_LEDS, PIN_LED_RGB, NEO_GRB + NEO_KHZ800);

// Colori LED
#define LED_OFF    rgb.Color(0,   0,   0)
#define LED_OTA rgb.Color(0, 0,  255)   // OTA
#define LED_RED    rgb.Color(255,   0,  0)   // modalità AP
#ifdef DEBUGGAME
    #define LED_PLAYING  rgb.Color(255,   255,  255)   // riproduzione debug attivo
#else
    #define LED_PLAYING  rgb.Color(255,   75,  0)   // riproduzione
#endif
#define LED_TTS   rgb.Color(255,   55, 0)  // annuncio TTS
#define LED_MAGENTA rgb.Color(255,   0, 255)  // attesa OTA
#define LED_CONFIG rgb.Color(0, 200, 255)  // Configurazione

// ── Parametri encoder volume ──────────────────────────────────────────────────
#define ROTARYSTEPS    1
#define ROTARYMIN      0
#define ROTARYMAX      64
#define VOLUMESTEPS  ROTARYMAX 
#define VOLUME_DEFAULT 24

// ── Soglia pressione prolungata pulsante → ciclo preset ──────────────────────
#define PRESET_LONGPRESS_MS  500
// ── Soglia pressione molto prolungata pulsante → ingresso modalità AP ────────
#define AP_LONGPRESS_MS      4000

// ── Soglia minima RSSI per connettersi al WiFi: sotto questo valore si va in modalità AP ──
#define WIFI_MIN_RSSI_DBM    -75

// ── Range accettato per i valori EQ dei preset (validazione lato firmware) ───
#define EQ_MIN_DB  -12.0f
#define EQ_MAX_DB   12.0f

// ── Parametri Equalizzatore ───────────────────────────────────────────────────
float eqLow  = 0.0f;
float eqMid  = 0.0f;
float eqHigh = 0.0f;


// ── Preset audio: valori di fabbrica (usati al primo avvio e per il ripristino) ──
struct AudioPreset {
    const char* name;
    float low;
    float mid;
    float high;
    uint32_t ledColor;  // colore feedback LED
};

const AudioPreset defaultAudioPresets[] = {
    { "Flat",            0.0f,  0.0f,  0.0f, 0xFFFFFF },  // bianco
    { "Pure Evoke",      5.0f, -4.0f,  4.0f, 0x00BFFF },  // azzurro
    { "Warm Vintage",    3.0f,  1.0f, -1.0f, 0xFFD700 },  // oro
    { "Rock Overdrive",  4.0f, -1.0f,  3.5f, 0xFF0000 },  // rosso
    { "Parlato",        -3.0f,  4.0f, -2.0f, 0x8A2BE2 },  // viola
};

const int NUM_PRESETS = sizeof(defaultAudioPresets) / sizeof(defaultAudioPresets[0]);

// Preset attivi a runtime — nomi e colori LED fissi, low/mid/high modificabili
// dalla WebUI e persistiti su /presets.json (vedi loadPresets/savePresetsToFS)
AudioPreset audioPresets[NUM_PRESETS];

// ── State machine ─────────────────────────────────────────────────────────────
enum MachineStates {
    STATE_INIT,
    STATE_WIFI_SCAN,
    STATE_WAITWIFICONNECTION,
    STATE_PLAYER,
    STATE_START_AP,
    STATE_AP_MODE,
    STATE_STATIONS_CONFIG,
    STATE_OTA_WAIT,
    STATE_OTA
};

MachineStates currentState = STATE_INIT;

// ── Oggetti principali ────────────────────────────────────────────────────────
Audio     audio;
WebServer server(80);

// ── Encoder e pulsante ────────────────────────────────────────────────────────
RotaryEncoder encoderVolume  (PIN_DT,    PIN_CLK,    RotaryEncoder::LatchMode::TWO03);
RotaryEncoder encoderStazioni(PIN_ST_DT, PIN_ST_CLK, RotaryEncoder::LatchMode::TWO03);
OneButton     btnVolume(PIN_SW, true, true);  
OneButton     btnStazioni(PIN_ST_SW, true, true); 

// ── Variabili encoder ─────────────────────────────────────────────────────────
int lastPos           = -1;
int lastStPos         = 0;
int currentStationIdx = 0;
int currentPresetIdx  = 0;
int lastVolPos        = 0;      // posizione encoder volume nella modalità selezione preset
bool vuMeterAttivo    = false;  

// ── Modalità Selezione Preset tramite encoder Volume ──────────────────────────
// Pressione semilunga sul pulsante volume → entra/esce; rotazione → scorre i preset
bool inPresetSelectionMode = false;
unsigned long presetSelectionLastActivity = 0;
const unsigned long PRESET_MODE_TIMEOUT_MS = 4000;  // uscita automatica dopo 4 s di inattività
const unsigned long PRESET_STEP_LOCKOUT_MS = 200;   // dopo un passo ignora l'encoder per questo tempo (anti-rimbalzo / un passo per gesto)
unsigned long presetStepLastTime = 0;

// ── Watchdog Buffer Stream ────────────────────────────────────────────────────
unsigned long streamStallStartTime = 0;
uint32_t      lastBufferFilled     = 0;   // ultimo valore visto di inBufferFilled()
const unsigned long STREAM_STALL_TIMEOUT_MS = 10000; // 10 secondi di buffer fermo (valore invariato) = blocco
unsigned long streamStartPlayTime = 0;
const unsigned long STREAM_GRACE_PERIOD_MS = 5000; // 5 secondi di tolleranza all'avvio
// ── Watchdog WiFi disconnect ────────────────────────────────────────────────────
const unsigned long WIFI_LOST_RESTART_MS = 5000;   // link giù da più di 5 s → riavvio
// ── Credenziali WiFi ──────────────────────────────────────────────────────────
String wifiSsid = "";
String wifiPass = "";

// ── Timeout connessione WiFi ──────────────────────────────────────────────────
unsigned long connectionStartTime = 0;
const unsigned long WIFI_TIMEOUT_MS = 5000;

//Simulazione riscaldamento valvole
bool warmupLedDone = false;                 // NEW
const unsigned long WARMUP_LED_MS = 3500;   // NEW: durata dissolvenza LED (riscaldamento valvole)
unsigned long warmupStartTime = 0;

// Indice per i tentativi di potenza WiFi
int uiRetry = 0;
int savedWifiPowerIdx = 0;   // ultimo valore di uiRetry persistito su state.json

// ── Stato riproduzione ────────────────────────────────────────────────────────
String pendingUrl        = "";
bool   hasPendingPlay    = false;
bool   isSpeakingStation = false;

// ── WA: timer fallback fine annuncio TTS ──────────────────────────────────────
unsigned long ttsStartTime  = 0;
const unsigned long TTS_TIMEOUT_MS = 15000;  

// ── Lampeggio LED in AP mode ──────────────────────────────────────────────────
unsigned long lastBlinkTime = 0;
bool          blinkState    = false;

// ── Throttle salvataggio stato su flash ───────────────────────────────────────
unsigned long lastSaveTime  = 0;
bool          pendingSave   = false;
String        lastSavedState;   // ultimo JSON scritto/caricato: evita scritture inutili
const unsigned long SAVE_DEBOUNCE_MS = 2000;  

// ── Timer e contatore lampeggi feedback preset ────────────────────────────────
unsigned long presetBlinkTimer   = 0;
int           presetBlinkCount   = 0;
int           presetBlinkTarget  = 0;
bool          presetBlinkPhase   = false;  // true=acceso, false=spento
bool          presetBlinkActive  = false;
const unsigned long PRESET_BLINK_MS = 150;

// ── DIAG: log periodico RSSI/buffer per debug audio a scatti ──────────────────
unsigned long lastDiagLogTime      = 0;
const unsigned long DIAG_LOG_INTERVAL_MS = 15000;
uint32_t      diagLoopCounter      = 0;   // giri di loop() nell'ultima finestra
unsigned long diagLoopWindowStart  = 0;
uint32_t      diagLastLoopHz       = 0;   // giri di loop() al secondo, sull'ultima finestra

// ── Prototipi ─────────────────────────────────────────────────────────────────
void logSuSeriale(const __FlashStringHelper *frmt, ...);
bool loadStations();
bool saveStationsToFS();
bool loadWifiConfig();
bool saveWifiConfig(const String& ssid, const String& pass);
void loadState();
void saveState();
void scheduleSave();
void goToDeepSleep();
void setLed(uint32_t color);
void handleSave();
void handleManageStations();
void handleAddStation();
void handleDeleteStation();
void enterApModeFromButton();
void startMDNS();
void registerStationRoutes();
void applyPreset(int idx);
void startPresetBlinkFeedback(int idx);
void tickPresetBlink();
void enterPresetSelectionMode();
void exitPresetSelectionMode(bool withBlink);
void loadPresets();
bool savePresetsToFS();
void handleSavePresets();
void handleResetPresets();
float clampEq(float v);
String jsonEscape(const String& s);
void aggiornaLedVuMeter(uint8_t livello);
void updateWarmupLed();

// ─────────────────────────────────────────────────────────────────────────────
// LED helper
// ─────────────────────────────────────────────────────────────────────────────
void setLed(uint32_t color) {
    for (int i = 0; i < NUM_LEDS; i++)
    {
        rgb.setPixelColor(i, color);
    }
    rgb.show();
}

// ─────────────────────────────────────────────────────────────────────────────
// Applicazione preset audio
// ─────────────────────────────────────────────────────────────────────────────
void applyPreset(int idx) {
    if (idx < 0 || idx >= NUM_PRESETS) return;
    eqLow  = audioPresets[idx].low;
    eqMid  = audioPresets[idx].mid;
    eqHigh = audioPresets[idx].high;
    audio.setTone(eqLow, eqMid, eqHigh);
    logSuSeriale(F("[PRESET] Applicato: %s (idx=%d)\n"), audioPresets[idx].name, idx);
}

// ─────────────────────────────────────────────────────────────────────────────
// Feedback LED lampeggi preset (non bloccante)
// ─────────────────────────────────────────────────────────────────────────────
void startPresetBlinkFeedback(int idx) {
    if (idx < 0 || idx >= NUM_PRESETS) return;
    presetBlinkTarget = idx + 1;  // numero di lampeggi = indice + 1
    presetBlinkCount  = 0;
    presetBlinkPhase  = true;
    presetBlinkActive = true;
    presetBlinkTimer  = millis();
    setLed(audioPresets[idx].ledColor);
}

void tickPresetBlink() {
    if (!presetBlinkActive) return;
    if (millis() - presetBlinkTimer < PRESET_BLINK_MS) return;
    presetBlinkTimer = millis();

    if (presetBlinkPhase) {
        setLed(LED_OFF);
        presetBlinkPhase = false;
    } else {
        presetBlinkCount++;
        if (presetBlinkCount >= presetBlinkTarget) {
            presetBlinkActive = false;
            if (!vuMeterAttivo && !isSpeakingStation && !inPresetSelectionMode) setLed(LED_PLAYING);
        } else {
            setLed(audioPresets[currentPresetIdx].ledColor);
            presetBlinkPhase = true;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Modalità Selezione Preset (encoder Volume)
// ─────────────────────────────────────────────────────────────────────────────
void enterPresetSelectionMode() {
    inPresetSelectionMode       = true;
    presetSelectionLastActivity = millis();
    presetBlinkActive           = false;
    encoderVolume.setPosition(currentPresetIdx);
    lastVolPos = currentPresetIdx;
    setLed(audioPresets[currentPresetIdx].ledColor);
    logSuSeriale(F("[PRESET] Entrato in modalità selezione preset\n"));
}

// withBlink = true  → a conferma lampeggia (idx+1) volte nel colore del preset
// withBlink = false → nessun feedback LED (il chiamante gestisce il LED, es. cambio stazione)
void exitPresetSelectionMode(bool withBlink) {
    if (!inPresetSelectionMode) return;
    inPresetSelectionMode = false;
    // ripristina la posizione dell'encoder sul volume corrente
    encoderVolume.setPosition(lastPos / ROTARYSTEPS);
    if (withBlink && !isSpeakingStation) {
        startPresetBlinkFeedback(currentPresetIdx);
    }
    logSuSeriale(F("[PRESET] Uscita da modalità selezione preset\n"));
}

// ─────────────────────────────────────────────────────────────────────────────
// Persistenza stato su LittleFS
// ─────────────────────────────────────────────────────────────────────────────
// JSON dello stato corrente: serve a salvare su flash solo quando qualcosa è cambiato.
// L'EQ non è più salvato qui: si ricava dal preset (preset_idx) a ogni avvio.
static String stateToJson() {
    JsonDocument doc;
    doc["station"]        = currentStationIdx;
    doc["volume"]         = lastPos;
    doc["wifi_power_idx"] = uiRetry;
    doc["preset_idx"]     = currentPresetIdx;

    String out;
    serializeJson(doc, out);
    return out;
}

void loadState() {
    // Valori di default (usati se state.json manca o non è valido)
    currentStationIdx = 0;
    lastPos           = VOLUME_DEFAULT;
    uiRetry           = 0;
    savedWifiPowerIdx = 0;
    currentPresetIdx  = 0;

    File f = LittleFS.open("/state.json", "r");
    if (!f) {
        logSuSeriale(F("[STATE] state.json non trovato, uso valori default\n"));
        return;
    }

    JsonDocument doc;
    if (deserializeJson(doc, f) == DeserializationError::Ok) {
        currentStationIdx = doc["station"] | 0;
        lastPos           = doc["volume"]  | VOLUME_DEFAULT;
        uiRetry           = doc["wifi_power_idx"] | 0;
        savedWifiPowerIdx = uiRetry;
        currentPresetIdx  = doc["preset_idx"] | 0;
        if (currentPresetIdx < 0 || currentPresetIdx >= NUM_PRESETS) currentPresetIdx = 0;

        lastSavedState = stateToJson();

        logSuSeriale(F("[STATE] Caricato da flash: stazione=%d, vol=%d, preset=%d, wifi_power_idx=%d\n"),
                     currentStationIdx, lastPos, currentPresetIdx, uiRetry);
    } else {
        logSuSeriale(F("[STATE] Errore parsing state.json\n"));
    }

    f.close();
}

void saveState() {
    String json = stateToJson();
    if (json == lastSavedState) return;   // nulla è cambiato dall'ultimo salvataggio

    File f = LittleFS.open("/state.json", "w");
    if (!f) {
        logSuSeriale(F("[STATE] Impossibile aprire state.json in scrittura\n"));
        return;
    }

    f.print(json);
    f.close();
    lastSavedState = json;

    logSuSeriale(F("[STATE] Salvato su flash: stazione=%d, vol=%d, preset=%d, wifi_power_idx=%d\n"),
                 currentStationIdx, lastPos, currentPresetIdx, uiRetry);
}

void scheduleSave() {
    lastSaveTime = millis();
    pendingSave  = true;
}

// Scrittura "atomica": scrive su <path>.tmp e poi rinomina, così un'interruzione di
// corrente a metà scrittura non lascia un file troncato.
static bool writeJsonAtomic(const char* path, const JsonDocument& doc) {
    String tmp = String(path) + ".tmp";
    File f = LittleFS.open(tmp.c_str(), "w");
    if (!f) return false;

    size_t n = serializeJson(doc, f);
    f.close();
    if (n == 0) {
        LittleFS.remove(tmp.c_str());
        return false;
    }
    if (LittleFS.rename(tmp.c_str(), path)) return true;

    // Se il rename sopra un file esistente non è supportato: rimuovi e riprova
    LittleFS.remove(path);
    return LittleFS.rename(tmp.c_str(), path);
}

// ─────────────────────────────────────────────────────────────────────────────
// Persistenza preset EQ su LittleFS
// ─────────────────────────────────────────────────────────────────────────────
float clampEq(float v) {
    if (v < EQ_MIN_DB) return EQ_MIN_DB;
    if (v > EQ_MAX_DB) return EQ_MAX_DB;
    return v;
}

void loadPresets() {
    // Nomi e colori LED restano sempre quelli di fabbrica; partiamo da lì
    for (int i = 0; i < NUM_PRESETS; i++) {
        audioPresets[i] = defaultAudioPresets[i];
    }

    File f = LittleFS.open("/presets.json", "r");
    if (!f) {
        logSuSeriale(F("[PRESETS] presets.json non trovato, uso valori di fabbrica\n"));
        savePresetsToFS();  // crea il file per i prossimi avvii
        return;
    }

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, f);
    f.close();

    if (err) {
        logSuSeriale(F("[PRESETS] Errore parsing presets.json, uso valori di fabbrica\n"));
        return;
    }

    JsonArray arr = doc["presets"].as<JsonArray>();
    if (arr.isNull() || (int)arr.size() != NUM_PRESETS) {
        logSuSeriale(F("[PRESETS] presets.json non valido, uso valori di fabbrica\n"));
        return;
    }

    int i = 0;
    for (JsonObject p : arr) {
        audioPresets[i].low  = clampEq(p["low"]  | defaultAudioPresets[i].low);
        audioPresets[i].mid  = clampEq(p["mid"]  | defaultAudioPresets[i].mid);
        audioPresets[i].high = clampEq(p["high"] | defaultAudioPresets[i].high);
        i++;
    }

    logSuSeriale(F("[PRESETS] Caricati %d preset da LittleFS\n"), NUM_PRESETS);
}

bool savePresetsToFS() {
    JsonDocument doc;
    JsonArray arr = doc["presets"].to<JsonArray>();
    for (int i = 0; i < NUM_PRESETS; i++) {
        JsonObject obj = arr.add<JsonObject>();
        obj["low"]  = audioPresets[i].low;
        obj["mid"]  = audioPresets[i].mid;
        obj["high"] = audioPresets[i].high;
    }

    if (!writeJsonAtomic("/presets.json", doc)) return false;

    logSuSeriale(F("[PRESETS] Salvati %d preset su LittleFS\n"), NUM_PRESETS);
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Ingresso in modalità AP su richiesta utente
// ─────────────────────────────────────────────────────────────────────────────
void enterApModeFromButton() {
    logSuSeriale(F("[BTN] Pressione prolungata rilevata: richiesta modalità AP\n"));
    audio.stopSong();
    isSpeakingStation = false;
    hasPendingPlay    = false;
    inPresetSelectionMode = false;
    setLed(LED_OFF);
    currentState = STATE_START_AP;
}
// ─────────────────────────────────────────────────────────────────────────────
// Linea dati LED: hold/rilascio durante il deep sleep
//   hold = true  → forza il pin basso e lo congela (da chiamare prima dello sleep)
//   hold = false → rilascia il pin (da chiamare all'inizio di setup(), prima di rgb.begin())
// Evita che il DIN dei WS2812, sempre alimentati, fluttui e li accenda a caso.
// ─────────────────────────────────────────────────────────────────────────────
static void ledPinSleepHold(bool hold) {
    if (hold) {
        pinMode(PIN_LED_RGB, OUTPUT);
        digitalWrite(PIN_LED_RGB, LOW);
        gpio_hold_en((gpio_num_t)PIN_LED_RGB);
        gpio_deep_sleep_hold_en();
    } else {
        gpio_deep_sleep_hold_dis();
        gpio_hold_dis((gpio_num_t)PIN_LED_RGB);
    }
}
// ─────────────────────────────────────────────────────────────────────────────
// Deep Sleep
// ─────────────────────────────────────────────────────────────────────────────
void goToDeepSleep() {
    saveState();
    audio.stopSong();
    setLed(LED_OFF);
    delay(100);

    logSuSeriale(F("[SLEEP] Entro in deep sleep.\n"));
    Serial.flush();
    ledPinSleepHold(true);
    esp_sleep_enable_ext1_wakeup(1ULL << PIN_WAKEUP, EXT1_WAKE_MODE);
    esp_deep_sleep_start();
}

// ─────────────────────────────────────────────────────────────────────────────
// Configurazione WiFi (LittleFS)
// ─────────────────────────────────────────────────────────────────────────────
bool loadWifiConfig() {
    File f = LittleFS.open("/config.json", "r");
    if (!f) return false;

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, f);
    f.close();

    if (err) return false;

    wifiSsid = doc["wifi_ssid"] | "";
    wifiPass = doc["wifi_pass"] | "";

    return !wifiSsid.isEmpty();
}

bool saveWifiConfig(const String& ssid, const String& pass) {
    File f = LittleFS.open("/config.json", "w");
    if (!f) return false;

    JsonDocument doc;
    doc["wifi_ssid"] = ssid;
    doc["wifi_pass"] = pass;

    if (serializeJson(doc, f) == 0) {
        f.close();
        return false;
    }

    f.close();
    return true;
}

void handleSave() {
    if (server.hasArg("ssid")) {
        String reqSsid = server.arg("ssid");
        String reqPass = server.arg("password");

        if (currentState == STATE_STATIONS_CONFIG) {
            if (reqSsid.isEmpty()) reqSsid = wifiSsid;
            if (reqPass.isEmpty()) reqPass = wifiPass;
        }

        server.send(200, "text/html", F("<!DOCTYPE html><html><body><h3>Dati salvati. Riavvio in corso...</h3></body></html>"));
        delay(1000);

        saveWifiConfig(reqSsid, reqPass);
        ESP.restart();
    } else if (currentState == STATE_STATIONS_CONFIG) {
        server.send(200, "text/html", F("<!DOCTYPE html><html><body><h3>Configurazione completata. Riavvio in corso...</h3></body></html>"));
        delay(1000);
        ESP.restart();
    } else {
        server.send(400, "text/plain", "Bad Request");
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// mDNS: avvio centralizzato, richiamabile sia da STA che da AP
// ─────────────────────────────────────────────────────────────────────────────
void startMDNS() {
    if (MDNS.begin("ESPRetroRadio")) {
        MDNS.addService("http", "tcp", 80);
        logSuSeriale(F("[MDNS] Avviato: ESPRetroRadio.local\n"));
    } else {
        logSuSeriale(F("[MDNS] Avvio fallito\n"));
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Registrazione route WebServer per la gestione stazioni (STATE_START_AP / STATE_STATIONS_CONFIG)
// ─────────────────────────────────────────────────────────────────────────────
void registerStationRoutes() {
    server.on("/",       HTTP_GET,  handleManageStations);
    server.on("/add",    HTTP_POST, handleAddStation);
    server.on("/delete", HTTP_GET,  handleDeleteStation);
    server.on("/save",   HTTP_POST, handleSave);
    server.on("/savepresets",  HTTP_POST, handleSavePresets);
    server.on("/resetpresets", HTTP_GET,  handleResetPresets);
    server.begin();
}

// ─────────────────────────────────────────────────────────────────────────────
// Callback audio
// ─────────────────────────────────────────────────────────────────────────────
void my_audio_info(Audio::msg_t m) {
    logSuSeriale(F("[AUDIO-RAW] evt=%d s=%s msg=%s\n"), (int)m.e, m.s, m.msg);
    if (m.e == Audio::evt_eof) {
        if (isSpeakingStation) {
            isSpeakingStation = false;
            //hasPendingPlay = true;
            if (!vuMeterAttivo && !inPresetSelectionMode) setLed(LED_PLAYING);
            if (!audio.connecttohost(stations[currentStationIdx].url.c_str())) {
                logSuSeriale(F("[AUDIO] Failed to connect %s...restarting"), stations[currentStationIdx].url.c_str());
                #ifdef DEBUGGAME
                Serial.flush();   // evita di perdere il log prima del reset
                #endif                
                ESP.restart();
            }
            streamStartPlayTime = millis(); // <--- Segnamo l'inizio per il periodo di grazia
        }
    }     
}

// ─────────────────────────────────────────────────────────────────────────────
// ElegantOTA (aggiornamento via browser su http://ESPRetroRadio.local/update)
// Il WebServer resta spento in riproduzione: parte con il doppio click (STATE_OTA_WAIT)
// e viene fermato quando si esce dall'attesa OTA.
// ─────────────────────────────────────────────────────────────────────────────
unsigned long        otaWaitStartTime     = 0;
const unsigned long  OTA_WAIT_TIMEOUT_MS  = 10*60000;  // attesa massima avvio OTA prima di riprendere la riproduzione
unsigned long        otaLastActivity      = 0;
const unsigned long  OTA_STALL_TIMEOUT_MS = 30000;     // upload interrotto senza onEnd → si torna in attesa
bool                 otaReady             = false;

void setupOTA() {
    if (otaReady) return;   // le route /update vanno registrate una sola volta

    ElegantOTA.onStart([]() {
        audio.stopSong();
        setLed(LED_OTA);
        otaLastActivity = millis();
        currentState = STATE_OTA;
        logSuSeriale(F("[OTA] Avvio aggiornamento\n"));
    });

    ElegantOTA.onProgress([](size_t current, size_t total) {
        static uint8_t lastPct = 255;
        otaLastActivity = millis();
        uint8_t pct = (total > 0) ? (current * 100 / total) : 0;
        if (pct != lastPct) {
            lastPct = pct;
            logSuSeriale(F("[OTA] Progresso: %u%%\n"), pct);
        }
    });

    ElegantOTA.onEnd([](bool success) {
        if (success) {
            setLed(LED_PLAYING);
            logSuSeriale(F("[OTA] Completato, riavvio\n"));   // il riavvio lo fa ElegantOTA.loop()
        } else {
            logSuSeriale(F("[OTA] Aggiornamento fallito, torno in attesa\n"));
            otaWaitStartTime = millis();
            currentState     = STATE_OTA_WAIT;                 // il server resta attivo per riprovare
        }
    });

    // begin() azzera l'auth: le credenziali vanno passate qui, non con setAuth() prima
#ifdef OTA_PASSWORD
    ElegantOTA.begin(&server, "admin", OTA_PASSWORD);
#else
    ElegantOTA.begin(&server);
#endif
    otaReady = true;
    logSuSeriale(F("[OTA] Pronto su ESPRetroRadio.local/update\n"));
}

// ─────────────────────────────────────────────────────────────────────────────
// Setup
// ─────────────────────────────────────────────────────────────────────────────
wifi_power_t wifiPWR[11];

void setup() {
    Audio::audio_info_callback = my_audio_info;
#ifdef DEBUGGAME
    Serial.begin(115200);
#endif
    ledPinSleepHold(false);   // rilascia l'hold prima di toccare i LED
    rgb.begin();
    rgb.setBrightness(255);
    setLed(LED_OFF);

    esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    if (cause == ESP_SLEEP_WAKEUP_EXT1) {
        // Filtro anti-spike: il pulsante deve risultare ancora premuto (pin basso),
        // altrimenti il risveglio è stato causato da un disturbo sulla rete/alimentazione
        pinMode(PIN_WAKEUP, INPUT_PULLUP);
        delay(20);
        if (digitalRead(PIN_WAKEUP) == HIGH) {
            logSuSeriale(F("[BOOT] Risveglio spurio (disturbo), torno in sleep\n"));
            Serial.flush();
            ledPinSleepHold(true);
            esp_sleep_enable_ext1_wakeup(1ULL << PIN_WAKEUP, EXT1_WAKE_MODE);
            esp_deep_sleep_start();
        }        
        logSuSeriale(F("[BOOT] Wakeup da pulsante, avvio normale\n"));
    } else if (esp_reset_reason() == ESP_RST_SW) {
        logSuSeriale(F("[BOOT] Restart software (ESP.restart), avvio normale\n"));
    } else {
        logSuSeriale(F("[BOOT] Power-on da corrente, torno in sleep\n"));
        Serial.flush();
        ledPinSleepHold(true);
        esp_sleep_enable_ext1_wakeup(1ULL << PIN_WAKEUP, EXT1_WAKE_MODE);
        esp_deep_sleep_start();
    }

    // LittleFS viene montato una sola volta e resta montato
    if (!LittleFS.begin(true)) {
        logSuSeriale(F("[FS] Mount LittleFS fallito\n"));
    }

    loadState();
    loadPresets();

    // Spostata qui l'inizializzazione Hardware dell'Audio
    audio.setPinout(I2S_BCLK, I2S_LRCLK, I2S_DOUT);
    audio.setVolumeSteps(VOLUMESTEPS);
    audio.setVolume(lastPos);
    applyPreset(currentPresetIdx);   // l'EQ arriva dal preset, non più da state.json

    int startVolume   = lastPos;

    encoderVolume.setPosition(startVolume / ROTARYSTEPS);
    lastPos = startVolume;

    encoderStazioni.setPosition(currentStationIdx);
    lastStPos = currentStationIdx;

    pinMode(PIN_SW, INPUT_PULLUP);
    btnVolume.setPressMs(PRESET_LONGPRESS_MS);
    btnVolume.attachClick([]() { goToDeepSleep(); });
    btnVolume.attachLongPressStop([]() {
        if (btnVolume.getPressedMs() >= AP_LONGPRESS_MS) {
            enterApModeFromButton();
        } else if (currentState == STATE_PLAYER) {
            // Pressione semilunga: entra/esce dalla modalità selezione preset
            if (inPresetSelectionMode) {
                exitPresetSelectionMode(true);
            } else {
                enterPresetSelectionMode();
            }
        }
    });

    pinMode(PIN_ST_SW, INPUT_PULLUP);

    btnStazioni.attachClick([]() {
        if (currentState == STATE_PLAYER) {
            vuMeterAttivo = !vuMeterAttivo;
            if (!vuMeterAttivo && !isSpeakingStation && !inPresetSelectionMode) {
                setLed(LED_PLAYING);
            }
        } else if (currentState == STATE_OTA_WAIT) {
            server.stop();
            currentState   = STATE_PLAYER;
            if (!vuMeterAttivo) setLed(LED_PLAYING);
            hasPendingPlay = true;
            pendingUrl     = stations[currentStationIdx].url;
        }
    });

    btnStazioni.attachDoubleClick([]() {
        if (currentState == STATE_PLAYER) {
            audio.stopSong();
            isSpeakingStation = false;
            hasPendingPlay    = false;
            vuMeterAttivo     = false;
            inPresetSelectionMode = false;
            otaWaitStartTime  = millis();
            server.begin();   // le route /update sono già registrate da setupOTA()
            currentState      = STATE_OTA_WAIT;
            logSuSeriale(F("[OTA] In attesa di aggiornamento su http://ESPRetroRadio.local/update\n"));
        }
    });

    btnStazioni.attachLongPressStart([]() {
        if (currentState == STATE_PLAYER) {
            audio.stopSong();
            isSpeakingStation = false;
            hasPendingPlay    = false;
            vuMeterAttivo     = false;
            inPresetSelectionMode = false;

            registerStationRoutes();

            setLed(LED_TTS);
            currentState = STATE_STATIONS_CONFIG;
        }
    });
    btnStazioni.setPressMs(AP_LONGPRESS_MS);

    gpio_set_drive_capability((gpio_num_t)I2S_BCLK, GPIO_DRIVE_CAP_3);

    loadStations();

    if (!stations.empty() && currentStationIdx >= (int)stations.size())
        currentStationIdx = 0;

    wifiPWR[10]=WIFI_POWER_19_5dBm; wifiPWR[9]=WIFI_POWER_19dBm; wifiPWR[8]=WIFI_POWER_18_5dBm;
    wifiPWR[7]=WIFI_POWER_17dBm;   wifiPWR[6]=WIFI_POWER_15dBm; wifiPWR[5]=WIFI_POWER_13dBm;
    wifiPWR[4]=WIFI_POWER_11dBm;   wifiPWR[3]=WIFI_POWER_8_5dBm;wifiPWR[2]=WIFI_POWER_7dBm;
    wifiPWR[1]=WIFI_POWER_5dBm;    wifiPWR[0]=WIFI_POWER_2dBm;    
}

// ─────────────────────────────────────────────────────────────────────────────
// Gestione dinamica LED VU-Meter
// ─────────────────────────────────────────────────────────────────────────────
void aggiornaLedVuMeter(uint8_t livello) {
    static uint8_t  ultimoLivello = 0;
    static float    maxDinamico   = 120.0f;
    static uint32_t ultimoDecadimento = 0;

    if (livello == ultimoLivello) return;
    ultimoLivello = livello;

    if (livello > maxDinamico) maxDinamico = livello;

    if (millis() - ultimoDecadimento > 100) {
        if (maxDinamico > 80.0f) maxDinamico -= 0.5f;
        ultimoDecadimento = millis();
    }

    float percentuale = (float)livello / maxDinamico;
    if (percentuale > 1.0f) percentuale = 1.0f;

    uint8_t r = 0, g = 0, b = 0;

    if (percentuale <= 0.50f) {
        g = (uint8_t)map(percentuale * 100, 0, 50, 30, 255);
    } else if (percentuale <= 0.80f) {
        uint8_t lux = (uint8_t)map(percentuale * 100, 51, 80, 100, 255);
        r = lux; g = lux;
    } else {
        r = (uint8_t)map(percentuale * 100, 81, 100, 180, 255);
    }

    setLed(rgb.Color(r, g, b));
}

void updateWarmupLed() {
    if (warmupLedDone) return;
    unsigned long elapsed = millis() - warmupStartTime;
    if (elapsed >= WARMUP_LED_MS) {
        setLed(rgb.Color(255, 75, 0));
        warmupLedDone = true;
    } else {
        float progresso = (float)elapsed / (float)WARMUP_LED_MS;
        float fattoreLuce = progresso * progresso;
        uint8_t r = (uint8_t)(255 * fattoreLuce);
        uint8_t g = (uint8_t)(75 * fattoreLuce);
        setLed(rgb.Color(r, g, 0));
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Loop
// ─────────────────────────────────────────────────────────────────────────────
void loop() {
    switch (currentState) {

        case STATE_INIT:
            if (loadWifiConfig()) {
                warmupStartTime = millis();   // NEW: il warmup parte subito, prima dello scan bloccante

                WiFi.disconnect(true, true);
                delay(100);
                WiFi.setAutoReconnect(false);
                delay(100);
                WiFi.mode(WIFI_STA);
                delay(100);

                // ── SCANSIONE MANUALE RETI PER TROVARE IL RIPETITORE PIÙ VICINO (non bloccante) ──
                logSuSeriale(F("[WIFI] Scansione reti in corso...\n"));
                WiFi.scanNetworks(true, false, false, 300); // NEW: async=true
                currentState = STATE_WIFI_SCAN;
            } else {
                currentState = STATE_START_AP;
            }
            break;

        case STATE_WIFI_SCAN:
            btnVolume.tick();
            //btnStazioni.tick();
            if (currentState == STATE_START_AP) break;

            updateWarmupLed(); // NEW: dissolvenza già visibile durante lo scan

            {
                int16_t scanStatus = WiFi.scanComplete();
                if (scanStatus == WIFI_SCAN_RUNNING) break; // ancora in corso, si ricontrolla al prossimo giro

                int n = (scanStatus == WIFI_SCAN_FAILED) ? 0 : scanStatus;
                uint8_t canaleForte = 0;
                uint8_t macAddressForte[6]; // Conterrà i 6 byte del MAC Address
                String  macAddressForteStr = ""; // Stringa leggibile per il log su seriale
                int32_t maxRssi = -100;
                int32_t maxRssiVisto = -127;     // miglior RSSI in assoluto, anche sotto soglia (solo per il log)
                bool    ripetitoreTrovato = false;
                bool    ssidVisto         = false;   // SSID presente nella scansione, anche se con segnale debole

                for (int i = 0; i < n; ++i) {
                    if (WiFi.SSID(i) == wifiSsid) {
                        // Trovato un punto di accesso con il nostro nome. È il più forte visto finora?
                        // Si considerano solo gli AP con segnale >= WIFI_MIN_RSSI_DBM
                        ssidVisto = true;
                        if (WiFi.RSSI(i) > maxRssiVisto) maxRssiVisto = WiFi.RSSI(i);
                        if (WiFi.RSSI(i) >= WIFI_MIN_RSSI_DBM && WiFi.RSSI(i) > maxRssi) {
                            maxRssi = WiFi.RSSI(i);
                            memcpy(macAddressForte, WiFi.BSSID(i), 6); // Copia l'indirizzo hardware nei 6 byte
                            macAddressForteStr = WiFi.BSSIDstr(i);      // Salva la stringa (es. "AA:BB:CC:DD:EE:FF")
                            canaleForte = WiFi.channel(i);
                            ripetitoreTrovato = true;
                        }
                    }
                }
                // Puliamo la memoria della scansione
                WiFi.scanDelete();

                // ── SEGNALE TROPPO DEBOLE: come se il WiFi non ci fosse → modalità AP ──
                if (ssidVisto && !ripetitoreTrovato) {
                    logSuSeriale(F("[WIFI] Segnale troppo debole (%d dBm < %d dBm), vado in modalità AP\n"),
                                 maxRssiVisto, WIFI_MIN_RSSI_DBM);
                    currentState = STATE_START_AP;
                    break;
                }

                // ── CONNESSIONE MIRATA AL MAC ADDRESS PIÙ FORTE ──
                if (ripetitoreTrovato) {
                    logSuSeriale(F("[WIFI] Ottimizzazione segnale: mi collego al MAC [%s] (%d dBm)\n"), 
                                macAddressForteStr.c_str(), maxRssi);
                    
                    // Forziamo l'ESP32 a puntare direttamente a quel MAC Address specifico
                    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str(), canaleForte, macAddressForte);
                } else {
                    logSuSeriale(F("[WIFI] SSID non visto nella scansione, provo connessione standard...\n"));
                    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
                }

                connectionStartTime = millis();
                currentState = STATE_WAITWIFICONNECTION;
                WiFi.setTxPower(wifiPWR[uiRetry]);
            }
            break;

        case STATE_WAITWIFICONNECTION:
            btnVolume.tick();
            //btnStazioni.tick();
            if (currentState == STATE_START_AP) break;

            updateWarmupLed(); // ── SIMULAZIONE RISCALDAMENTO VALVOLE (non bloccante) ──

            if (WiFi.status() != WL_CONNECTED) {
                if (millis() - connectionStartTime > WIFI_TIMEOUT_MS) {
                    WiFi.disconnect();
                    uiRetry++;
                    if (uiRetry < 11) {
                        currentState = STATE_INIT;
                    } else {
                        uiRetry = 0;
                        currentState = STATE_START_AP;
                    }
                } else {
                 //   delay(500);
                }
            } else if (warmupLedDone) {          // NEW: aspetta fine dissolvenza anche se già connesso
                logSuSeriale(F("[WIFI] Connesso a BSSID=%s canale=%d rssi=%d dBm\n"),
                             WiFi.BSSIDstr().c_str(), WiFi.channel(), WiFi.RSSI());
                WiFi.setSleep(WIFI_PS_NONE);                              
                if (savedWifiPowerIdx != uiRetry) {
                    savedWifiPowerIdx = uiRetry;
                    saveState();
                }
                startMDNS();
                setupOTA();
                setLed(LED_TTS);
                isSpeakingStation = true;
                ttsStartTime = millis();
                //audio.stopSong();
                delay(50);
                audio.connecttospeech(stations[currentStationIdx].name.c_str(), stations[currentStationIdx].nameLang.c_str());
                currentState = STATE_PLAYER;
            }
            break;

        case STATE_START_AP:
        {
            WiFi.disconnect();
            WiFi.mode(WIFI_AP);
            IPAddress local_IP(192, 168, 1, 1);
            IPAddress gateway(192, 168, 1, 1);
            IPAddress subnet(255, 255, 255, 0);

            WiFi.softAPConfig(local_IP, gateway, subnet);
            WiFi.setTxPower(WIFI_POWER_2dBm);
            WiFi.softAP("ESPRetroRadio_Setup");
            startMDNS();

            registerStationRoutes();

            lastBlinkTime = millis();
            uiRetry = 0;
            savedWifiPowerIdx = uiRetry;
            saveState();
            currentState = STATE_AP_MODE;
            break;
        }

        case STATE_AP_MODE:
            if (millis() - lastBlinkTime >= 500) {
                lastBlinkTime = millis();
                blinkState = !blinkState;
                setLed(blinkState ? LED_RED : LED_OFF);
            }
            btnVolume.tick();
            server.handleClient();
            delay(2);
            break;

        case STATE_PLAYER:
        {
            encoderVolume.tick();
            encoderStazioni.tick();
            btnVolume.tick();
            btnStazioni.tick();
            audio.loop();
            encoderVolume.tick();
            encoderStazioni.tick();
            btnVolume.tick();
            btnStazioni.tick();
            // ── WATCHDOG WIFI: link caduto (autoReconnect disattivato) → riavvio ──
            static unsigned long wifiDownSince = 0;
            if (WiFi.status() == WL_CONNECTED) {
                wifiDownSince = 0;
            } else if (wifiDownSince == 0) {
                wifiDownSince = millis();
            } else if (millis() - wifiDownSince >= WIFI_LOST_RESTART_MS) {
                logSuSeriale(F("[WIFI] Link perso da troppo tempo, riavvio...\n"));
                if (pendingSave) saveState();
                #ifdef DEBUGGAME
                Serial.flush();   // evita di perdere il log prima del reset
                #endif
                ESP.restart();
            }
#ifdef DEBUGGAME
            // ── DIAG: RSSI + stato buffer audio + velocità loop() ──────────────
            diagLoopCounter++;
            if (millis() - lastDiagLogTime >= DIAG_LOG_INTERVAL_MS) {
                unsigned long windowMs = millis() - diagLoopWindowStart;
                diagLastLoopHz = (windowMs > 0) ? (diagLoopCounter * 1000UL / windowMs) : 0;

                logSuSeriale(F("[DIAG] rssi=%d dBm buf_filled=%u buf_free=%u bitrate=%u loopHz=%u speaking=%d pendingPlay=%d\n"),
                             WiFi.RSSI(),
                             (unsigned)audio.inBufferFilled(),
                             (unsigned)audio.inBufferFree(),
                             (unsigned)audio.getBitRate(),
                             (unsigned)diagLastLoopHz,
                             (int)isSpeakingStation,
                             (int)hasPendingPlay);

                lastDiagLogTime     = millis();
                diagLoopCounter      = 0;
                diagLoopWindowStart  = millis();
            }
#endif
            // ── WATCHDOG STREAM BLOCCATO ──────────────────────────────────────
            // Se non stiamo parlando (TTS), non siamo in selezione preset e l'audio è attivo:
            if (!isSpeakingStation && !inPresetSelectionMode && !presetBlinkActive && (millis() - streamStartPlayTime > STREAM_GRACE_PERIOD_MS)) {
                uint32_t filled = audio.inBufferFilled();
                // Un buffer che sta lavorando cambia di continuo: se il valore resta identico è fermo
                if (filled != lastBufferFilled) {
                    lastBufferFilled     = filled;
                    streamStallStartTime = millis();   // c'è movimento: riparte il conteggio
                } else if (millis() - streamStallStartTime >= STREAM_STALL_TIMEOUT_MS) {
                    logSuSeriale(F("[WATCHDOG] Buffer fermo a %u (free=%u) rssi=%d wifi=%d. Riavvio connessione...\n"),
                                (unsigned)filled, (unsigned)audio.inBufferFree(), WiFi.RSSI(), (int)WiFi.status());

                    // Resetta il timer del watchdog
                    streamStallStartTime = millis();

                    // Ferma la canzone corrente e forza la riconnessione alla stazione attiva
                    audio.stopSong();
                    delay(100);
                    hasPendingPlay = true;
                    pendingUrl = stations[currentStationIdx].url;
                }
            } else {
                streamStallStartTime = millis();   // watchdog disattivato: il conteggio riparte da zero alla riattivazione
            }

            tickPresetBlink();

            // Timeout inattività modalità selezione preset
            if (inPresetSelectionMode && (millis() - presetSelectionLastActivity >= PRESET_MODE_TIMEOUT_MS)) {
                exitPresetSelectionMode(true);
            }

            if (pendingSave && (millis() - lastSaveTime >= SAVE_DEBOUNCE_MS)) {
                pendingSave = false;
                saveState();
            }

            if (isSpeakingStation && (millis() - ttsStartTime >= TTS_TIMEOUT_MS)) {
                isSpeakingStation = false;
                audio.stopSong();
                delay(50);
                if (!vuMeterAttivo && !inPresetSelectionMode) setLed(LED_PLAYING);
                pendingUrl     = stations[currentStationIdx].url;
                hasPendingPlay = true;
            }

            if (hasPendingPlay) {
                hasPendingPlay = false;
                audio.connecttohost(pendingUrl.c_str());
                audio.setTone(eqLow, eqMid, eqHigh);
                streamStartPlayTime = millis(); // <--- Segnamo l'inizio per il periodo di grazia
            }

            if (inPresetSelectionMode) {
                // ── Selezione preset: l'encoder volume scorre i preset ──────────
                int rawVolPos = encoderVolume.getPosition();
                if (rawVolPos != lastVolPos) {
                    presetSelectionLastActivity = millis();

                    // Un solo passo per gesto: durante il lockout il movimento viene scartato
                    if (millis() - presetStepLastTime >= PRESET_STEP_LOCKOUT_MS) {
                        if (rawVolPos > lastVolPos)
                            currentPresetIdx = (currentPresetIdx + 1) % NUM_PRESETS;
                        else
                            currentPresetIdx = (currentPresetIdx - 1 + NUM_PRESETS) % NUM_PRESETS;
                        applyPreset(currentPresetIdx);
                        scheduleSave();
                        setLed(audioPresets[currentPresetIdx].ledColor);
                        presetStepLastTime = millis();
                    }

                    // In ogni caso azzera lo spostamento accumulato (scarta scatti extra e rimbalzi)
                    encoderVolume.setPosition(currentPresetIdx);
                    lastVolPos = currentPresetIdx;
                }
            } else {
                int newPos = encoderVolume.getPosition() * ROTARYSTEPS;

                if (newPos < ROTARYMIN) {
                    encoderVolume.setPosition(ROTARYMIN / ROTARYSTEPS);
                    newPos = ROTARYMIN;
                } else if (newPos > ROTARYMAX) {
                    encoderVolume.setPosition(ROTARYMAX / ROTARYSTEPS);
                    newPos = ROTARYMAX;
                }

                if (lastPos != newPos) {
                    lastPos = newPos;
                    audio.setVolume(lastPos);
                    scheduleSave();
                }
            }

            int newStPos = encoderStazioni.getPosition();
            if (lastStPos != newStPos) {
                if (isSpeakingStation) {
                    encoderStazioni.setPosition(currentStationIdx);
                    lastStPos = currentStationIdx;
                } else if (!stations.empty()) {
                    if (newStPos > lastStPos)
                        currentStationIdx = (currentStationIdx + 1) % (int)stations.size();
                    else
                        currentStationIdx = (currentStationIdx - 1 + (int)stations.size()) % (int)stations.size();

                    encoderStazioni.setPosition(currentStationIdx);
                    lastStPos     = currentStationIdx;
                    scheduleSave();

                    if (inPresetSelectionMode) exitPresetSelectionMode(false);

                    setLed(LED_TTS);
                    isSpeakingStation = true;
                    ttsStartTime = millis();
                    audio.connecttospeech(stations[currentStationIdx].name.c_str(),
                                          stations[currentStationIdx].nameLang.c_str());
                }
            }

            vTaskDelay(1);
            break;
        }

        case STATE_STATIONS_CONFIG:
            btnVolume.tick();
            server.handleClient();
            if (millis() - lastBlinkTime >= 500) {
                lastBlinkTime = millis();
                blinkState = !blinkState;
                setLed(blinkState ? LED_CONFIG : LED_OFF);
            }  
            delay(2);
            break;

        case STATE_OTA_WAIT:
            btnStazioni.tick();
            server.handleClient();
            ElegantOTA.loop();
            if (millis() - lastBlinkTime >= 300) {
                lastBlinkTime = millis();
                blinkState = !blinkState;
                setLed(blinkState ? LED_MAGENTA : LED_OFF);
            }
            if (millis() - otaWaitStartTime >= OTA_WAIT_TIMEOUT_MS) {
                server.stop();
                currentState   = STATE_PLAYER;
                if (!vuMeterAttivo) setLed(LED_PLAYING);
                hasPendingPlay = true;
                pendingUrl     = stations[currentStationIdx].url;
                logSuSeriale(F("[OTA] Timeout attesa, riprendo riproduzione\n"));
            }
            delay(2);
            break;

        case STATE_OTA:
            server.handleClient();
            ElegantOTA.loop();
            if (millis() - otaLastActivity >= OTA_STALL_TIMEOUT_MS) {
                otaWaitStartTime = millis();
                currentState     = STATE_OTA_WAIT;   // upload interrotto: si riprova dall'attesa
            }
            delay(2);
            break;

        default:
            break;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Caricamento / Salvataggio stazioni
// ─────────────────────────────────────────────────────────────────────────────
bool loadStations() {
    bool caricamentoRiuscito = false;

    // 2. TENTATIVO DI LETTURA DA FLASH
    if (LittleFS.exists("/stations.json")) {
        File f = LittleFS.open("/stations.json", "r");
        if (f) {
            JsonDocument doc;
            DeserializationError err = deserializeJson(doc, f);
            f.close();

            if (!err) {
                JsonArray arr = doc["stations"].as<JsonArray>();
                // Verifichiamo che l'array esista e non sia vuoto
                if (!arr.isNull() && arr.size() > 0) {
                    stations.clear();
                    stations.reserve(arr.size());

                    for (JsonObject s : arr) {
                        stations.push_back({
                            s["name"].as<String>(),
                            s["url"].as<String>(),
                            s["nameLang"] | "it"
                        });
                    }

                    logSuSeriale(F("[STATIONS] Caricate %d stazioni da LittleFS\n"), stations.size());
                    caricamentoRiuscito = true;
                }
            } else {
                logSuSeriale(F("[STATIONS] Errore nel parsing del JSON: %s\n"), err.c_str());
            }
        }
    }

    // 3. SE LA LETTURA È ANDATA A BUON FINE
    if (caricamentoRiuscito) {
        return true;
    }

    // 4. FALLBACK (File non trovato, vuoto o corrotto)
    logSuSeriale(F("[STATIONS] File /stations.json assente o non valido. Inizializzazione stazioni predefinite...\n"));

    stations.clear();
    stations.push_back({"Radio Deejay", "http://streamcdnb1-4c4b867c89244861ac216426883d1ad0.msvdn.net/radiodeejay/radiodeejay/play1.m3u8", "en"});
    stations.push_back({"Controradio", "https://s4.yesstreaming.net:17199/stream", "it"});
    stations.push_back({"Virgin Radio", "http://icy.unitedradio.it/Virgin.mp3", "en"});
    stations.push_back({"Mitology", "http://onair15.xdevel.com:9120/;stream.mp3", "en"});
    stations.push_back({"BBC World Service", "http://stream.live.vc.bbcmedia.co.uk/bbc_world_service", "en"});
    stations.push_back({"Virgin Rock 80", "http://icy.unitedradio.it/VirginRock80.mp3", "en"});
    stations.push_back({"Virgin Rock 90", "http://icy.unitedradio.it/Virgin_03.mp3", "en"});
    stations.push_back({"Virgin Classic Rock", "http://icy.unitedradio.it/VirginRockClassics.mp3", "en"});
    stations.push_back({"Deejay 80", "http://streamcdnf25-4c4b867c89244861ac216426883d1ad0.msvdn.net/webradio/deejay80/live.m3u8", "en"});
    stations.push_back({"On The Road", "http://streamcdnm5-4c4b867c89244861ac216426883d1ad0.msvdn.net/webradio/deejayontheroad/live.m3u8", "en"});
    stations.push_back({"Tropical Pizza", "http://streamcdnm12-4c4b867c89244861ac216426883d1ad0.msvdn.net/webradio/deejaytropicalpizza/live.m3u8", "it"});
    stations.push_back({"RTL 102.5", "https://dd782ed59e2a4e86aabf6fc508674b59.msvdn.net/live/S97044836/tbbP8T1ZRPBL/playlist_audio.m3u8", "it"});
    stations.push_back({"Radio 105", "http://icecast.unitedradio.it/Radio105.mp3", "it"});
    stations.push_back({"Subasio", "http://icy.unitedradio.it/Subasio.mp3", "it"});
    stations.push_back({"M2O", "http://streamcdnf26-4c4b867c89244861ac216426883d1ad0.msvdn.net/radiom2o/radiom2o/play1.m3u8", "it"});

    // Salva le stazioni di default su memoria flash per i successivi riavvii
    return saveStationsToFS();
}

bool saveStationsToFS() {
    JsonDocument doc;
    JsonArray arr = doc["stations"].to<JsonArray>();
    for (const auto& s : stations) {
        JsonObject obj = arr.add<JsonObject>();
        obj["name"] = s.name;
        obj["url"] = s.url;
        obj["nameLang"] = s.nameLang;
    }

    return writeJsonAtomic("/stations.json", doc);
}

String jsonEscape(const String& s) {
    String out;
    out.reserve(s.length());
    for (size_t i = 0; i < s.length(); i++) {
        char c = s[i];
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '`':  out += "\\`";  break;
            case '\n': out += "\\n";  break;
            case '\r': break;
            case '<': out += "\\u003c"; break;
            default:   out += c;
        }
    }
    return out;
}

// ─────────────────────────────────────────────────────────────────────────────
// Gestori WebServer dedicati alla modifica delle stazioni
// ─────────────────────────────────────────────────────────────────────────────
void handleManageStations() {
    String stationsJson = "[";
    for (size_t i = 0; i < stations.size(); i++) {
        stationsJson += "{\"name\":\"" + jsonEscape(stations[i].name) + "\",\"url\":\"" + jsonEscape(stations[i].url) + "\",\"lang\":\"" + jsonEscape(stations[i].nameLang) + "\"}";
        if (i < stations.size() - 1) stationsJson += ",";
    }
    stationsJson += "]";

    String presetsJson = "[";
    for (int i = 0; i < NUM_PRESETS; i++) {
        presetsJson += "{\"name\":\"" + jsonEscape(audioPresets[i].name) + "\",\"low\":" + String(audioPresets[i].low, 1) + ",\"mid\":" + String(audioPresets[i].mid, 1) + ",\"high\":" + String(audioPresets[i].high, 1) + "}";
        if (i < NUM_PRESETS - 1) presetsJson += ",";
    }
    presetsJson += "]";

    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "text/html", "");

    server.sendContent(R"raw(<!DOCTYPE html>
<html lang='it'>
<head>
    <meta charset='UTF-8'>
    <meta name='viewport' content='width=device-width, initial-scale=1.0, user-scalable=no'>
    <title>Gestione Web Radio</title>
    <style>
        * { box-sizing: border-box; margin: 0; padding: 0; font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif; }
        body { background-color: #f4f5f7; color: #212529; padding: 16px; display: flex; flex-direction: column; align-items: center; }
        .phone-wrapper { width: 100%; max-width: 480px; display: flex; flex-direction: column; gap: 16px; }
        h2 { font-size: 1.4rem; color: #1e293b; text-align: center; margin: 8px 0; display: flex; align-items: center; justify-content: center; gap: 8px; }
        h3 { font-size: 1.1rem; color: #334155; margin-bottom: 12px; border-bottom: 2px solid #e2e8f0; padding-bottom: 6px; }
        .card { background: #ffffff; border-radius: 12px; padding: 16px; box-shadow: 0 4px 12px rgba(0,0,0,0.05); border: 1px solid #e2e8f0; }
        label { display: block; font-size: 0.85rem; font-weight: 600; color: #64748b; margin-bottom: 4px; text-transform: uppercase; }
        input[type="text"], input[type="password"] { width: 100%; padding: 12px; margin-bottom: 14px; border: 1px solid #cbd5e1; border-radius: 8px; font-size: 1rem; background-color: #f8fafc; -webkit-appearance: none; }

        button, .btn { display: inline-flex; align-items: center; justify-content: center; width: 100%; padding: 14px; border: none; border-radius: 8px; font-size: 1rem; font-weight: 600; cursor: pointer; text-decoration: none; }
        button:active, .btn:active { transform: scale(0.98); }
        .btn-blue { background-color: #3b82f6; color: white; }
        .btn-green { background-color: #10b981; color: white; box-shadow: 0 4px 6px rgba(16,185,129,0.2); }
        .btn-orange { background-color: #f59e0b; color: white; padding: 8px 12px; font-size: 0.85rem; border-radius: 6px; width: auto; }
        .btn-red { background-color: #ef4444; color: white; padding: 8px 12px; font-size: 0.85rem; border-radius: 6px; width: auto; }
        .btn-cancel { background-color: #94a3b8; color: white; margin-top: -6px; margin-bottom: 12px; padding: 10px; font-size: 0.9rem; }
        .station-item { display: flex; align-items: center; justify-content: space-between; padding: 12px 0; border-bottom: 1px solid #f1f5f9; gap: 12px; }
        .station-item:last-child { border-bottom: none; }
        .station-info { display: flex; flex-direction: column; gap: 2px; min-width: 0; flex-grow: 1; }
        .station-name { font-weight: 600; font-size: 1rem; color: #1e293b; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
        .station-details { font-size: 0.8rem; color: #64748b; display: flex; align-items: center; gap: 6px; }
        .lang-badge { background-color: #e2e8f0; color: #475569; padding: 2px 6px; border-radius: 4px; font-weight: bold; font-size: 0.75rem; text-transform: uppercase; }
        .badge-warn { background-color: #fef3c7; color: #92400e; }
        .check { display: flex; align-items: center; gap: 8px; font-size: 0.9rem; color: #475569; margin-bottom: 14px; text-transform: none; font-weight: 400; }
        .check input { width: 18px; height: 18px; }
        #rb-status { font-size: 0.85rem; color: #64748b; margin-top: 10px; min-height: 1.2em; }
        #rb-status.err { color: #b91c1c; }
        .station-url { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; max-width: 140px; }
        .action-buttons { display: flex; gap: 6px; flex-shrink: 0; }
        #empty-label { text-align: center; color: #94a3b8; padding: 20px 0; font-style: italic; }
        .preset-row { display: flex; align-items: center; gap: 8px; padding: 10px 0; border-bottom: 1px solid #f1f5f9; }
        .preset-row:last-child { border-bottom: none; }
        .preset-name { flex: 0 0 96px; font-weight: 600; font-size: 0.85rem; color: #1e293b; }
        .preset-fields { display: flex; gap: 6px; flex-grow: 1; }
        .preset-field { display: flex; flex-direction: column; gap: 2px; flex: 1; }
        .preset-field span { font-size: 0.65rem; font-weight: 600; color: #94a3b8; text-align: center; text-transform: uppercase; }
        .preset-field input { width: 100%; padding: 8px 4px; border: 1px solid #cbd5e1; border-radius: 6px; font-size: 0.9rem; text-align: center; background-color: #f8fafc; -webkit-appearance: none; }
        .fw-footer { text-align: center; font-size: 0.75rem; color: #94a3b8; margin-top: 8px; padding: 8px 0; font-weight: 500; }
    </style>
</head>
<body>
<div class='phone-wrapper'>
    <h2>📻 Gestione Web Radio</h2>
    
    <div class='card'>
        <h3>⚙️ Cambia Rete WiFi (Opzionale)</h3>
        <form action='/save' method='POST'>
            <label for='ssid'>Nuovo SSID</label>
            <input type='text' id='ssid' name='ssid' placeholder='Lascia vuoto per non cambiare' autocomplete='off'>
            <label for='password'>Nuova Password</label>
            <input type='password' id='password' name='password' placeholder='Lascia vuoto per non cambiare'>
            <button type='submit' class='btn btn-blue' style='padding: 10px; font-size: 0.9rem; background-color: #475569;'>🔄 Aggiorna solo WiFi e Riavvia</button>
        </form>
    </div>

    <div class='card'>
        <h3>🔎 Cerca su radio-browser</h3>
        <form id='rb-form'>
            <label for='rb-q'>Nome</label>
            <input type='text' id='rb-q' placeholder='es. virgin rock' autocomplete='off'>

            <label for='rb-cc'>Paese (codice, opzionale)</label>
            <input type='text' id='rb-cc' placeholder='es. IT' maxlength='2' autocomplete='off'>

            <button type='submit' id='rb-btn' class='btn btn-blue'>Cerca</button>
        </form>
        <div id='rb-status'></div>
        <div id='rb-results'></div>
    </div>

    <div class='card'>
        <h3 id='form-title'>➕ Nuova Radio</h3>
        <form id='add-form' action='/add' method='POST'>
            <input type='hidden' name='edit_id' id='edit-id' value=''>
            <label for='name'>Nome Stazione</label>
            <input type='text' id='name' name='name' required placeholder='es. Radio Capital' autocomplete='off'>
            
            <label for='url'>URL Stream</label>
            <input type='text' id='url' name='url' required placeholder='es. http://...' autocomplete='off'>
            
            <label for='lang'>Lingua pronuncia nome stazione</label>
            <input type='text' id='lang' name='lang' value='it' required autocomplete='off'>
            
            <button type='submit' id='submit-btn' class='btn btn-blue'>Aggiungi Stazione</button>
        </form>
        <button id='cancel-btn' class='btn btn-cancel' style='display: none;' onclick='resetForm()'>Annulla Modifica</button>
    </div>

    <div class='card'>
        <h3>📜 Stazioni in Memoria</h3>
        <div id='stations-list'></div>
    </div>

    <div class='card'>
        <h3>🎛️ Modifica Preset EQ</h3>
        <form id='presets-form' action='/savepresets' method='POST'>
            <div id='presets-list'></div>
            <button type='submit' class='btn btn-blue' style='margin-top: 10px;'>Salva Preset</button>
        </form>
        <a href='/resetpresets' class='btn btn-cancel' style='margin-top: 10px; display: block; text-align: center; text-decoration: none;' onclick='return confirm("Ripristinare i valori di fabbrica di tutti i preset?")'>Ripristina Default</a>
    </div>

    <div style='margin-top: 8px;'>
        <form action='/save' method='POST'>
            <button type='submit' class='btn btn-green'>💾 Salva ed Esci (Riavvia)</button>
        </form>
    </div>
<div class='fw-footer'>
)raw");
    server.sendContent("Firmware Versione: " + String(FW_VERSION));

    server.sendContent(R"raw(
        </div>
    </div>
    )raw");
    server.sendContent("\n<script>\nlet stations = " + stationsJson + ";\nlet presets = " + presetsJson + ";\n");

    server.sendContent(R"raw(
    // ── Ricerca su radio-browser ──────────────────────────────────────────────
    // Eseguita dal browser del telefono, non dall'ESP32: serve internet sul telefono,
    // quindi non funziona in modalità AP (ESPRetroRadio_Setup).
    const RB_FALLBACK = [
        'https://de1.api.radio-browser.info',
        'https://de2.api.radio-browser.info',
        'https://nl1.api.radio-browser.info',
        'https://at1.api.radio-browser.info'
    ];
    const RB_TIMEOUT_MS = 6000;
    let rbBase = null;

    // Paese → lingua TTS, usata solo se l'API non fornisce languagecode
    const CC2LANG = { IT:'it', GB:'en', US:'en', IE:'en', AU:'en', CA:'en',
                      DE:'de', AT:'de', CH:'de', FR:'fr', ES:'es', PT:'pt', NL:'nl' };

    // fetch JSON con timeout (evita attese infinite se non c'è internet)
    async function rbFetch(url) {
        const ctrl = new AbortController();
        const t = setTimeout(() => ctrl.abort(), RB_TIMEOUT_MS);
        try {
            const r = await fetch(url, { signal: ctrl.signal });
            if (!r.ok) throw new Error('HTTP ' + r.status);
            return await r.json();
        } finally {
            clearTimeout(t);
        }
    }

    // Sceglie un mirror a caso dalla lista ufficiale; se fallisce usa quelli di riserva
    async function rbPickServer() {
        if (rbBase) return rbBase;
        try {
            const list = await rbFetch('https://all.api.radio-browser.info/json/servers');
            // Teniamo solo hostname del dominio radio-browser.info (la lista arriva da rete)
            const names = list.map(s => s.name).filter(n => /^[a-z0-9.-]+\.radio-browser\.info$/i.test(n || ''));
            if (names.length) {
                rbBase = 'https://' + names[Math.floor(Math.random() * names.length)];
                return rbBase;
            }
        } catch (e) {
            console.warn('Discovery server fallita:', e.message);
        }
        rbBase = RB_FALLBACK[0];
        return rbBase;
    }

    // Ricerca per nome con failover sui mirror
    async function rbSearch(name, countryCode) {
        const p = new URLSearchParams({
            name: name,
            limit: '60',          // più del necessario: poi filtriamo lato client
            hidebroken: 'true',
            order: 'clickcount',
            reverse: 'true'
        });
        if (countryCode) p.set('countrycode', countryCode.toUpperCase());

        const first = await rbPickServer();
        const bases = [first, ...RB_FALLBACK.filter(b => b !== first)];
        let lastErr;
        for (const base of bases) {
            try {
                const res = await rbFetch(base + '/json/stations/search?' + p.toString());
                rbBase = base;    // ricordiamo il mirror che funziona
                return res;
            } catch (e) {
                console.warn('Mirror ' + base + ' non risponde:', e.message);
                lastErr = e;
            }
        }
        throw lastErr;
    }

    // Filtro: stream risolto presente, controllato OK, e (opzionale) solo MP3/AAC non-HLS
    function rbIsUsable(s, onlyDirect) {
        if (!s.url_resolved) return false;
        if (s.lastcheckok !== 1) return false;
        if (onlyDirect) {
            if (s.hls === 1) return false;
            const codec = (s.codec || '').toUpperCase();
            if (codec !== 'MP3' && codec !== 'AAC' && codec !== 'AAC+') return false;
        }
        return true;
    }

    // Lingua TTS: languagecode dell'API se di 2 lettere, altrimenti dal paese, altrimenti 'it'
    function rbGuessLang(s) {
        const lc = (s.languagecode || '').split(',')[0].trim().toLowerCase();
        if (/^[a-z]{2}$/.test(lc)) return lc;
        return CC2LANG[(s.countrycode || '').toUpperCase()] || 'it';
    }

    // Render risultati (solo textContent: i dati arrivano da terzi, mai innerHTML)
    function rbRenderResults(list) {
        const box = document.getElementById('rb-results');
        box.innerHTML = '';
        if (list.length === 0) {
            const e = document.createElement('div');
            e.id = 'empty-label';
            e.textContent = 'Nessun risultato utilizzabile';
            box.appendChild(e);
            return;
        }
        list.forEach((s) => {
            const item = document.createElement('div');
            item.className = 'station-item';

            const info = document.createElement('div');
            info.className = 'station-info';

            const nameEl = document.createElement('span');
            nameEl.className = 'station-name';
            nameEl.textContent = (s.name || '').trim();
            nameEl.title = s.url_resolved;

            const details = document.createElement('span');
            details.className = 'station-details';
            const addBadge = (txt, warn) => {
                const b = document.createElement('span');
                b.className = 'lang-badge' + (warn ? ' badge-warn' : '');
                b.textContent = txt;
                details.appendChild(b);
            };
            if (s.countrycode) addBadge(s.countrycode);
            addBadge((s.codec || '?') + (s.bitrate ? ' ' + s.bitrate + 'k' : ''));
            const https = s.url_resolved.toLowerCase().startsWith('https://');
            addBadge(https ? 'https' : 'http', https);   // https = più RAM/CPU sull'ESP32
            if (s.hls === 1) addBadge('HLS', true);

            info.appendChild(nameEl);
            info.appendChild(details);

            const useBtn = document.createElement('button');
            useBtn.className = 'btn btn-orange';
            useBtn.textContent = 'Usa';
            useBtn.onclick = () => rbUseStation(s);

            item.appendChild(info);
            item.appendChild(useBtn);
            box.appendChild(item);
        });
    }

    // Precompila il form "Nuova Radio" (poi si conferma con il submit esistente → /add)
    function rbUseStation(s) {
        resetForm();   // esce da un'eventuale modifica in corso: è sempre una nuova stazione
        document.getElementById('name').value = (s.name || '').trim();
        document.getElementById('url').value  = s.url_resolved;
        document.getElementById('lang').value = rbGuessLang(s);
        document.getElementById('add-form').scrollIntoView({ behavior: 'smooth' });
    }

    function rbSetStatus(msg, isErr) {
        const el = document.getElementById('rb-status');
        el.textContent = msg;
        el.className = isErr ? 'err' : '';
    }

    document.getElementById('rb-form').addEventListener('submit', async (ev) => {
        ev.preventDefault();
        const q  = document.getElementById('rb-q').value.trim();
        const cc = document.getElementById('rb-cc').value.trim();
        if (q.length < 2) { rbSetStatus('Scrivi almeno 2 caratteri', true); return; }

        const btn = document.getElementById('rb-btn');
        btn.disabled = true;
        rbSetStatus('Ricerca in corso...');
        try {
            const raw = await rbSearch(q, cc);
            const usable = raw.filter(s => rbIsUsable(s, false)).slice(0, 25);
            rbRenderResults(usable);
            rbSetStatus(raw.length + ' trovate, ' + usable.length + ' utilizzabili');
        } catch (e) {
            rbSetStatus('Ricerca non riuscita: serve internet sul telefono (non disponibile in modalità AP).', true);
        } finally {
            btn.disabled = false;
        }
    });

    function renderStations() {
        const listDiv = document.getElementById('stations-list');
        listDiv.innerHTML = '';
        if (stations.length === 0) {
            listDiv.innerHTML = '<div id="empty-label">Nessuna radio in memoria</div>';
            return;
        }
        stations.forEach((station, index) => {
            const item = document.createElement('div');
            item.className = 'station-item';

            const info = document.createElement('div');
            info.className = 'station-info';
            const nameEl = document.createElement('span');
            nameEl.className = 'station-name';
            nameEl.textContent = station.name;
            const details = document.createElement('span');
            details.className = 'station-details';
            const badge = document.createElement('span');
            badge.className = 'lang-badge';
            badge.textContent = station.lang;
            const urlEl = document.createElement('span');
            urlEl.className = 'station-url';
            urlEl.title = station.url;
            urlEl.textContent = station.url;
            details.appendChild(badge);
            details.appendChild(urlEl);
            info.appendChild(nameEl);
            info.appendChild(details);

            const actions = document.createElement('div');
            actions.className = 'action-buttons';
            const editBtn = document.createElement('button');
            editBtn.className = 'btn btn-orange';
            editBtn.textContent = 'Modifica';
            editBtn.onclick = () => startEdit(index);
            const delBtn = document.createElement('a');
            delBtn.className = 'btn btn-red';
            delBtn.href = '/delete?id=' + index;
            delBtn.textContent = 'Elimina';
            delBtn.onclick = () => confirm('Eliminare "' + station.name + '"?');
            actions.appendChild(editBtn);
            actions.appendChild(delBtn);

            item.appendChild(info);
            item.appendChild(actions);
            listDiv.appendChild(item);
        });
    }

    function renderPresets() {
        const listDiv = document.getElementById('presets-list');
        listDiv.innerHTML = '';
        presets.forEach((preset, index) => {
            const row = document.createElement('div');
            row.className = 'preset-row';

            const nameEl = document.createElement('span');
            nameEl.className = 'preset-name';
            nameEl.textContent = preset.name;
            row.appendChild(nameEl);

            const fields = document.createElement('div');
            fields.className = 'preset-fields';

            ['low', 'mid', 'high'].forEach((band) => {
                const field = document.createElement('div');
                field.className = 'preset-field';
                const label = document.createElement('span');
                label.textContent = band;
                const input = document.createElement('input');
                input.type = 'number';
                input.name = band + index;
                input.min = '-12';
                input.max = '12';
                input.step = '0.5';
                input.value = preset[band];
                field.appendChild(label);
                field.appendChild(input);
                fields.appendChild(field);
            });

            row.appendChild(fields);
            listDiv.appendChild(row);
        });
    }

    function startEdit(index) {
        const station = stations[index];
        document.getElementById('name').value = station.name;
        document.getElementById('url').value = station.url;
        document.getElementById('lang').value = station.lang;
        document.getElementById('edit-id').value = index;

        document.getElementById('form-title').innerText = "✏️ Modifica Radio";
        document.getElementById('submit-btn').innerText = "Aggiorna Stazione";
        document.getElementById('submit-btn').className = "btn btn-orange";
        document.getElementById('cancel-btn').style.display = "block";
        window.scrollTo({ top: 0, behavior: 'smooth' });
    }

    function resetForm() {
        document.getElementById('name').value = '';
        document.getElementById('url').value = '';
        document.getElementById('lang').value = 'it';
        document.getElementById('edit-id').value = '';

        document.getElementById('form-title').innerText = "➕ Nuova Radio";
        document.getElementById('submit-btn').innerText = "Aggiungi Stazione";
        document.getElementById('submit-btn').className = "btn btn-blue";
        document.getElementById('cancel-btn').style.display = "none";
    }

    renderStations();
    renderPresets();
</script>
</body>
</html>
)raw");

    server.sendContent("");
}

void handleAddStation() {
    if (server.hasArg("name") && server.hasArg("url") && server.hasArg("lang")) {
        String name = server.arg("name");
        String url = server.arg("url");
        String lang = server.arg("lang");
        String editIdStr = server.arg("edit_id");

        if (!editIdStr.isEmpty()) {
            int editId = editIdStr.toInt();
            if (editId >= 0 && editId < (int)stations.size()) {
                stations[editId] = {name, url, lang};
            }
        } else {
            stations.push_back({name, url, lang});
        }

        saveStationsToFS();

        server.sendHeader("Location", "/");
        server.send(303, "text/plain", "Redirecting...");
    } else {
        server.send(400, "text/plain", "Bad Request");
    }
}

void handleDeleteStation() {
    if (server.hasArg("id")) {
        int id = server.arg("id").toInt();
        if (id >= 0 && id < (int)stations.size()) {
            stations.erase(stations.begin() + id);
            saveStationsToFS();
        }
        server.sendHeader("Location", "/");
        server.send(303, "text/plain", "Redirecting...");
    } else {
        server.send(400, "text/plain", "Bad Request");
    }
}

void handleSavePresets() {
    for (int i = 0; i < NUM_PRESETS; i++) {
        String iStr = String(i);
        if (server.hasArg("low" + iStr))  audioPresets[i].low  = clampEq(server.arg("low"  + iStr).toFloat());
        if (server.hasArg("mid" + iStr))  audioPresets[i].mid  = clampEq(server.arg("mid"  + iStr).toFloat());
        if (server.hasArg("high" + iStr)) audioPresets[i].high = clampEq(server.arg("high" + iStr).toFloat());
    }

    savePresetsToFS();

    // Se il preset appena modificato è quello attivo, applichiamo subito le nuove curve
    if (currentPresetIdx >= 0 && currentPresetIdx < NUM_PRESETS) {
        applyPreset(currentPresetIdx);
    }

    server.sendHeader("Location", "/");
    server.send(303, "text/plain", "Redirecting...");
}

void handleResetPresets() {
    for (int i = 0; i < NUM_PRESETS; i++) {
        audioPresets[i].low  = defaultAudioPresets[i].low;
        audioPresets[i].mid  = defaultAudioPresets[i].mid;
        
        audioPresets[i].high = defaultAudioPresets[i].high;
    }

    savePresetsToFS();

    if (currentPresetIdx >= 0 && currentPresetIdx < NUM_PRESETS) {
        applyPreset(currentPresetIdx);
    }

    server.sendHeader("Location", "/");
    server.send(303, "text/plain", "Redirecting...");
}

// ─────────────────────────────────────────────────────────────────────────────
// Debug log
// ─────────────────────────────────────────────────────────────────────────────
void logSuSeriale(const __FlashStringHelper *frmt, ...) {
#ifdef DEBUGGAME
    va_list args;
    va_start(args, frmt);
    static const uint MSG_BUF_SIZE = 256;
    char msg_buf[MSG_BUF_SIZE] = {0};
    vsnprintf_P(msg_buf, MSG_BUF_SIZE, (const char *)frmt, args);
    Serial.print(msg_buf);
    va_end(args);
#endif
}