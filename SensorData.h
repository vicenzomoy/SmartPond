#ifndef SENSOR_DATA_H
#define SENSOR_DATA_H

#include <Arduino.h>

struct SensorData {

  float temperature;

  float distance;

  float level;

  float batteryVoltage;

  int batteryPercentage;

  char status[12];
};

#endif