// ==========================================
// LIBRARIES
// ==========================================

#include "secrets.h"
#include "SensorData.h"

#include <WiFi.h>
#include <Firebase.h>
#include <Wire.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <string.h>
#include <time.h>
#include <Adafruit_INA219.h>

// ==========================================
// FUNCTION PROTOTYPES
// ==========================================

SensorData getSensorSnapshot();

void updateFirebase(const SensorData &data);

void saveSensorHistory(const SensorData &data);

void updateOLED();

void checkFeedCommand();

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

// Servo SG90
#define SERVO_PIN 18

// OLED I2C
#define OLED_SDA 21
#define OLED_SCL 22

// ==========================================
// OLED CONFIGURATION
// ==========================================

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64

#define OLED_RESET -1
#define OLED_ADDRESS 0x3C

Adafruit_SSD1306 display(
  SCREEN_WIDTH,
  SCREEN_HEIGHT,
  &Wire,
  OLED_RESET
);

// ==========================================
// INA219 BATTERY MONITOR
// ==========================================

#define INA_SDA 2
#define INA_SCL 5

TwoWire INA_WIRE = TwoWire(1);

Adafruit_INA219 ina219;

// ==========================================
// BATTERY SOC CONFIGURATION
// ==========================================

// AGM 12V - estimasi SOC saat aki istirahat

float voltageTable[] = {
  11.80,
  11.90,
  12.00,
  12.10,
  12.20,
  12.30,
  12.40,
  12.50,
  12.60,
  12.70,
  12.80
};

int percentTable[] = {
  0, 10, 20, 30, 40, 50,
  60, 70, 80, 90, 100
};

// ==========================================
// BATTERY PERCENTAGE CALCULATION
// ==========================================

int getBatteryPercentage(float voltage) {

  if (voltage >= 12.80) return 100;
  if (voltage <= 11.80) return 0;

  for (int i = 0; i < 10; i++) {

    if (
      voltage >= voltageTable[i] &&
      voltage <= voltageTable[i + 1]
    ) {

      float ratio =
        (voltage - voltageTable[i]) /
        (voltageTable[i + 1] - voltageTable[i]);

      float percentage =
        percentTable[i] +
        ratio * (
          percentTable[i + 1] - percentTable[i]
        );

      return round(percentage);
    }
  }

  return 0;
}

// ==========================================
// SENSOR OBJECTS
// ==========================================

OneWire oneWire(TEMP_PIN);

DallasTemperature tempSensor(&oneWire);

// ==========================================
// WATER LEVEL CONFIGURATION
// ==========================================

// Kalibrasi berdasarkan posisi gabus
const float EMPTY_DISTANCE_CM = 30.0; // Air kosong
const float FULL_DISTANCE_CM = 7.0;  // Air penuh

// ==========================================
// SERVO CONFIGURATION
// ==========================================

const int SERVO_CLOSED_ANGLE = 0;
const int SERVO_OPEN_ANGLE = 58;

const unsigned long FEED_OPEN_MS = 300;

const int SERVO_FREQ = 50;
const int SERVO_RESOLUTION = 16;

bool servoReady = false;

// ==========================================
// INTERVAL CONFIGURATION
// ==========================================

const unsigned long SENSOR_INTERVAL = 1000;

const unsigned long FIREBASE_INTERVAL = 2000;

const unsigned long OLED_FRAME_INTERVAL = 50;

const unsigned long WIFI_RECONNECT_INTERVAL = 5000;

const unsigned long WIFI_STARTUP_TIMEOUT = 15000;

// ==========================================
// TASK CONFIGURATION
// ==========================================

// Target: ESP32 dual-core DevKit
// Core 0: Background tasks
// Core 1: Arduino loop / OLED animation

#define BACKGROUND_CORE 0

#define SENSOR_TASK_STACK 4096
#define FIREBASE_TASK_STACK 10240

#define SENSOR_TASK_PRIORITY 1
#define FIREBASE_TASK_PRIORITY 2

// Shared sensor data

SensorData sensorData = {
  NAN,
  NAN,
  NAN,
  NAN,
  0,
  "NO ECHO"
};

// ==========================================
// DATA SYNCHRONIZATION
// ==========================================

portMUX_TYPE sensorMux =
  portMUX_INITIALIZER_UNLOCKED;

// ==========================================
// GLOBAL VARIABLES
// ==========================================

unsigned long animationFrame = 0;

unsigned long lastOLEDFrame = 0;

unsigned long lastFirebaseReconnect = 0;

// ==========================================
// TASK HANDLES
// ==========================================

TaskHandle_t sensorTaskHandle = NULL;

TaskHandle_t firebaseTaskHandle = NULL;

// ==========================================
// HISTORY CONFIGURATION
// ==========================================

// Save history every 5 minutes
const unsigned long HISTORY_INTERVAL =
  5UL * 60UL * 1000UL;

unsigned long lastHistoryAttempt = 0;

bool historyAttempted = false;

bool ntpConfigured = false;

// ==========================================
// FEED NOW COMMAND (FROM APP)
// ==========================================

const unsigned long FEED_POLL_INTERVAL = 250;

volatile bool feedRequested = false;  // Firebase task -> loop
volatile bool feedBusy = false;       // loop sedang memberi pakan
volatile bool feedFinished = false;   // loop -> Firebase task (reset status)

