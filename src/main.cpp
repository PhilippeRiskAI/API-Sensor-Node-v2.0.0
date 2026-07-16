#include <Wire.h>
#include <BH1750.h>
#include <Adafruit_Sensor.h>
#include "Adafruit_BME680.h"
#include <Adafruit_CCS811.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <PubSubClient.h>
#include <string.h>

#define SEALEVELPRESSURE_HPA (1013.25)

// ---------------------------------------------------------------------------
//  KONFIGURATION
// ---------------------------------------------------------------------------
const char* sensor_name = "SensorNode-Bathroom";
const char* ssid        = "dkz-826561";
const char* password    = "3Txt4efq5rol7rxk!";
const char* mqtt_broker = "192.168.1.105";
const int   mqtt_port   = 1883;
const char* mqtt_user   = "philippe";
const char* mqtt_pass   = "scbern10";
const char* mqtt_topic  = "home/sensor_node/bathroom";

const int motionPin     = 5;
const int RGB_RED_PIN   = 14;
const int RGB_GREEN_PIN = 13;
const int RGB_BLUE_PIN  = 12;

const int CH_RED   = 0;
const int CH_GREEN = 1;
const int CH_BLUE  = 2;
const int PWM_FREQ = 5000;
const int PWM_RES  = 8;

// ---------------------------------------------------------------------------
//  GLOBALE OBJEKTE
// ---------------------------------------------------------------------------
BH1750 lightMeter;
Adafruit_BME680 bme680;
Adafruit_CCS811 ccs;

WiFiClient wifiClient;
PubSubClient mqttClient(wifiClient);

volatile bool wifiActive = false;

struct SensorData {
    float lux         = 0.0f;
    float temperature = 0.0f;
    float humidity    = 0.0f;
    float pressure    = 0.0f;
    float altitude    = 0.0f;
    float gas         = 0.0f;
    float eco2        = 0.0f;
    float tvoc        = 0.0f;
    bool  motion      = false;
} sensorData;

char lastColor[8] = "";

// ---------------------------------------------------------------------------
//  ROLLING AVERAGE (60 Samples = 60 Sekunden Glättung)
// ---------------------------------------------------------------------------
template <size_t N>
struct RollingAvg {
    float samples[N] = {0};
    size_t index = 0;
    size_t count = 0;

    void add(float value) {
        samples[index] = value;
        index = (index + 1) % N;
        if (count < N) count++;
    }

    float get() const {
        if (count == 0) return 0.0f;
        float sum = 0.0f;
        for (size_t i = 0; i < count; i++) sum += samples[i];
        return sum / (float)count;
    }

    bool isReady() const { return count >= N; }
};

RollingAvg<60> avgLux;
RollingAvg<60> avgTemp;
RollingAvg<60> avgHum;
RollingAvg<60> avgPress;
RollingAvg<60> avgGas;
RollingAvg<60> avgEco2;
RollingAvg<60> avgTvoc;

// ---------------------------------------------------------------------------
//  RGB-LED HILFSFUNKTIONEN
// ---------------------------------------------------------------------------
void rgbOn() {
    ledcSetup(CH_RED,   PWM_FREQ, PWM_RES); ledcAttachPin(RGB_RED_PIN,   CH_RED);
    ledcSetup(CH_GREEN, PWM_FREQ, PWM_RES); ledcAttachPin(RGB_GREEN_PIN, CH_GREEN);
    ledcSetup(CH_BLUE,  PWM_FREQ, PWM_RES); ledcAttachPin(RGB_BLUE_PIN,  CH_BLUE);
}

void rgbOff() {
    ledcDetachPin(RGB_RED_PIN);
    ledcDetachPin(RGB_GREEN_PIN);
    ledcDetachPin(RGB_BLUE_PIN);
    pinMode(RGB_RED_PIN,   OUTPUT);
    pinMode(RGB_GREEN_PIN, OUTPUT);
    pinMode(RGB_BLUE_PIN,  OUTPUT);
    digitalWrite(RGB_RED_PIN,   HIGH);
    digitalWrite(RGB_GREEN_PIN, HIGH);
    digitalWrite(RGB_BLUE_PIN,  HIGH);
}

void setRGB(uint8_t r, uint8_t g, uint8_t b) {
    ledcWrite(CH_RED,   255 - r);
    ledcWrite(CH_GREEN, 255 - g);
    ledcWrite(CH_BLUE,  255 - b);
}

