
/*
  ==========================================
          SMARTPOND IoT - VERSION 2.0
          ESP32 + FIREBASE REALTIME DB
  ==========================================

  Hardware:
  1. ESP32 DevKit
  2. DS18B20 Waterproof
  3. HC-SR04 Ultrasonic
  4. SG90 Servo
  5. LCD 16x2 I2C

  Features:
  - Temperature monitoring
  - Water level monitoring
  - Firebase Realtime Database
  - LCD monitoring
  - Manual fish feeder
*/

// ==========================================
// LIBRARIES
// ==========================================

#include "secrets.h"

#include <WiFi.h>
#include <Firebase.h>
#include <Wire.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <LiquidCrystal_I2C.h>

// ==========================================
// FIREBASE
// ==========================================

Firebase fb(REFERENCE_URL);

// ==========================================
// PIN CONFIGURATION
// ==========================================

// DS18B20
#define TEMP_PIN 4

// HC-SR04
#define TRIG_PIN 23
#define ECHO_PIN 19

// Servo
#define SERVO_PIN 18

// LCD I2C
#define LCD_SDA 21
#define LCD_SCL 22

// ==========================================
// SENSOR OBJECTS
// ==========================================

OneWire oneWire(TEMP_PIN);
DallasTemperature tempSensor(&oneWire);

LiquidCrystal_I2C lcd(0x27, 16, 2);

// ==========================================
// WATER LEVEL CONFIGURATION
// ==========================================

const float TANK_DEPTH_CM = 30.0;

// ==========================================
// SERVO CONFIGURATION
// ==========================================

const int SERVO_CLOSED_ANGLE = 0;
const int SERVO_OPEN_ANGLE = 60;

const int FEED_OPEN_MS = 700;

const int SERVO_FREQ = 50;
const int SERVO_RESOLUTION = 16;

// ==========================================
// GLOBAL VARIABLES
// ==========================================

float waterTemperature = NAN;
float waterDistance = NAN;
float waterLevelPercent = NAN;

String waterStatus = "NO ECHO";

int feedCount = 0;
int currentPage = 0;

unsigned long lastSensorRead = 0;
unsigned long lastLCDPage = 0;
unsigned long lastFirebaseReconnect = 0;

const unsigned long SENSOR_INTERVAL = 1500;
const unsigned long LCD_INTERVAL = 3000;
const unsigned long WIFI_RECONNECT_INTERVAL = 5000;

// ==========================================
// WIFI CONNECTION
// ==========================================

void connectWiFi() {

  Serial.println();
  Serial.print("Connecting to: ");
  Serial.println(WIFI_SSID);

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  while (WiFi.status() != WL_CONNECTED) {

    Serial.print("-");
    delay(500);

  }

  Serial.println();
  Serial.println("WiFi Connected!");

  Serial.print("IP Address: ");
  Serial.println(WiFi.localIP());
}

// ==========================================
// LCD HELPER
// ==========================================

void printLCDLine(int row, String message) {

  lcd.setCursor(0, row);

  if (message.length() > 16) {
    message = message.substring(0, 16);
  }

  lcd.print(message);

  for (int i = message.length(); i < 16; i++) {
    lcd.print(" ");
  }
}

// ==========================================
// SERVO CONTROL
// ESP32 Arduino Core 3.x
// ==========================================

void writeServoAngle(int angle) {

  angle = constrain(angle, 0, 180);

  int pulseWidth = map(angle, 0, 180, 500, 2400);

  uint32_t maxDuty = (1UL << SERVO_RESOLUTION) - 1;

  uint32_t duty = (uint32_t)(
    (pulseWidth / 20000.0) * maxDuty
  );

  ledcWrite(SERVO_PIN, duty);
}

// ==========================================
// FISH FEEDER
// ==========================================

void feedNow() {

  Serial.println();
  Serial.println("=== FISH FEEDER ===");

  printLCDLine(0, "FEEDING...");
  printLCDLine(1, "Please wait");

  writeServoAngle(SERVO_OPEN_ANGLE);

  delay(FEED_OPEN_MS);

  writeServoAngle(SERVO_CLOSED_ANGLE);

  delay(300);

  feedCount++;

  Serial.println("Feeding completed!");
  Serial.print("Total feeding: ");
  Serial.println(feedCount);

  printLCDLine(0, "FEED COMPLETE");
  printLCDLine(1, "Count: " + String(feedCount));

  delay(1000);

  Serial.println("==================");
}

// ==========================================
// ULTRASONIC DISTANCE
// MEDIAN OF 5 READINGS
// ==========================================