// ==========================================
// GET SENSOR DATA SNAPSHOT
// ==========================================

SensorData getSensorSnapshot() {

  SensorData snapshot;

  portENTER_CRITICAL(&sensorMux);

  snapshot.temperature = sensorData.temperature;

  snapshot.distance = sensorData.distance;

  snapshot.level = sensorData.level;

  snapshot.batteryVoltage = sensorData.batteryVoltage;

  snapshot.batteryPercentage = sensorData.batteryPercentage;

  memcpy(
    snapshot.status,
    sensorData.status,
    sizeof(snapshot.status)
  );

  portEXIT_CRITICAL(&sensorMux);

  return snapshot;
}

// ==========================================
// OLED DRAWING FUNCTIONS
// ==========================================

// ==========================================
// HEADER
// ==========================================

void drawHeader(const char* title) {

  display.setTextSize(1);

  display.setTextColor(SSD1306_WHITE);

  // System name
  display.setCursor(2, 2);

  display.print(title);

  // WiFi status
  display.setCursor(99, 2);

  if (WiFi.status() == WL_CONNECTED) {

    display.print("WiFi");

    display.fillCircle(
      123,
      5,
      2,
      SSD1306_WHITE
    );

  } else {

    display.print("OFF");

    display.drawCircle(
      123,
      5,
      2,
      SSD1306_WHITE
    );
  }

  // Header separator
  display.drawFastHLine(
    0,
    11,
    SCREEN_WIDTH,
    SSD1306_WHITE
  );
}

// ==========================================
// LARGE FISH DRAWING
// ==========================================

void drawFish(
  int x,
  int y,
  bool facingRight,
  int tailPhase = 0
) {

  int tailOffset = tailPhase % 2;

  if (facingRight) {

    // Animated tail
    display.fillTriangle(
      x,
      y + 5,
      x - 6,
      y + tailOffset,
      x - 6,
      y + 10 - tailOffset,
      SSD1306_WHITE
    );

    // Fish body
    display.fillRoundRect(
      x - 2,
      y,
      19,
      10,
      4,
      SSD1306_WHITE
    );

    // Eye
    display.fillCircle(
      x + 12,
      y + 3,
      1,
      SSD1306_BLACK
    );

    // Gill
    display.drawLine(
      x + 7,
      y + 2,
      x + 9,
      y + 7,
      SSD1306_BLACK
    );

  } else {

    // Animated tail
    display.fillTriangle(
      x + 17,
      y + 5,
      x + 23,
      y + tailOffset,
      x + 23,
      y + 10 - tailOffset,
      SSD1306_WHITE
    );

    // Fish body
    display.fillRoundRect(
      x,
      y,
      18,
      10,
      4,
      SSD1306_WHITE
    );

    // Eye
    display.fillCircle(
      x + 4,
      y + 3,
      1,
      SSD1306_BLACK
    );

    // Gill
    display.drawLine(
      x + 8,
      y + 2,
      x + 10,
      y + 7,
      SSD1306_BLACK
    );
  }
}

// ==========================================
// SMALL FISH DRAWING
// ==========================================

void drawSmallFish(
  int x,
  int y,
  bool facingRight,
  int tailPhase
) {

  int tailY = tailPhase % 2;

  if (facingRight) {

    // Tail
    display.fillTriangle(
      x,
      y + 3,
      x - 4,
      y + tailY,
      x - 4,
      y + 6,
      SSD1306_WHITE
    );

    // Body
    display.fillRoundRect(
      x,
      y,
      14,
      7,
      3,
      SSD1306_WHITE
    );

    // Eye
    display.drawPixel(
      x + 10,
      y + 2,
      SSD1306_BLACK
    );

  } else {

    // Tail
    display.fillTriangle(
      x + 13,
      y + 3,
      x + 18,
      y + tailY,
      x + 18,
      y + 6,
      SSD1306_WHITE
    );

    // Body
    display.fillRoundRect(
      x,
      y,
      14,
      7,
      3,
      SSD1306_WHITE
    );

    // Eye
    display.drawPixel(
      x + 3,
      y + 2,
      SSD1306_BLACK
    );
  }
}

// ==========================================
// BUBBLE ANIMATION
// ==========================================

void drawBubbles(
  unsigned long frame,
  int startX,
  int spacing,
  int count
) {

  for (int i = 0; i < count; i++) {

    int x = startX + (i * spacing);

    int y = 62 -
      ((frame / 2 + i * 3) % 8);

    display.drawCircle(
      x,
      y,
      1,
      SSD1306_WHITE
    );
  }
}

// ==========================================
// AQUATIC PLANT ANIMATION
// ==========================================

void drawPlant(
  int x,
  unsigned long frame
) {

  int sway = (frame / 5) % 3;

  // Main stem
  display.drawLine(
    x,
    63,
    x + sway,
    57,
    SSD1306_WHITE
  );

  // Left leaf
  display.drawLine(
    x,
    61,
    x - 4 - sway,
    58,
    SSD1306_WHITE
  );

  // Right leaf
  display.drawLine(
    x + sway,
    60,
    x + 4 + sway,
    57,
    SSD1306_WHITE
  );

  // Small leaf
  display.drawPixel(
    x + 1,
    57,
    SSD1306_WHITE
  );
}