void updateStatusLED() {
    uint8_t r = 0, g = 0, b = 0;
    const char* colorName;

    if      (sensorData.tvoc < 500)  { r = 0;   g = 255; b = 0;  colorName = "green";  }
    else if (sensorData.tvoc < 1000) { r = 64;  g = 255; b = 0;  colorName = "y_grn";  }
    else if (sensorData.tvoc < 2500){ r = 255; g = 255; b = 0;  colorName = "yellow"; }
    else if (sensorData.tvoc < 4000){ r = 255; g = 165; b = 0;  colorName = "orange"; }
    else                            { r = 255; g = 0;   b = 0;  colorName = "red";    }

    if (strcmp(colorName, lastColor) != 0) {
        setRGB(r, g, b);
        strncpy(lastColor, colorName, sizeof(lastColor) - 1);
        lastColor[sizeof(lastColor) - 1] = '\0';
    }
}

// ---------------------------------------------------------------------------
//  START-ANIMATIONEN
// ---------------------------------------------------------------------------
void rainbowCycle(int waitMs) {
    rgbOn();
    for (int i = 0; i < 360; i++) {
        float rad = i * 3.14159 / 180.0;
        setRGB((uint8_t)(sin(rad)        * 127 + 128),
               (uint8_t)(sin(rad + 2.094) * 127 + 128),
               (uint8_t)(sin(rad + 4.188) * 127 + 128));
        delay(waitMs);
    }
}

void signalInitDone() {
    rgbOn();
    for (int i = 0; i < 3; i++) {
        for (int v = 0; v <= 255; v += 5) { setRGB(0, v, v); delay(10); }
        for (int v = 255; v >= 0; v -= 5) { setRGB(0, v, v); delay(10); }
    }
}

// ---------------------------------------------------------------------------
//  I2C SCANNER
// ---------------------------------------------------------------------------
void scanI2C() {
    Serial.println("\n[I2C] Scanning bus...");
    uint8_t count = 0;
    for (uint8_t addr = 1; addr < 127; addr++) {
        Wire.beginTransmission(addr);
        if (Wire.endTransmission() == 0) {
            Serial.printf("[I2C] Found device at 0x%02X\n", addr);
            count++;
        }
    }
    Serial.printf("[I2C] %u device(s) found\n", count);
}

// ---------------------------------------------------------------------------
//  WIFI / MQTT
// ---------------------------------------------------------------------------
static char payloadBuf[200];
static char clientIdBuf[32];

static void ftoa(char* out, float val, int prec) {
    dtostrf(val, 0, prec, out);
}

bool connectWiFiQuick() {
    WiFi.mode(WIFI_STA);
    WiFi.setHostname(sensor_name);
    WiFi.setAutoReconnect(false);
    WiFi.begin(ssid, password);

    Serial.print("[WiFi] Connecting");
    int attempts = 0;
    while (WiFi.status() != WL_CONNECTED && attempts < 40) {
        delay(250);
        Serial.print(".");
        attempts++;
    }
    Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("[WiFi] Connected, IP=%s  RSSI=%d\n",
                      WiFi.localIP().toString().c_str(), WiFi.RSSI());
        return true;
    }
    Serial.println("[WiFi] FAILED");
    return false;
}

void disconnectWiFi() {
    mqttClient.disconnect();
    wifiClient.stop();
    WiFi.disconnect(true, true);
    esp_wifi_stop();
    WiFi.mode(WIFI_OFF);
    delay(50);
    Serial.println("[WiFi] OFF");
}

// ---------------------------------------------------------------------------
//  SEND ON CHANGE LOGIK
// ---------------------------------------------------------------------------
bool dataChangedSignificantly(const SensorData& current, const SensorData& previous) {
    // Motion: immer sofort senden
    if (current.motion != previous.motion) return true;

    // Temperatur: > 0.3 °C
    if (fabs(current.temperature - previous.temperature) > 0.3f) return true;

    // Luftfeuchtigkeit: > 1.0 %
    if (fabs(current.humidity - previous.humidity) > 1.0f) return true;

    // Lux: > 5 Lux absolut oder > 10 % relativ
    float luxDiff = fabs(current.lux - previous.lux);
    if (luxDiff > 5.0f) return true;
    if (previous.lux > 0.0f && (luxDiff / previous.lux) > 0.10f) return true;

    // TVOC: > 50 ppb
    if (fabs(current.tvoc - previous.tvoc) > 50.0f) return true;

    // eCO2: > 100 ppm
    if (fabs(current.eco2 - previous.eco2) > 100.0f) return true;

    // Gas Resistance: > 1.0 kOhm
    if (fabs(current.gas - previous.gas) > 1.0f) return true;

    return false;
}