float readDistanceCM() {

  const int samplesCount = 5;

  float samples[samplesCount];

  int validSamples = 0;

  for (int i = 0; i < samplesCount; i++) {

    digitalWrite(TRIG_PIN, LOW);
    delayMicroseconds(3);

    digitalWrite(TRIG_PIN, HIGH);
    delayMicroseconds(10);

    digitalWrite(TRIG_PIN, LOW);

    unsigned long duration = pulseIn(
      ECHO_PIN,
      HIGH,
      30000UL
    );

    if (duration > 0) {

      float distance = duration * 0.0343 / 2.0;

      if (distance >= 2.0 && distance <= 400.0) {

        samples[validSamples] = distance;
        validSamples++;

      }
    }

    delay(40);
  }

  if (validSamples == 0) {
    return NAN;
  }

  // Sort samples

  for (int i = 0; i < validSamples - 1; i++) {

    for (int j = 0; j < validSamples - i - 1; j++) {

      if (samples[j] > samples[j + 1]) {

        float temp = samples[j];

        samples[j] = samples[j + 1];

        samples[j + 1] = temp;

      }
    }
  }

  return samples[validSamples / 2];
}

// ==========================================
// WATER LEVEL CALCULATION
// ==========================================

void calculateWaterLevel() {

  waterDistance = readDistanceCM();

  if (isnan(waterDistance)) {

    waterLevelPercent = NAN;

    waterStatus = "NO ECHO";

    return;
  }

  float waterHeight = TANK_DEPTH_CM - waterDistance;

  waterHeight = constrain(
    waterHeight,
    0.0,
    TANK_DEPTH_CM
  );

  waterLevelPercent =
    (waterHeight / TANK_DEPTH_CM) * 100.0;

  if (waterLevelPercent < 20.0) {

    waterStatus = "LOW";

  } else {

    waterStatus = "NORMAL";

  }
}

// ==========================================
// TEMPERATURE READING
// ==========================================

void readTemperature() {

  tempSensor.requestTemperatures();

  float temp = tempSensor.getTempCByIndex(0);

  Serial.print("[DS18B20 RAW] ");
  Serial.println(temp, 2);

  if (temp == DEVICE_DISCONNECTED_C) {

    waterTemperature = NAN;

    Serial.println("ERROR: SENSOR DISCONNECTED");

  }
  else if (temp < -55.0 || temp > 125.0) {

    waterTemperature = NAN;

    Serial.println("ERROR: INVALID TEMPERATURE");

  }
  else {

    waterTemperature = temp;

    if (temp == 85.0) {

      Serial.println("WARNING: CHECK SENSOR CONVERSION");

    } else {

      Serial.println("DS18B20: OK");

    }
  }
}

// ==========================================
// FIREBASE UPDATE
// ==========================================

void updateFirebase() {

  if (WiFi.status() != WL_CONNECTED) {

    Serial.println("[FIREBASE] WiFi disconnected!");

    return;
  }

  Serial.println();
  Serial.println("=== FIREBASE UPDATE ===");

  int responseCode;

  // --------------------------
  // TEMPERATURE
  // --------------------------

  if (!isnan(waterTemperature)) {

    responseCode = fb.setFloat(
      "SmartPond/sensor/suhu",
      waterTemperature
    );

    Serial.print("Temperature: ");
    Serial.println(responseCode);

  } else {

    Serial.println("Temperature: SKIPPED");

  }

  // --------------------------
  // WATER DISTANCE
  // --------------------------

  if (!isnan(waterDistance)) {

    responseCode = fb.setFloat(
      "SmartPond/sensor/jarak",
      waterDistance
    );

    Serial.print("Distance: ");
    Serial.println(responseCode);

  } else {

    Serial.println("Distance: SKIPPED");

  }

  // --------------------------
  // WATER LEVEL
  // --------------------------

  if (!isnan(waterLevelPercent)) {

    responseCode = fb.setFloat(
      "SmartPond/sensor/level_air",
      waterLevelPercent
    );

    Serial.print("Water Level: ");
    Serial.println(responseCode);

  } else {

    Serial.println("Water Level: SKIPPED");

  }

  // --------------------------
  // WATER STATUS
  // --------------------------

  responseCode = fb.setString(
    "SmartPond/sensor/status_air",
    waterStatus
  );

  Serial.print("Water Status: ");
  Serial.println(responseCode);

  Serial.println("=======================");
}

// ==========================================
// SENSOR MONITORING
// ==========================================

void updateSensors() {

  readTemperature();

  calculateWaterLevel();

  Serial.println();
  Serial.println("====== SMARTPOND DATA ======");

  Serial.print("Temperature: ");

  if (isnan(waterTemperature)) {
    Serial.println("ERROR");
  } else {
    Serial.print(waterTemperature, 2);
    Serial.println(" C");
  }

  Serial.print("Distance: ");

  if (isnan(waterDistance)) {
    Serial.println("NO ECHO");
  } else {
    Serial.print(waterDistance, 2);
    Serial.println(" cm");
  }

  Serial.print("Water Level: ");

  if (isnan(waterLevelPercent)) {
    Serial.println("UNKNOWN");
  } else {
    Serial.print(waterLevelPercent, 1);
    Serial.println("%");
  }

  Serial.print("Water Status: ");
  Serial.println(waterStatus);

  Serial.print("Feed Count: ");
  Serial.println(feedCount);

  Serial.println("============================");

  // Send sensor data to Firebase
  updateFirebase();
}

