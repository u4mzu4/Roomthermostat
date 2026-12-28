// A három képernyő (fő, info, beállítás). Hardverfüggetlen, PC-n is fordul.
#pragma once
#include <time.h>

#define SETPOINT_MIN 18.0f
#define SETPOINT_MAX 25.5f
#define SETPOINT_STEP 0.5f

struct UiInfo {
  float temperature;  // NAN = nincs érvényes mérés
  float humidity;
  float pressure;
  bool timeValid;
  struct tm time;
};

struct UiCallbacks {
  void (*getInfo)(UiInfo *info);
  float (*getSetpoint)();
  void (*setSetpoint)(float value);
};

void UiInit(const UiCallbacks &callbacks);
void UiSetTemperature(float temperature);  // csak akkor rajzol, ha a kiírt érték változik