void publishData(bool force = false) {
    // Lokale Kopie der Sensordaten
    SensorData snap = sensorData;

    // Prüfen, ob sich genug geändert hat
    static SensorData lastSent = {};
    if (!force && !dataChangedSignificantly(snap, lastSent)) {
        Serial.println("[MQTT] No significant change, skip");
        return;
    }

    unsigned long uptimeMin = millis() / 60000UL;
    uint32_t freeHeap = ESP.getFreeHeap();

    char tStr[8], hStr[8], lStr[8], gStr[8];
    char eco2Str[8], tvocStr[8], upStr[16], heapStr[8];

    ftoa(tStr,   snap.temperature, 1);
    ftoa(hStr,   snap.humidity,    1);
    ftoa(lStr,   snap.lux,         1);
    ftoa(gStr,   snap.gas,         1);
    ftoa(eco2Str, snap.eco2,        0);
    ftoa(tvocStr, snap.tvoc,        0);
    snprintf(upStr, sizeof(upStr), "%lu", uptimeMin);
    ftoa(heapStr, freeHeap / 1024.0f, 1);

    int n = snprintf(payloadBuf, sizeof(payloadBuf),
        "{\"t\":%s,\"h\":%s,\"l\":%s,\"g\":%s,"
        "\"eco2\":%s,\"tvoc\":%s,\"m\":\"%s\",\"up\":%s,\"heap\":%s}",
        tStr, hStr, lStr, gStr,
        eco2Str, tvocStr,
        snap.motion ? "ON" : "OFF",
        upStr, heapStr);

    if (n < 0 || n >= (int)sizeof(payloadBuf)) {
        Serial.println("[MQTT] Payload truncated or error!");
    }

    bool ok = mqttClient.publish(mqtt_topic, payloadBuf);
    if (ok) {
        Serial.printf("[MQTT] Sent: %s\n", payloadBuf);
        lastSent = snap;
    } else {
        Serial.printf("[MQTT] Publish FAILED (len=%d, max=%d)\n",
                      strlen(payloadBuf), MQTT_MAX_PACKET_SIZE);
    }
}

