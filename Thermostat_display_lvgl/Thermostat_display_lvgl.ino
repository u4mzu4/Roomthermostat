/*
  WT32-SC01 development board (http://www.wireless-tag.com/portfolio/wt32-sc01/)
  BME280 sensor
  Board: ESP32 Wrover Module, Partition Scheme: Minimal SPIFFS (OTA miatt)
  Könyvtárak: lvgl 9.6, LovyanGFX 1.3, Adafruit BME280

  HTTP: /      célérték (a termosztát ezt kérdezi le)
        /temp  mért hőmérséklet, 503, ha nincs érvényes mérés
*/

//Includes
#include <Adafruit_BME280.h>
#include <ArduinoOTA.h>
#include <lvgl.h>
#include <Preferences.h>
#include <time.h>
#include <WebServer.h>
#include <WiFi.h>
#include "display_hw.h"
#include "secrets.h"
#include "ui.h"

//Defines
#define I2C_SDA 18
#define I2C_SCL 19
#define NTPSERVER "hu.pool.ntp.org"
#define TIMEZONE "CET-1CEST,M3.5.0,M10.5.0/3"
#define HOSTNAME "thermostat-display"
#define MAINTIMER 60013     //1 min
#define WIFI_RETRY 60000    //ennyi kapcsolat nélküli idő után újra próbálkozik
#define BME_MAXERROR 5      //ennyi egymás utáni hibás mérés után nincs érvényes adat
#define DEFAULT_SETPOINT 22.5f
#define SCREEN_W 480
#define SCREEN_H 320
#define DRAW_LINES 40
#define PORT 80  //HTTP

const float BME_offset = 7.23;

//Global variables
float actualTemperature = NAN;  // NAN = nincs érvényes mérés
float actualHumidity = NAN;
float actualPressure = NAN;
float setValue = DEFAULT_SETPOINT;

//Init services
LGFX gfx;
Adafruit_BME280 bme;
Preferences prefs;
WebServer server(PORT);

bool BmeBegin() {
  if (!bme.begin(BME280_ADDRESS_ALTERNATE, &Wire)) {
    return false;
  }
  bme.setSampling(Adafruit_BME280::MODE_FORCED,   // mode
                  Adafruit_BME280::SAMPLING_X16,  // temperature
                  Adafruit_BME280::SAMPLING_X1,   // pressure
                  Adafruit_BME280::SAMPLING_X1,   // humidity
                  Adafruit_BME280::FILTER_X16);   // filtering
  return true;
}

void ReadBME280() {
  static bool bmeReady = 0;
  static int bmeErrorcounter = 0;
  float temperature = NAN;

  if (!bmeReady) {
    bmeReady = BmeBegin();  // visszadugott szenzort újraindítás nélkül is megtalál
  }
  if (bmeReady && bme.takeForcedMeasurement()) {
    temperature = bme.readTemperature() - BME_offset;
  }
  if (isnan(temperature) || temperature < 1.0 || temperature > 60.0) {
    bmeReady = 0;
    if (bmeErrorcounter < BME_MAXERROR) {
      bmeErrorcounter++;
    }
    Serial.printf("BME280 error, count=%d\n", bmeErrorcounter);
    if (bmeErrorcounter >= BME_MAXERROR) {
      actualTemperature = actualHumidity = actualPressure = NAN;
    }
    return;
  }
  bmeErrorcounter = 0;
  actualTemperature = temperature;

  float pressure = bme.readPressure() / 100.0F;
  if (pressure >= 870.0 && pressure <= 1086.0) {
    actualPressure = pressure;
  }
  float humidity = bme.readHumidity();
  if (humidity <= 99.0) {
    actualHumidity = humidity;
  }
}

void MainTask() {
  ReadBME280();
  UiSetTemperature(actualTemperature);
}

//UI kapcsolat
void GetInfo(UiInfo *info) {
  info->temperature = actualTemperature;
  info->humidity = actualHumidity;
  info->pressure = actualPressure;
  info->timeValid = getLocalTime(&info->time, 0);
}

float GetSetpoint() {
  return setValue;
}

void SetSetpoint(float value) {
  if (value != setValue) {
    setValue = value;
    prefs.putFloat("setValue", setValue);
  }
}

//LVGL kapcsolat
uint32_t TickCb() {
  return millis();
}

void FlushCb(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
  gfx.pushImage(area->x1, area->y1, lv_area_get_width(area), lv_area_get_height(area), (lgfx::rgb565_t *)px);
  lv_display_flush_ready(disp);
}

void TouchCb(lv_indev_t *, lv_indev_data_t *data) {
  int32_t x, y;
  if (TouchRead(&x, &y)) {
    data->point.x = x;
    data->point.y = y;
    data->state = LV_INDEV_STATE_PRESSED;
  } else {
    data->state = LV_INDEV_STATE_RELEASED;
  }
}

void DisplayBegin() {
  static uint8_t drawBuffer[SCREEN_W * DRAW_LINES * 2] __attribute__((aligned(4)));

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, LOW);
  gfx.init();
  gfx.setRotation(1);
  gfx.fillScreen(0);

  lv_init();
  lv_tick_set_cb(TickCb);
  lv_display_t *disp = lv_display_create(SCREEN_W, SCREEN_H);
  lv_display_set_buffers(disp, drawBuffer, NULL, sizeof(drawBuffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(disp, FlushCb);
  lv_indev_t *indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev, TouchCb);
}

//Hálózat: a kijelző WiFi nélkül is működik, a kapcsolat bármikor felállhat
void SendValue(float value) {
  if (isnan(value)) {
    server.send(503, "text/plain", "no data");
  } else {
    server.send(200, "text/plain", String(value, 1));
  }
}

void NetworkBegin() {
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid, password);
  configTzTime(TIMEZONE, NTPSERVER);

  server.on("/", HTTP_GET, []() { SendValue(setValue); });
  server.on("/temp", HTTP_GET, []() { SendValue(actualTemperature); });
  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(otaPassword);
}

void NetworkTask() {
  static bool started = 0;
  static unsigned long lastConnected = 0;

  if (WiFi.status() == WL_CONNECTED) {
    lastConnected = millis();
    if (!started) {
      started = 1;
      Serial.print("IP Address: ");
      Serial.println(WiFi.localIP());
      server.begin();
      if (strlen(otaPassword) > 0) {
        ArduinoOTA.begin();
      }
    }
  } else if (millis() - lastConnected >= WIFI_RETRY) {
    lastConnected = millis();
    WiFi.disconnect();
    WiFi.begin(ssid, password);
  }
  if (started) {
    server.handleClient();
    if (strlen(otaPassword) > 0) {
      ArduinoOTA.handle();
    }
  }
}

void setup() {
  Serial.begin(115200);
  prefs.begin("display", false);
  setValue = prefs.getFloat("setValue", DEFAULT_SETPOINT);
  if (!(setValue >= SETPOINT_MIN && setValue <= SETPOINT_MAX)) {
    setValue = DEFAULT_SETPOINT;
  }

  Wire.begin(I2C_SDA, I2C_SCL, 400000);
  TouchBegin();
  DisplayBegin();
  UiInit({ GetInfo, GetSetpoint, SetSetpoint });
  MainTask();
  lv_refr_now(NULL);
  digitalWrite(TFT_BL, HIGH);  // teljes fényerő: a BME_offset ehhez van kalibrálva
  NetworkBegin();
}

void loop() {
  static unsigned long lastMain = millis();

  if (millis() - lastMain >= MAINTIMER) {
    lastMain = millis();
    MainTask();
  }
  NetworkTask();
  lv_timer_handler();
  delay(5);
}