// ==========================================
// DASHBOARD AQUARIUM ANIMATION
// ==========================================

void drawDashboardAnimation() {

  // ----------------------------------
  // MOVING WATER WAVES
  // ----------------------------------

  for (int x = 0; x < SCREEN_WIDTH; x += 8) {

    int waveY = 62 +
      (((x / 8 + animationFrame / 3) % 2));

    display.drawPixel(
      x,
      waveY,
      SSD1306_WHITE
    );
  }

  // ----------------------------------
  // AQUATIC PLANTS
  // ----------------------------------

  drawPlant(
    5,
    animationFrame
  );

  drawPlant(
    120,
    animationFrame + 3
  );

  // ----------------------------------
  // MOVING BUBBLES
  // ----------------------------------

  drawBubbles(
    animationFrame,
    22,
    24,
    4
  );

  // ----------------------------------
  // SWIMMING FISH
  // ----------------------------------

  // Fish moves left and right
  unsigned long position =
    (animationFrame * 2UL) % 200UL;

  bool facingRight = position <= 100;

  int fishX;

  if (facingRight) {

    fishX = 6 + position;

  } else {

    fishX = 6 + (200 - position);
  }

  // Draw animated fish
  drawSmallFish(
    fishX,
    55,
    facingRight,
    animationFrame / 2
  );
}

// ==========================================
// STARTUP ANIMATION
// ==========================================

void showStartupAnimation() {

  for (int frame = 0; frame < 25; frame++) {

    display.clearDisplay();

    display.setTextColor(SSD1306_WHITE);

    // Title
    display.setTextSize(2);

    display.setCursor(15, 10);

    display.print("SMARTPOND");

    // Subtitle
    display.setTextSize(1);

    display.setCursor(31, 29);

    display.print("IoT MONITORING");

    // Swimming fish
    int fishX = (frame * 5) - 8;

    drawFish(
      fishX,
      40,
      true,
      frame
    );

    // Loading bar
    display.drawRoundRect(
      14,
      55,
      100,
      6,
      2,
      SSD1306_WHITE
    );

    display.fillRect(
      16,
      57,
      frame * 4,
      2,
      SSD1306_WHITE
    );

    display.display();

    delay(40);
  }
}

// ==========================================
// WIFI CONNECTION
// ==========================================

void connectWiFi() {

  Serial.println();

  Serial.print("Connecting to: ");

  Serial.println(WIFI_SSID);

  WiFi.mode(WIFI_STA);

  WiFi.setAutoReconnect(true);

  WiFi.begin(
    WIFI_SSID,
    WIFI_PASSWORD
  );

  unsigned long startTime = millis();

  int dots = 0;

  // Wait maximum 15 seconds
  while (
    WiFi.status() != WL_CONNECTED &&
    millis() - startTime < WIFI_STARTUP_TIMEOUT
  ) {

    Serial.print("-");

    display.clearDisplay();

    display.setTextSize(1);

    display.setTextColor(SSD1306_WHITE);

    display.setCursor(25, 22);

    display.print("CONNECTING WIFI");

    display.setCursor(46, 39);

    for (int i = 0; i < dots; i++) {

      display.print(".");
    }

    display.display();

    dots++;

    if (dots > 3) {

      dots = 0;
    }

    delay(500);
  }

  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {

    Serial.println("WiFi Connected!");

    Serial.print("IP Address: ");

    Serial.println(WiFi.localIP());

    display.clearDisplay();

    display.setCursor(25, 25);

    display.print("WIFI CONNECTED");

  } else {

    Serial.println("WiFi unavailable!");

    Serial.println("Running in offline mode.");

    display.clearDisplay();

    display.setCursor(28, 20);

    display.print("WIFI OFFLINE");

    display.setCursor(12, 38);

    display.print("Retry in background");
  }

  display.display();

  delay(700);
}

// ==========================================
// SERVO CONTROL
// ESP32 Arduino Core 3.x
// ==========================================

void writeServoAngle(int angle) {

  angle = constrain(
    angle,
    0,
    180
  );

  int pulseWidth = map(
    angle,
    0,
    180,
    500,
    2400
  );

  uint32_t maxDuty =
    (1UL << SERVO_RESOLUTION) - 1;

  uint32_t duty = (uint32_t)(
    (pulseWidth / 20000.0) * maxDuty
  );

  ledcWrite(
    SERVO_PIN,
    duty
  );
}

// ==========================================
// FEEDING ANIMATION
// ==========================================

void drawFeedingAnimation(
  unsigned long elapsed
) {

  display.clearDisplay();

  display.setTextSize(1);

  display.setTextColor(SSD1306_WHITE);

  // Title
  display.setCursor(36, 4);

  display.print("FEEDING...");

  display.drawFastHLine(
    0,
    14,
    SCREEN_WIDTH,
    SSD1306_WHITE
  );

  // Aquarium container
  display.drawRoundRect(
    14,
    23,
    100,
    36,
    6,
    SSD1306_WHITE
  );

  // ----------------------------------
  // FALLING FISH PELLETS
  // ----------------------------------

  for (int i = 0; i < 5; i++) {

    int pelletX = 43 + (i * 10);

    int pelletY =
      16 + (
        (elapsed / 30 + i * 9) % 25
      );

    display.fillCircle(
      pelletX,
      pelletY,
      1,
      SSD1306_WHITE
    );
  }

  // ----------------------------------
  // SWIMMING FISH
  // ----------------------------------

  int fishX =
    49 + ((elapsed / 40) % 16);

  drawFish(
    fishX,
    43,
    true,
    (int)(elapsed / 80)
  );

  // ----------------------------------
  // PROGRESS BAR
  // ----------------------------------

  display.drawRect(
    10,
    61,
    108,
    3,
    SSD1306_WHITE
  );

  unsigned long boundedElapsed =
    min(elapsed, FEED_OPEN_MS);

  int progress = map(
    (long)boundedElapsed,
    0,
    FEED_OPEN_MS,
    0,
    104
  );

  display.fillRect(
    12,
    62,
    progress,
    1,
    SSD1306_WHITE
  );

  display.display();
}