// ---------------------------------------------------------------------------
//  MQTT TASK -- Sende nur bei Änderung oder alle 5 Min Heartbeat
// ---------------------------------------------------------------------------
void taskMQTT(void *parameter) {
    unsigned long lastRegularPublish = 0;
    const unsigned long heartbeatMs = 300000; // 5 Minuten
    bool lastMotionState = false;

    while (true) {
        unsigned long now = millis();
        bool shouldPublish = false;
        bool forcePublish  = false;

        // 1. Heartbeat alle 5 Minuten
        if (now - lastRegularPublish >= heartbeatMs) {
            shouldPublish = true;
            forcePublish  = true;
        }

        // 2. Motion-Change erkannt? Sofort publizieren!
        if (sensorData.motion != lastMotionState) {
            shouldPublish = true;
            forcePublish  = true;
            lastMotionState = sensorData.motion;
        }

        // 3. Regelmässige Prüfung auf signifikante Sensoränderungen (alle 60s)
        if (!shouldPublish && (now - lastRegularPublish >= 60000)) {
            shouldPublish = true;
        }

        if (shouldPublish) {
            wifiActive = true;

            bool wifiOk = connectWiFiQuick();
            if (wifiOk) {
                mqttClient.setServer(mqtt_broker, mqtt_port);

                unsigned long ms = millis();
                snprintf(clientIdBuf, sizeof(clientIdBuf), "%s-%lX", sensor_name, ms);

                bool mqttOk = (strlen(mqtt_user) > 0)
                              ? mqttClient.connect(clientIdBuf, mqtt_user, mqtt_pass)
                              : mqttClient.connect(clientIdBuf);

                if (mqttOk) {
                    publishData(forcePublish);
                } else {
                    Serial.printf("[MQTT] Connect failed, rc=%d\n", mqttClient.state());
                }
            }

            disconnectWiFi();
            wifiActive = false;
            lastRegularPublish = now;
        }

        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
}

// ---------------------------------------------------------------------------
//  SENSOR TASK
// ---------------------------------------------------------------------------
void taskSensors(void *parameter) {
    while (true) {
        float lux = lightMeter.readLightLevel();
        avgLux.add((lux < 0.0f) ? 0.0f : lux);
        sensorData.lux = avgLux.get();

        if (bme680.performReading()) {
            avgTemp.add(bme680.temperature - 10.0f);
            avgHum.add(bme680.humidity + 10.0f);
            avgPress.add(bme680.pressure / 100.0f);
            avgGas.add(bme680.gas_resistance / 1000.0f);

            sensorData.temperature = avgTemp.get();
            sensorData.humidity    = avgHum.get();
            sensorData.pressure    = avgPress.get();
            sensorData.gas         = avgGas.get();
            sensorData.altitude    = bme680.readAltitude(SEALEVELPRESSURE_HPA);
        }

        if (ccs.available()) {
            ccs.setEnvironmentalData((uint8_t)sensorData.humidity, sensorData.temperature);
            if (!ccs.readData()) {
                avgEco2.add((float)ccs.geteCO2());
                avgTvoc.add((float)ccs.getTVOC());
                sensorData.eco2 = avgEco2.get();
                sensorData.tvoc = avgTvoc.get();
            }
        }

        updateStatusLED();
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
}

// ---------------------------------------------------------------------------
//  MOTION TASK
// ---------------------------------------------------------------------------
void taskMotion(void *parameter) {
    pinMode(motionPin, INPUT);

    const TickType_t interval = pdMS_TO_TICKS(100);
    const unsigned long TRIGGER_MS = 3750;

    bool outMotion  = false;
    bool prevMotion = false;
    bool prevRaw    = false;
    unsigned long highMs = 0;
    uint8_t logTick = 0;

    while (true) {
        bool raw = digitalRead(motionPin);

        if (raw == HIGH) {
            highMs += 100;
        } else {
            highMs = 0;
        }

        if (!outMotion && highMs >= TRIGGER_MS) {
            outMotion = true;
            Serial.println("Motion ON");
        }

        if (outMotion && raw == LOW) {
            outMotion = false;
            Serial.println("Motion OFF");
        }

        if (outMotion != prevMotion) {
            prevMotion = outMotion;
            sensorData.motion = outMotion;
        }

        if (++logTick >= 10 || raw != prevRaw) {
            if (raw != prevRaw) prevRaw = raw;
            logTick = 0;
            Serial.printf("[MOTION] Pin=%s Ms=%lu\n",
                raw ? "HIGH" : "LOW", highMs);
        }

        vTaskDelay(interval);
    }
}

// ---------------------------------------------------------------------------
//  SETUP
// ---------------------------------------------------------------------------
void setup() {
    Serial.begin(9600);
    delay(500);
    Serial.println("\n[BOOT] Starting ESP32...");

    pinMode(motionPin, INPUT);

    rainbowCycle(25);

    Wire.begin(41, 42);
    scanI2C();

    if (lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE, 0x23)) {
        Serial.println("[SENSOR] BH1750 OK @ 0x23");
    } else if (lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE, 0x5C)) {
        Serial.println("[SENSOR] BH1750 OK @ 0x5C");
    } else {
        Serial.println("[SENSOR] BH1750 NOT FOUND");
    }

    if (!bme680.begin()) {
        Serial.println("[SENSOR] BME680 NOT FOUND");
    } else {
        bme680.setTemperatureOversampling(BME680_OS_8X);
        bme680.setHumidityOversampling(BME680_OS_2X);
        bme680.setPressureOversampling(BME680_OS_4X);
        bme680.setIIRFilterSize(BME680_FILTER_SIZE_3);
        bme680.setGasHeater(320, 150);
        Serial.println("[SENSOR] BME680 OK");
    }

    if (!ccs.begin()) {
        Serial.println("[SENSOR] CCS811 NOT FOUND");
    } else {
        Serial.println("[SENSOR] CCS811 OK");
    }

    signalInitDone();

    // WiFi initial komplett AUS
    WiFi.mode(WIFI_OFF);
    WiFi.disconnect(true, true);
    esp_wifi_stop();

    rgbOn();

    // Optimierte Task-Stacks
    xTaskCreatePinnedToCore(taskSensors, "Sensors", 4096, NULL, 2, NULL, 1);
    xTaskCreatePinnedToCore(taskMotion,  "Motion",  2048, NULL, 5, NULL, 1);
    xTaskCreatePinnedToCore(taskMQTT,    "MQTT",    4096, NULL, 3, NULL, 1);

    Serial.printf("[HEAP] Free: %u bytes (%.1f KB)\n",
                  ESP.getFreeHeap(), ESP.getFreeHeap() / 1024.0);
}

void loop() {
    // Alles läuft in Tasks
}