// ==========================================
// LCD DISPLAY PAGES
// ==========================================

void updateLCD() {

  switch (currentPage) {

    // PAGE 1: TEMPERATURE + LEVEL

    case 0:

      if (isnan(waterTemperature)) {

        printLCDLine(0, "Temp: ERROR");

      } else {

        printLCDLine(
          0,
          "Temp: " +
          String(waterTemperature, 1) +
          " C"
        );

      }

      if (isnan(waterLevelPercent)) {

        printLCDLine(1, "Level: UNKNOWN");

      } else {

        printLCDLine(
          1,
          "Level: " +
          String(waterLevelPercent, 0) +
          "%"
        );

      }

      break;

    // PAGE 2: DISTANCE + STATUS

    case 1:

      if (isnan(waterDistance)) {

        printLCDLine(0, "Dist: NO ECHO");

      } else {

        printLCDLine(
          0,
          "Dist: " +
          String(waterDistance, 1) +
          " cm"
        );

      }

      printLCDLine(
        1,
        "Water: " + waterStatus
      );

      break;

    // PAGE 3: FISH FEEDER

    case 2:

      printLCDLine(0, "Feeder: READY");

      printLCDLine(
        1,
        "Count: " + String(feedCount)
      );

      break;
  }
}

// ==========================================
// SERIAL COMMAND
// ==========================================

void checkSerialCommand() {

  while (Serial.available()) {

    char command = Serial.read();

    if (command == 'F' || command == 'f') {

      feedNow();

    }
  }
}

// ==========================================
// WIFI RECONNECTION
// ==========================================

void checkWiFiConnection() {

  if (WiFi.status() == WL_CONNECTED) {
    return;
  }

  if (millis() - lastFirebaseReconnect >=
      WIFI_RECONNECT_INTERVAL) {

    lastFirebaseReconnect = millis();

    Serial.println("[WIFI] Reconnecting...");

    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  }
}

// ==========================================
// SETUP
// ==========================================

void setup() {

  Serial.begin(115200);

  delay(1000);

  Serial.println();
  Serial.println("================================");
  Serial.println("       SMARTPOND IoT");
  Serial.println("       SYSTEM STARTING");
  Serial.println("================================");

  // --------------------------
  // WIFI
  // --------------------------

  connectWiFi();

  // --------------------------
  // TEMPERATURE SENSOR
  // --------------------------

  pinMode(TEMP_PIN, INPUT_PULLUP);

  tempSensor.begin();

  tempSensor.setWaitForConversion(true);

  tempSensor.setResolution(10);

  delay(1000);

  Serial.print("DS18B20 detected: ");

  Serial.println(tempSensor.getDeviceCount());

  // --------------------------
  // ULTRASONIC
  // --------------------------

  pinMode(TRIG_PIN, OUTPUT);

  pinMode(ECHO_PIN, INPUT);

  digitalWrite(TRIG_PIN, LOW);

  // --------------------------
  // LCD
  // --------------------------

  Wire.begin(LCD_SDA, LCD_SCL);

  lcd.init();

  lcd.backlight();

  printLCDLine(0, "SMARTPOND IoT");

  printLCDLine(1, "Initializing...");

  // --------------------------
  // SERVO
  // --------------------------

  bool servoReady = ledcAttach(
    SERVO_PIN,
    SERVO_FREQ,
    SERVO_RESOLUTION
  );

  if (servoReady) {

    writeServoAngle(SERVO_CLOSED_ANGLE);

    Serial.println("Servo: READY");

  } else {

    Serial.println("Servo: ERROR");

  }

  delay(1500);

  Serial.println("System initialized!");

  Serial.println("Type F to feed fish.");

  lcd.clear();

  // Initial sensor reading and Firebase update
  updateSensors();

  updateLCD();

  lastSensorRead = millis();
  lastLCDPage = millis();
}

// ==========================================
// MAIN LOOP
// ==========================================

void loop() {

  // Check WiFi connection
  checkWiFiConnection();

  // Manual fish feeding
  checkSerialCommand();

  // Read sensors and update Firebase
  if (millis() - lastSensorRead >= SENSOR_INTERVAL) {

    lastSensorRead = millis();

    updateSensors();

  }

  // Change LCD page every 3 seconds
  if (millis() - lastLCDPage >= LCD_INTERVAL) {

    lastLCDPage = millis();

    currentPage++;

    if (currentPage > 2) {
      currentPage = 0;
    }

    updateLCD();

  }
}