// ==========================================
// FEEDING COMPLETE SCREEN
// ==========================================

void showFeedComplete() {

  display.clearDisplay();

  drawHeader("FISH FEEDER");

  display.setTextSize(1);

  display.setCursor(24, 23);

  display.print("FEED COMPLETE!");

  display.setTextSize(2);

  display.setCursor(38, 37);

  display.print("OK");

  display.display();
}

// ==========================================
// FISH FEEDER
// ==========================================

void feedNow() {

  Serial.println();

  Serial.println("=== FISH FEEDER ===");

  // Check servo
  if (!servoReady) {

    Serial.println("ERROR: SERVO NOT READY");

    display.clearDisplay();

    display.setTextSize(1);

    display.setCursor(15, 25);

    display.print("SERVO NOT READY");

    display.display();

    delay(1000);

    updateOLED();

    return;
  }

  // Open feeder
  writeServoAngle(
    SERVO_OPEN_ANGLE
  );

  unsigned long feedStart = millis();

  unsigned long lastFeedFrame = 0;

  // Animate while feeder is open
  while (
    millis() - feedStart < FEED_OPEN_MS
  ) {

    unsigned long elapsed =
      millis() - feedStart;

    if (elapsed - lastFeedFrame >= 70) {

      lastFeedFrame = elapsed;

      drawFeedingAnimation(elapsed);
    }

    delay(5);
  }

  // Close feeder
  writeServoAngle(
    SERVO_CLOSED_ANGLE
  );

  delay(300);

  Serial.println("Feeding completed!");

  // Show completion screen
  showFeedComplete();

  delay(1000);

  Serial.println("==================");

  updateOLED();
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

    digitalWrite(
      TRIG_PIN,
      LOW
    );

    delayMicroseconds(3);

    digitalWrite(
      TRIG_PIN,
      HIGH
    );

    delayMicroseconds(10);

    digitalWrite(
      TRIG_PIN,
      LOW
    );

    unsigned long duration = pulseIn(
      ECHO_PIN,
      HIGH,
      30000UL
    );

    if (duration > 0) {

      float distance =
        duration * 0.0343 / 2.0;

      if (
        distance >= 2.0 &&
        distance <= 400.0
      ) {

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
  for (
    int i = 0;
    i < validSamples - 1;
    i++
  ) {

    for (
      int j = 0;
      j < validSamples - i - 1;
      j++
    ) {

      if (samples[j] > samples[j + 1]) {

        float temp = samples[j];

        samples[j] = samples[j + 1];

        samples[j + 1] = temp;
      }
    }
  }

  // Return median
  return samples[validSamples / 2];
}

// ==========================================
// TEMPERATURE READING
// ==========================================

float readTemperature() {

  tempSensor.requestTemperatures();

  float temp =
    tempSensor.getTempCByIndex(0);

  Serial.print("[DS18B20 RAW] ");

  Serial.println(temp, 2);

  if (temp == DEVICE_DISCONNECTED_C) {

    Serial.println(
      "ERROR: SENSOR DISCONNECTED"
    );

    return NAN;
  }

  if (
    temp < -55.0 ||
    temp > 125.0
  ) {

    Serial.println(
      "ERROR: INVALID TEMPERATURE"
    );

    return NAN;
  }

  if (temp == 85.0) {

    Serial.println(
      "WARNING: CHECK SENSOR CONVERSION"
    );

  } else {

    Serial.println("DS18B20: OK");
  }

  return temp;
}

// ==========================================
// WATER LEVEL CALCULATION
// ==========================================

void calculateWaterLevel(
  float distance,
  float &level,
  char* status,
  size_t statusSize
) {

  if (isnan(distance)) {

    level = NAN;

    snprintf(
      status,
      statusSize,
      "NO ECHO"
    );

    return;
  }

  // Calculate water level percentage
  level = (
    (EMPTY_DISTANCE_CM - distance) /
    (EMPTY_DISTANCE_CM - FULL_DISTANCE_CM)
  ) * 100.0;

  // Limit percentage to 0-100%
  level = constrain(
    level,
    0.0,
    100.0
  );

  // Determine water status
  if (level < 20.0) {

    snprintf(
      status,
      statusSize,
      "Low"
    );

  } else {

    snprintf(
      status,
      statusSize,
      "Normal"
    );
  }
}

// ==========================================
// SENSOR MONITORING
// ==========================================

void updateSensors() {

  // Read temperature
  float newTemperature = readTemperature();

  // Read ultrasonic sensor
  float newDistance = readDistanceCM();

  // Calculate water level
  float newLevel = NAN;

  char newStatus[12];

  calculateWaterLevel(
    newDistance,
    newLevel,
    newStatus,
    sizeof(newStatus)
  );

  // Read battery voltage from INA219
  float newBatteryVoltage = ina219.getBusVoltage_V();

  // Calculate battery percentage
  int newBatteryPercentage = getBatteryPercentage(newBatteryVoltage);

  // ----------------------------------
  // UPDATE SHARED SENSOR DATA
  // ----------------------------------

  portENTER_CRITICAL(&sensorMux);

  sensorData.temperature = newTemperature;

  sensorData.distance = newDistance;

  sensorData.level = newLevel;

  sensorData.batteryVoltage = newBatteryVoltage;

  sensorData.batteryPercentage = newBatteryPercentage;

  strncpy(
    sensorData.status,
    newStatus,
    sizeof(sensorData.status)
  );

  sensorData.status[
    sizeof(sensorData.status) - 1
  ] = '\0';

  portEXIT_CRITICAL(&sensorMux);

  // ----------------------------------
  // SERIAL MONITORING
  // ----------------------------------

  Serial.println();

  Serial.println("====== SMARTPOND DATA ======");

  Serial.print("Temperature: ");

  if (isnan(newTemperature)) {

    Serial.println("ERROR");

  } else {

    Serial.print(newTemperature, 2);

    Serial.println(" C");
  }

  Serial.print("Distance: ");

  if (isnan(newDistance)) {

    Serial.println("NO ECHO");

  } else {

    Serial.print(newDistance, 2);

    Serial.println(" cm");
  }

  Serial.print("Water Level: ");

  if (isnan(newLevel)) {

    Serial.println("UNKNOWN");

  } else {

    Serial.print(newLevel, 1);

    Serial.println("%");
  }

  Serial.print("Water Status: ");

  Serial.println(newStatus);

  Serial.print("Battery Voltage: ");

  Serial.print(newBatteryVoltage, 2);

  Serial.println(" V");

  Serial.print("Battery: ");

  Serial.print(newBatteryPercentage);

  Serial.println("%");

  Serial.println("============================");
}

// ==========================================
// FIREBASE UPDATE
// ==========================================

void updateFirebase(const SensorData &data) {

  if (WiFi.status() != WL_CONNECTED) {

    Serial.println(
      "[FIREBASE] WiFi disconnected!"
    );

    return;
  }

  Serial.println();

  Serial.println("=== FIREBASE UPDATE ===");

  int responseCode;

  // ----------------------------------
  // DEVICE HEARTBEAT
  // ----------------------------------

  time_t now = time(nullptr);

  if (now >= 1700000000) {

    responseCode = fb.setInt(
      "SmartPond/status/last_seen",
      (int)now
    );

    Serial.print("[HEARTBEAT] ");
    Serial.println(responseCode);

  } else {

    Serial.println(
      "[HEARTBEAT] Waiting for NTP synchronization..."
    );
  }

  // ----------------------------------
  // TEMPERATURE
  // ----------------------------------

  if (!isnan(data.temperature)) {

    responseCode = fb.setFloat(
      "SmartPond/sensor/suhu",
      data.temperature
    );

    Serial.print("Temperature: ");

    Serial.println(responseCode);

  } else {

    Serial.println("Temperature: SKIPPED");
  }

  // ----------------------------------
  // WATER DISTANCE
  // ----------------------------------

  if (!isnan(data.distance)) {

    responseCode = fb.setFloat(
      "SmartPond/sensor/jarak",
      data.distance
    );

    Serial.print("Distance: ");

    Serial.println(responseCode);

  } else {

    Serial.println("Distance: SKIPPED");
  }

  // ----------------------------------
  // WATER LEVEL
  // ----------------------------------

  if (!isnan(data.level)) {

    responseCode = fb.setFloat(
      "SmartPond/sensor/level_air",
      data.level
    );

    Serial.print("Water Level: ");

    Serial.println(responseCode);

  } else {

    Serial.println("Water Level: SKIPPED");
  }

  // ----------------------------------
  // WATER STATUS
  // ----------------------------------

  responseCode = fb.setString(
    "SmartPond/sensor/status_air",
    String(data.status)
  );

  Serial.print("Water Status: ");

  Serial.println(responseCode);

  // ----------------------------------
  // BATTERY VOLTAGE
  // ----------------------------------

  if (!isnan(data.batteryVoltage)) {

    responseCode = fb.setFloat(
      "SmartPond/sensor/tegangan_aki",
      data.batteryVoltage
    );

    Serial.print("Battery Voltage: ");

    Serial.println(responseCode);
  }

  // ----------------------------------
  // BATTERY PERCENTAGE
  // ----------------------------------

  if (!isnan(data.batteryVoltage)) {

    responseCode = fb.setInt(
      "SmartPond/sensor/baterai",
      data.batteryPercentage
    );

    Serial.print("Battery Percentage: ");

    Serial.println(responseCode);
  }

  // ----------------------------------
  // SAVE SENSOR HISTORY
  // ----------------------------------

  saveSensorHistory(data);

  Serial.println("=======================");
}

// ==========================================
// FREERTOS SENSOR TASK
// CORE 0
// ==========================================

void sensorTask(void *parameter) {

  TickType_t lastWakeTime =
    xTaskGetTickCount();

  const TickType_t interval =
    pdMS_TO_TICKS(SENSOR_INTERVAL);

  for (;;) {

    // Read sensors
    updateSensors();

    // Wait until next sensor cycle
    vTaskDelayUntil(
      &lastWakeTime,
      interval
    );
  }
}

// ==========================================
// CHECK FEED NOW COMMAND
// ==========================================

void checkFeedCommand() {

  if (WiFi.status() != WL_CONNECTED) return;

  // Jangan baca perintah baru saat masih proses / belum direset
  if (feedRequested || feedBusy || feedFinished) return;

  String status = "";

  int code = fb.getString("SmartPond/feeder_status", status);

  // Gagal baca (jaringan / path belum ada)
  if (code != 200) return;

  status.replace("\"", "");
  status.trim();
  status.toUpperCase();

  if (status == "FEEDING") {

    Serial.println("[FEED] Command received from app!");

    feedRequested = true;
  }
}

// ==========================================
// RESET FEED STATUS AFTER FEEDING
// ==========================================

void finishFeedCommand() {

  if (!feedFinished) return;

  if (WiFi.status() != WL_CONNECTED) return;

  int r1 = fb.setBool("SmartPond/feed_now", false);
  int r2 = fb.setString("SmartPond/feeder_status", "READY");

  // Kalau gagal, akan dicoba lagi di siklus berikutnya
  if (r1 == 200 && r2 == 200) {

    feedFinished = false;

    Serial.println("[FEED] Status reset to READY");

  } else {

    Serial.println("[FEED] Failed to reset status, retrying...");
  }
}

// ==========================================
// FREERTOS FIREBASE TASK
// CORE 0
// ==========================================

void firebaseTask(void *parameter) {

  unsigned long lastUpdate = 0;

  for (;;) {

    // ----------------------------------
    // CHECK FEED COMMAND
    // ----------------------------------

    finishFeedCommand();
    checkFeedCommand();

    // ----------------------------------
    // UPLOAD SENSOR DATA
    // ----------------------------------

    if (
      lastUpdate == 0 ||
      millis() - lastUpdate >= FIREBASE_INTERVAL
    ) {

      lastUpdate = millis();

      SensorData snapshot = getSensorSnapshot();

      updateFirebase(snapshot);

      // Langsung periksa perintah setelah upload selesai
      finishFeedCommand();
      checkFeedCommand();
    }

    // ----------------------------------
    // TASK INTERVAL
    // ----------------------------------

    vTaskDelay(
      pdMS_TO_TICKS(FEED_POLL_INTERVAL)
    );
  }
}

// ==========================================
// DASHBOARD METRIC LINE
// ==========================================

void drawMetricLine(
  int x,
  int y,
  const char* label,
  const char* value
) {

  display.setTextSize(1);

  display.setCursor(x, y);

  display.print(label);

  display.print(value);
}

// ==========================================
// MAIN DASHBOARD
// ALL SENSOR DATA IN ONE SCREEN
// ==========================================

void drawDashboardPage() {

  // Header
  drawHeader("SMARTPOND");

  // Get latest sensor data
  SensorData data =
    getSensorSnapshot();

  // Sensor display buffers
  char temperatureValue[16];

  char levelValue[16];

  char distanceValue[16];

  char batteryVoltageValue[16];

  char batteryPercentageValue[12];

  // ----------------------------------
  // TEMPERATURE
  // ----------------------------------

  if (isnan(data.temperature)) {

    snprintf(
      temperatureValue,
      sizeof(temperatureValue),
      "ERROR"
    );

  } else {

    snprintf(
      temperatureValue,
      sizeof(temperatureValue),
      "%.1fC",
      data.temperature
    );
  }

  // ----------------------------------
  // WATER LEVEL
  // ----------------------------------

  if (isnan(data.level)) {

    snprintf(
      levelValue,
      sizeof(levelValue),
      "UNKNOWN"
    );

  } else {

    int level = (int)(
      data.level + 0.5f
    );

    snprintf(
      levelValue,
      sizeof(levelValue),
      "%d%%",
      level
    );
  }

  // ----------------------------------
  // DISTANCE
  // ----------------------------------

  if (isnan(data.distance)) {

    snprintf(
      distanceValue,
      sizeof(distanceValue),
      "NO ECHO"
    );

  } else {

    snprintf(
      distanceValue,
      sizeof(distanceValue),
      "%.1fcm",
      data.distance
    );
  }

  // ----------------------------------
  // BATTERY VOLTAGE & PERCENTAGE
  // ----------------------------------

  if (isnan(data.batteryVoltage)) {

    snprintf(
      batteryVoltageValue,
      sizeof(batteryVoltageValue),
      "N/A"
    );

    snprintf(
      batteryPercentageValue,
      sizeof(batteryPercentageValue),
      "N/A"
    );

  } else {

    snprintf(
      batteryVoltageValue,
      sizeof(batteryVoltageValue),
      "%.2fV",
      data.batteryVoltage
    );

    snprintf(
      batteryPercentageValue,
      sizeof(batteryPercentageValue),
      "%d%%",
      data.batteryPercentage
    );
  }

  // ----------------------------------
  // ROW 1
  // ----------------------------------

  drawMetricLine(
    2,
    14,
    "T:",
    temperatureValue
  );

  drawMetricLine(
    65,
    14,
    "L:",
    levelValue
  );

  // ----------------------------------
  // ROW 2
  // ----------------------------------

  drawMetricLine(
    2,
    27,
    "J:",
    distanceValue
  );

  drawMetricLine(
    65,
    27,
    "S:",
    data.status
  );

  // ----------------------------------
  // ROW 3
  // ----------------------------------

  drawMetricLine(
    2,
    40,
    "AKI:",
    batteryVoltageValue
  );

  drawMetricLine(
    65,
    40,
    "BAT:",
    batteryPercentageValue
  );

  // ----------------------------------
  // AQUARIUM ANIMATION AREA
  // ----------------------------------

  display.drawFastHLine(
    0,
    53,
    SCREEN_WIDTH,
    SSD1306_WHITE
  );

  drawDashboardAnimation();
}

// ==========================================
// UPDATE OLED
// ==========================================

void updateOLED() {

  display.clearDisplay();

  display.setTextColor(
    SSD1306_WHITE
  );

  display.setTextWrap(false);

  // Animation frame follows real time
  animationFrame =
    millis() / OLED_FRAME_INTERVAL;

  // Draw dashboard
  drawDashboardPage();

  // Render OLED
  display.display();
}

// ==========================================
// WIFI RECONNECTION + NTP
// ==========================================

void checkWiFiConnection() {

  if (WiFi.status() == WL_CONNECTED) {

    // Configure NTP once connected
    if (!ntpConfigured) {

      configTime(
        0,
        0,
        "pool.ntp.org",
        "time.google.com"
      );

      ntpConfigured = true;

      Serial.println("[NTP] Time sync started!");
    }

    return;
  }

  if (
    millis() - lastFirebaseReconnect >=
    WIFI_RECONNECT_INTERVAL
  ) {

    lastFirebaseReconnect = millis();

    Serial.println("[WIFI] Reconnecting...");

    WiFi.reconnect();
  }
}


// ==========================================
// SAVE SENSOR HISTORY
// SAVE EVERY 5 MINUTES
// ==========================================

void saveSensorHistory(const SensorData &data) {

  // ----------------------------------
  // CHECK WIFI
  // ----------------------------------

  if (WiFi.status() != WL_CONNECTED) {
    return;
  }

  // ----------------------------------
  // CHECK HISTORY INTERVAL
  // ----------------------------------

  unsigned long currentMillis = millis();

  if (
    historyAttempted &&
    currentMillis - lastHistoryAttempt < HISTORY_INTERVAL
  ) {
    return;
  }

  // ----------------------------------
  // CHECK SENSOR VALIDITY
  // ----------------------------------

  if (
    isnan(data.temperature) ||
    isnan(data.distance) ||
    isnan(data.level) ||
    isnan(data.batteryVoltage)
  ) {

    Serial.println(
      "[HISTORY] Invalid sensor data. Skipped."
    );

    return;
  }

  // ----------------------------------
  // GET CURRENT TIMESTAMP
  // ----------------------------------

  time_t now = time(nullptr);

  // Check whether NTP has synchronized
  if (now < 1700000000) {

    Serial.println(
      "[HISTORY] Waiting for NTP synchronization..."
    );

    return;
  }

  // ----------------------------------
  // GENERATE HISTORY ID
  // ----------------------------------

  char recordId[24];

  snprintf(
    recordId,
    sizeof(recordId),
    "%lld",
    (long long)now
  );

  String basePath =
    String("SmartPond/history/") + recordId;

  // Mark this attempt to prevent repeated writes
  lastHistoryAttempt = currentMillis;

  historyAttempted = true;

  // ----------------------------------
  // SAVE SENSOR DATA
  // ----------------------------------

  Serial.println();
  Serial.println("=== SAVING SENSOR HISTORY ===");

  // Temperature
  int r1 = fb.setFloat(
    basePath + "/suhu",
    data.temperature
  );

  // Distance
  int r2 = fb.setFloat(
    basePath + "/jarak",
    data.distance
  );

  // Water level
  int r3 = fb.setFloat(
    basePath + "/level_air",
    data.level
  );

  // Water status
  int r4 = fb.setString(
    basePath + "/status_air",
    String(data.status)
  );

  // Battery Voltage
  int r5 = fb.setFloat(
    basePath + "/tegangan_aki",
    data.batteryVoltage
  );

  // Battery Percentage
  int r6 = fb.setInt(
    basePath + "/baterai",
    data.batteryPercentage
  );

  // ----------------------------------
  // CHECK WRITE RESULTS
  // ----------------------------------

  bool fieldsSaved =
    r1 == 200 &&
    r2 == 200 &&
    r3 == 200 &&
    r4 == 200 &&
    r5 == 200 &&
    r6 == 200;

  Serial.print("Temperature: ");
  Serial.println(r1);

  Serial.print("Distance: ");
  Serial.println(r2);

  Serial.print("Water Level: ");
  Serial.println(r3);

  Serial.print("Water Status: ");
  Serial.println(r4);

  // ----------------------------------
  // MARK RECORD AS COMPLETE
  // ----------------------------------

  if (fieldsSaved) {

    int r5 = fb.setBool(
      basePath + "/complete",
      true
    );

    if (r5 == 200) {

      Serial.println(
        "[HISTORY] Successfully saved!"
      );

      Serial.print("Record ID: ");

      Serial.println(recordId);

    } else {

      Serial.println(
        "[HISTORY] Failed to mark record complete!"
      );

      Serial.print("Response: ");

      Serial.println(r5);
    }

  } else {

    Serial.println(
      "[HISTORY] Failed to save sensor data!"
    );

    Serial.println(
      "[HISTORY] Incomplete record will be ignored."
    );
  }

  Serial.println("=============================");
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

  // ==================================
  // OLED INITIALIZATION
  // ==================================

  Wire.begin(
    OLED_SDA,
    OLED_SCL
  );

  // Faster I2C communication
  Wire.setClock(400000);

  if (
    !display.begin(
      SSD1306_SWITCHCAPVCC,
      OLED_ADDRESS
    )
  ) {

    Serial.println("ERROR: OLED NOT FOUND!");

    while (true) {

      delay(100);
    }
  }

  display.clearDisplay();

  display.setTextColor(
    SSD1306_WHITE
  );

  display.setTextWrap(false);

  display.display();

  Serial.println("OLED: READY");

  // Startup animation
  showStartupAnimation();

  // ==================================
  // INA219 INITIALIZATION
  // ==================================

  INA_WIRE.begin(
    INA_SDA,
    INA_SCL
  );

  INA_WIRE.setClock(100000);

  if (!ina219.begin(&INA_WIRE)) {

    Serial.println("ERROR: INA219 NOT FOUND!");

    while (true) {

      delay(100);
    }
  }

  Serial.println("INA219: READY");

  // ==================================
  // WIFI
  // ==================================

  connectWiFi();

  // ==================================
  // TEMPERATURE SENSOR
  // ==================================

  pinMode(
    TEMP_PIN,
    INPUT_PULLUP
  );

  tempSensor.begin();

  tempSensor.setWaitForConversion(true);

  tempSensor.setResolution(10);

  delay(1000);

  Serial.print("DS18B20 detected: ");

  Serial.println(
    tempSensor.getDeviceCount()
  );

  // ==================================
  // ULTRASONIC
  // ==================================

  pinMode(
    TRIG_PIN,
    OUTPUT
  );

  pinMode(
    ECHO_PIN,
    INPUT
  );

  digitalWrite(
    TRIG_PIN,
    LOW
  );

  // ==================================
  // SERVO
  // ==================================

  servoReady = ledcAttach(
    SERVO_PIN,
    SERVO_FREQ,
    SERVO_RESOLUTION
  );

  if (servoReady) {

    writeServoAngle(
      SERVO_CLOSED_ANGLE
    );

    Serial.println("Servo: READY");

  } else {

    Serial.println("Servo: ERROR");
  }

  delay(1000);

  Serial.println("System initialized!");

  // ==================================
  // INITIAL SENSOR READING
  // ==================================

  updateSensors();

  // Initial OLED dashboard
  updateOLED();

  // Initialize timers
  lastOLEDFrame = millis();

  lastFirebaseReconnect = millis();

  // ==================================
  // CREATE SENSOR TASK
  // ==================================

  BaseType_t sensorCreated =
    xTaskCreatePinnedToCore(
      sensorTask,
      "SensorTask",
      SENSOR_TASK_STACK,
      NULL,
      SENSOR_TASK_PRIORITY,
      &sensorTaskHandle,
      BACKGROUND_CORE
    );

  if (sensorCreated == pdPASS) {

    Serial.println(
      "[TASK] SensorTask started!"
    );

  } else {

    Serial.println(
      "[TASK] SensorTask FAILED!"
    );
  }

  // ==================================
  // CREATE FIREBASE TASK
  // ==================================

  BaseType_t firebaseCreated =
    xTaskCreatePinnedToCore(
      firebaseTask,
      "FirebaseTask",
      FIREBASE_TASK_STACK,
      NULL,
      FIREBASE_TASK_PRIORITY,
      &firebaseTaskHandle,
      BACKGROUND_CORE
    );

  if (firebaseCreated == pdPASS) {

    Serial.println(
      "[TASK] FirebaseTask started!"
    );

  } else {

    Serial.println(
      "[TASK] FirebaseTask FAILED!"
    );
  }

  Serial.println();

  Serial.println("================================");

  Serial.println("SMARTPOND SYSTEM READY");

  Serial.println("OLED TARGET: 20 FPS");

  Serial.println("SENSOR UPDATE: 1 SECOND");

  Serial.println("FIREBASE UPDATE: 2 SECONDS");

  Serial.println("================================");
}

// ==========================================
// MAIN LOOP
// OLED RUNS IN ARDUINO LOOP
// ==========================================

void loop() {

  checkWiFiConnection();

  // ----------------------------------
  // FEED NOW REQUEST FROM APP
  // ----------------------------------

  if (feedRequested) {

    feedBusy = true;
    feedRequested = false;

    feedNow();   // servo 58° + animasi, buka 1000 ms, lalu tutup

    feedBusy = false;
    feedFinished = true;   // task Firebase akan reset status ke READY

    lastOLEDFrame = millis();
  }

  // ----------------------------------
  // OLED ANIMATION
  // ----------------------------------

  if (
    millis() - lastOLEDFrame >=
    OLED_FRAME_INTERVAL
  ) {

    lastOLEDFrame = millis();

    updateOLED();
  }
}