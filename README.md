# API Sensor Node v2.0.0

Multi-Sensor-Umgebungsüberwachung mit ESP32-S3 für Home Assistant über MQTT.

## Überblick

Dieses Projekt liest mehrere Umgebungssensoren aus, berechnet gleitende Mittelwerte für stabile Werte und überträgt die Daten per MQTT an einen Broker. Der ESP32-S3 schaltet WiFi nur bei Bedarf ein, um Strom zu sparen, und zeigt die Luftqualität über eine RGB-Status-LED an.

## Features

- **Sensoren:** Temperatur, Luftfeuchtigkeit, Luftdruck, Helligkeit, Gaswiderstand, eCO₂, TVOC
- **Bewegungsmelder:** Sofortige Übertragung bei Statusänderung
- **Energiesparend:** WiFi nur für MQTT-Übertragungen aktiviert
- **Glättung:** Gleitender 60-Sekunden-Mittelwert für alle Sensordaten
- **Status-LED:** Farbcodierte TVOC-Anzeige (Grün → Gelb → Orange → Rot)
- **Heartbeat:** Alle 5 Minuten ein Forced-Publish, auch ohne Änderungen

## Hardware

| Komponente | Modell | I2C-Adresse | Notiz |
|------------|--------|-------------|-------|
| MCU | Adafruit Metro ESP32-S3 | — | PlatformIO Board `adafruit_metro_esp32s3` |
| Temperatur / Luftfeuchtigkeit / Druck / Gas | Adafruit BME680 | 0x77 (oder 0x76) | Luftqualitätssensor |
| Helligkeit | BH1750 | 0x23 (oder 0x5C) | Lux-Meter |
| eCO₂ / TVOC | Adafruit CCS811 | 0x5A | VOC-Sensor |
| PIR-Bewegungsmelder | — | GPIO 5 | Digitaler Eingang |
| RGB-LED | Common-Anode | GPIO 14/13/12 | Statusanzeige (PWM) |

## Software-Architektur

| Task | Core | Priorität | Stack | Funktion |
|------|------|-----------|-------|----------|
| `taskSensors` | 1 | 2 | 4096 | Sensoren auslesen & glätten (1 Hz) |
| `taskMotion`  | 1 | 5 | 2048 | PIR-Debouncing & Erkennung (10 Hz) |
| `taskMQTT`    | 1 | 3 | 4096 | WiFi ein/aus, MQTT-Publish bei Änderung |

## MQTT-Payload

Topic: `home/sensor_node/bathroom`

```json
{
  "t":    23.5,
  "h":    45.2,
  "l":    120.0,
  "g":    15.3,
  "eco2": 400,
  "tvoc": 150,
  "m":    "OFF",
  "up":   42,
  "heap": 123.5
}
```

| Feld | Bedeutung | Einheit |
|------|-----------|---------|
| `t`    | Temperatur            | °C |
| `h`    | Luftfeuchtigkeit      | %  |
| `l`    | Helligkeit            | lx |
| `g`    | Gaswiderstand         | kΩ |
| `eco2` | Äquivalenter CO₂      | ppm |
| `tvoc` | Total Volatile Organic Compounds | ppb |
| `m`    | Bewegung              | `ON` / `OFF` |
| `up`   | Uptime                | Minuten |
| `heap` | Freier Heap           | kB |

## Sende-Logik

Daten werden **nur gesendet**, wenn sich einer der folgenden Werte signifikant ändert:

- Temperatur: > 0.3 °C
- Luftfeuchtigkeit: > 1.0 %
- Helligkeit: > 5 lx oder > 10 %
- TVOC: > 50 ppb
- eCO₂: > 100 ppm
- Gaswiderstand: > 1.0 kΩ
- **Bewegung:** Sofort bei jeder Änderung

Unabhängig davon erfolgt alle 5 Minuten ein Heartbeat-Update.

## Status-LED (TVOC-Farbcodierung)

| TVOC | Farbe | Bedeutung |
|------|-------|-----------|
| < 500 ppb  | 🟢 Grün | Gut |
| < 1000 ppb | 🟡 Gelb-Grün | Akzeptabel |
| < 2500 ppb | 🟡 Gelb | Mässig |
| < 4000 ppb | 🟠 Orange | Schlecht |
| ≥ 4000 ppb | 🔴 Rot | Sehr schlecht |

## Home Assistant

Eine Beispiel-Konfiguration für MQTT-Sensoren liegt bei: [`homeassistant_mqtt.yaml`](homeassistant_mqtt.yaml)

## Kompilieren & Flashen

Mit [PlatformIO](https://platformio.org/):

```bash
pio run --target upload
```

Serial-Monitor:

```bash
pio device monitor --baud 9600
```

## Konfiguration

Netzwerk- und Sensor-Parameter sind direkt in [`src/main.cpp`](src/main.cpp) im Abschnitt **KONFIGURATION** anzupassen (SSID, Passwort, MQTT-Broker, Topic, Sensor-Name).

## Lizenz

MIT
