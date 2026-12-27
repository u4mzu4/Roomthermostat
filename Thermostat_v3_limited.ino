/*
  ESP32-S3-Wroom-1-N8R2 based development board (own design)
  DS18B20 sensors
  OpenTherm boiler interface (included into the devboard)
  OpenTherm library (https://github.com/ihormelnyk/opentherm_library/)
*/

//Includes
#include <ArduinoOTA.h>
#include <DallasTemperature.h>
#include <esp_task_wdt.h>
#include <HTTPClient.h>
#include <icons_wt32.h>
#include <OpenTherm.h>
#include <Preferences.h>
#include <Ticker.h>
#include <WiFi.h>

//Enums
enum HEAT_SM {
  OFF = 0,
  RADIATOR_ON = 1,
  FLOOR_ON = 2,
  ALL_ON = 3,
  PUMPOVERRUN = 4,
};

enum ERROR_T {
  DS18B20_ERROR = 1,
  BME280_ERROR = 2,
  TRANSM0_ERROR = 4,
  TRANSM1_ERROR = 8,
  OT_ERROR = 16,
  DISPLAY_ERROR = 32
};

// Az adók sorszáma a host[] / transmOffset[] tömbben
enum SOURCE {
  SRC_NONE = -1,
  SRC_PRIMARY = 0,   // radiátoros kör hőmérője
  SRC_KITCHEN = 1,   // konyhai padlófűtés hőmérője
  SRC_SETPOINT = 2,  // célérték a kijelzőtől
};

//Defines
#define RELAYPIN1 10
#define RELAYPIN2 9
#define WATERPIN 18
#define OTPIN_IN 12
#define OTPIN_OUT 14
#define TIMEOUT 5000          //5 sec
#define AFTERCIRCTIME 360000  //6 min
#define MAINTIMER 60013       //1 min
#define OTTIMER 997           //1 sec
#define WDT_TIMEOUT 60000     //1 min: ha a loop() ennyi ideig áll, újraindulás
#define HYSTERESIS 0.1
#define DS18B20_RESOLUTION 11
#define DS18B20_CONVTIME 400       //11 bites mérés: 375 ms
#define DS18B20_MAXERROR 5         //ennyi egymás utáni hibás mérés után a padlókör tiltva
#define RADIATOR_TEMP 60.0
#define FLOOR_TEMP 40.0
#define MAXWATERTEMP 36.0
#define WATERTEMP_HYST 3.0        //túlmelegedés után a padlókör csak ennyivel hűvösebb víznél nyithat újra
#define HTTP_CONNECT_TIMEOUT 500
#define HTTP_READ_TIMEOUT 1000
#define SENSOR_TIMEOUT 300000      //5 min érvényes adat nélkül: a hőmérő kiesett
#define SENSOR_RECOVERY 3          //ennyi egymás utáni jó mérés után váltunk vissza
#define MIN_VALID 10.0             //az adó nyers értékére
#define MAX_VALID 84.0             //85.0 = az adó hibaértéke
#define MAX_SETPOINT 30.0
#define EMERGENCY_PERIOD 3600000   //vészüzem (nincs egyetlen hőmérő sem): óránként...
#define EMERGENCY_HEATING 900000   //...15 perc fűtés
#define EMERGENCY_WATERTEMP 45.0   //...legfeljebb ekkora előremenővel

#define DEBUG_PRINT 1  // SET TO 0 OUT TO REMOVE TRACES

#if DEBUG_PRINT
#define D_SerialBegin(...) Serial.begin(__VA_ARGS__);
#define D_print(...) Serial.print(__VA_ARGS__)
#define D_println(...) Serial.println(__VA_ARGS__)
#else
#define D_SerialBegin(...)
#define D_print(...)
#define D_println(...)
#endif

//Global variables
const float transmOffset[NROFTRANSM] = { 0.0, -2.0, 0.0 };  // [0] temptransmitter: 2026-12-27 óta a valós hőmérsékletet küldi

float waterTemperature;
float actualTemperature = 22.5;
float setValue = 22.5;
float setFloorTemp = 22.5;
float kitchenTemp;
float temperatureRequest;

bool boilerON = 0;
bool floorON = 0;
bool radiatorON = 0;
bool flameON = 0;
bool floorBlocked = 0;   // a padlókör túlmelegedés vagy vízhőmérő-hiba miatt zárva
bool waterSensorFault = 0;
unsigned long waterTempStart;
bool emergencyMode = 0;  // egyik hőmérő sem elérhető
bool otaStopped = 0;  // OTA indulásakor leállítottuk a fűtést

// Kiesés esetén a két kör keresztbe vált egymás hőmérőjére. Új hőmérő (pl. a kijelző) ide illeszthető be.
const int radiatorOrder[] = { SRC_PRIMARY, SRC_KITCHEN };
const int floorOrder[] = { SRC_KITCHEN, SRC_PRIMARY };
#define NROF(x) (int)(sizeof(x) / sizeof(x[0]))

float sourceValue[NROFTRANSM];
unsigned long sourceLastOk[NROFTRANSM];
int sourceGoodCount[NROFTRANSM];
bool sourceSeen[NROFTRANSM];
bool sourceAvailable[NROFTRANSM];

//Init services
Preferences prefs;
Ticker mainTimer;
Ticker otTimer;
OneWire oneWire(WATERPIN);
DallasTemperature sensor(&oneWire);
DeviceAddress sensorDeviceAddress;
OpenTherm ot(OTPIN_IN, OTPIN_OUT, false);

// A vízhőmérő (újra)keresése a buszon
bool FindWaterSensor() {
  sensor.begin();
  sensor.setWaitForConversion(false);  // a mérés alatt nem várunk, a következő lépés olvassa ki
  if (!sensor.getAddress(sensorDeviceAddress, 0)) {
    return false;
  }
  return sensor.setResolution(sensorDeviceAddress, DS18B20_RESOLUTION);
}

void StartWaterTemp() {
  sensor.requestTemperaturesByAddress(sensorDeviceAddress);
  waterTempStart = millis();
}

void GetWaterTemp() {
  static float lastvalidTemperature;
  static int ds18b20Errorcounter = 0;

  // a 85 °C azt jelenti, hogy nem volt mérés; ez is hibának számít
  unsigned short tempRaw = sensor.getTemp(sensorDeviceAddress);
  waterTemperature = (float)tempRaw / 128.0;
  if (waterTemperature > 84.0) {
    waterTemperature = lastvalidTemperature;
    ds18b20Errorcounter++;
    FindWaterSensor();  // visszadugott vagy kicserélt szenzort újraindítás nélkül is megtalál
  } else {
    lastvalidTemperature = waterTemperature;
    ds18b20Errorcounter = 0;
  }
  D_print("Watertemp: ");
  D_println(waterTemperature);
  waterSensorFault = (ds18b20Errorcounter >= DS18B20_MAXERROR);
  if (ds18b20Errorcounter > 0) {
    Serial.printf("DIAG water: hibás mérés, egymás után %d, fault=%d\n", ds18b20Errorcounter, waterSensorFault);
  }
  ErrorManager(DS18B20_ERROR, ds18b20Errorcounter, DS18B20_MAXERROR);
}

// Egy adó lekérdezése; NAN, ha nincs válasz, nem szám, vagy a tartományon kívül van
float ReadSource(int i) {
  HTTPClient hclient;
  float value = NAN;

  hclient.begin(host[i]);
  hclient.setConnectTimeout(HTTP_CONNECT_TIMEOUT);
  hclient.setTimeout(HTTP_READ_TIMEOUT);
  int code = hclient.GET();
  if (HTTP_CODE_OK == code) {
    String body = hclient.getString();
    char *end;
    value = strtof(body.c_str(), &end);
    if (end == body.c_str()) {
      value = NAN;
    }
  }
  hclient.end();
  Serial.printf("DIAG transm[%d] %s -> HTTP %d, nyers=%.1f, offset=%.1f\n", i, host[i], code, value, transmOffset[i]);
  if (isnan(value) || (value < MIN_VALID) || (value > MAX_VALID)) {
    return NAN;
  }
  return value - transmOffset[i];
}

void UpdateSource(int i, float reading) {
  if (isnan(reading)) {
    sourceGoodCount[i] = 0;
    if (sourceAvailable[i] && (millis() - sourceLastOk[i] >= SENSOR_TIMEOUT)) {
      sourceAvailable[i] = 0;
    }
    return;
  }
  sourceValue[i] = reading;
  sourceLastOk[i] = millis();
  if (sourceGoodCount[i] < SENSOR_RECOVERY) {
    sourceGoodCount[i]++;
  }
  if (!sourceSeen[i] || (sourceGoodCount[i] >= SENSOR_RECOVERY)) {
    sourceAvailable[i] = 1;
  }
  sourceSeen[i] = 1;
}

// Az első elérhető hőmérő a sorrendben; ha nincs, akkor egy éppen visszatérő is jó
int SelectSource(const int *order, int count) {
  for (int i = 0; i < count; i++) {
    if (sourceAvailable[order[i]]) {
      return order[i];
    }
  }
  for (int i = 0; i < count; i++) {
    if (sourceGoodCount[order[i]] > 0) {
      return order[i];
    }
  }
  return SRC_NONE;
}

// Nincs egyetlen hőmérő sem: időzített, korlátozott fűtés, hogy a ház ne fagyjon el
void EmergencyTemperatures() {
  static unsigned long emergencyStart;
  float offset = 0.0;  // indulás után várunk, amíg a hálózat feláll

  if (!emergencyMode && (millis() >= SENSOR_TIMEOUT)) {
    emergencyMode = 1;
    emergencyStart = millis();
  }
  if (emergencyMode) {
    offset = ((millis() - emergencyStart) % EMERGENCY_PERIOD < EMERGENCY_HEATING) ? -1.0 : 1.0;
  }
  actualTemperature = setValue + offset;
  kitchenTemp = setFloorTemp + offset;
}

void ReadSetpoint() {
  // Ha a kijelző nem elérhető, az utolsó ismert marad (újraindítás után is)
  float newSetValue = ReadSource(SRC_SETPOINT);
  if (!isnan(newSetValue) && (newSetValue <= MAX_SETPOINT) && (newSetValue != setValue)) {
    setValue = newSetValue;
    setFloorTemp = newSetValue;
    prefs.putFloat("setValue", setValue);
  }
}

void SelectTemperatures() {
  int radiatorSource = SelectSource(radiatorOrder, NROF(radiatorOrder));
  int floorSource = SelectSource(floorOrder, NROF(floorOrder));
  if ((SRC_NONE == radiatorSource) || (SRC_NONE == floorSource)) {
    EmergencyTemperatures();
  } else {
    emergencyMode = 0;
    actualTemperature = sourceValue[radiatorSource];
    kitchenTemp = sourceValue[floorSource];
  }
  Serial.printf("DIAG src: radiator=%d floor=%d (0=primary, 1=konyha, -1=nincs) emergency=%d\n", radiatorSource, floorSource, emergencyMode);
}

// A relék mindig a vezérlés állapotát kövessék (RELAYPIN1 = padló, RELAYPIN2 = radiátor)
void SetRelays() {
  digitalWrite(RELAYPIN1, floorON);
  digitalWrite(RELAYPIN2, radiatorON);
}

// OTA indulásakor: előbb a kazán (CH=0), utána a relék
void StopHeatingForOTA() {
  otaStopped = 1;
  for (int i = 0; i < 3; i++) {
    if (ot.isValidResponse(ot.sendRequest(ot.buildSetBoilerStatusRequest(0, 1, 0, 0, 0)))) {
      break;
    }
  }
  digitalWrite(RELAYPIN1, 0);
  digitalWrite(RELAYPIN2, 0);
}

// Vízhőmérő-hiba esetén a padlókör tiltva, mert nincs túlmelegedés-védelme.
// Túlmelegedés: a tiltás addig tart, amíg a víz ki nem hűl, akkor is, ha a konyha hideg.
// A radiátoros fűtés utáni szivattyú-utánfutásra nem vonatkozik (nincs láng, csak maradékhő).
void UpdateFloorBlock() {
  if (waterSensorFault || (waterTemperature > MAXWATERTEMP)) {
    floorBlocked = 1;
  } else if (waterTemperature < (MAXWATERTEMP - WATERTEMP_HYST)) {
    floorBlocked = 0;
  }
}

void ManageHeating() {
  static unsigned long aftercirc;
  static HEAT_SM heatstate = OFF;
  static HEAT_SM laststate;

  UpdateFloorBlock();

  switch (heatstate) {
    case OFF:
      {
        if (laststate != OFF) {
          temperatureRequest = 0.0;
          digitalWrite(RELAYPIN1, 0);
          digitalWrite(RELAYPIN2, 0);
          boilerON = 0;
          radiatorON = 0;
          floorON = 0;
          laststate = OFF;
          break;
        }
        if (actualTemperature < (setValue - HYSTERESIS)) {
          heatstate = RADIATOR_ON;
          temperatureRequest = CalculateBoilerTemp(heatstate);
          digitalWrite(RELAYPIN2, 1);
          boilerON = 1;
          radiatorON = 1;
          break;
        }
        if (!floorBlocked && (kitchenTemp < (setFloorTemp - HYSTERESIS))) {
          heatstate = FLOOR_ON;
          temperatureRequest = CalculateBoilerTemp(heatstate);
          digitalWrite(RELAYPIN1, 1);
          boilerON = 1;
          floorON = 1;
          break;
        }
        break;
      }
    case RADIATOR_ON:
      {
        temperatureRequest = CalculateBoilerTemp(heatstate);
        if (!floorBlocked && (kitchenTemp < (setFloorTemp - HYSTERESIS))) {
          digitalWrite(RELAYPIN1, 1);
          floorON = 1;
          heatstate = ALL_ON;
          laststate = RADIATOR_ON;
          break;
        }
        if (actualTemperature > (setValue + HYSTERESIS)) {
          temperatureRequest = 0.0;
          digitalWrite(RELAYPIN1, 1);
          digitalWrite(RELAYPIN2, 0);
          boilerON = 0;
          radiatorON = 0;
          floorON = 1;
          heatstate = PUMPOVERRUN;
          laststate = RADIATOR_ON;
          break;
        }
        if (flameON || floorBlocked) {
          digitalWrite(RELAYPIN1, 0);
          floorON = 0;
          break;
        }
        if (!flameON) {
          digitalWrite(RELAYPIN1, 1);
          floorON = 1;
          break;
        }
        break;
      }
    case FLOOR_ON:
      {
        temperatureRequest = CalculateBoilerTemp(heatstate);
        if (floorBlocked && (actualTemperature < (setValue - HYSTERESIS))) {
          heatstate = RADIATOR_ON;
          digitalWrite(RELAYPIN1, 0);
          digitalWrite(RELAYPIN2, 1);
          floorON = 0;
          radiatorON = 1;
          laststate = FLOOR_ON;
          break;
        }
        if (actualTemperature < (setValue - HYSTERESIS)) {
          heatstate = ALL_ON;
          digitalWrite(RELAYPIN2, 1);
          radiatorON = 1;
          laststate = FLOOR_ON;
          break;
        }
        if ((kitchenTemp > (setFloorTemp + HYSTERESIS)) || floorBlocked) {
          temperatureRequest = 0.0;
          boilerON = 0;
          heatstate = PUMPOVERRUN;
          laststate = FLOOR_ON;
        }
        break;
      }
    case ALL_ON:
      {
        temperatureRequest = CalculateBoilerTemp(heatstate);
        if (floorBlocked && (actualTemperature > (setValue + HYSTERESIS))) {
          temperatureRequest = 0.0;
          digitalWrite(RELAYPIN2, 0);
          boilerON = 0;
          radiatorON = 0;
          heatstate = PUMPOVERRUN;
          laststate = ALL_ON;
          break;
        }
        if (actualTemperature > (setValue + HYSTERESIS)) {
          heatstate = FLOOR_ON;
          digitalWrite(RELAYPIN2, 0);
          radiatorON = 0;
          laststate = ALL_ON;
          break;
        }
        if ((kitchenTemp > (setFloorTemp + HYSTERESIS)) || floorBlocked) {
          digitalWrite(RELAYPIN1, 0);
          floorON = 0;
          heatstate = RADIATOR_ON;
          laststate = ALL_ON;
          break;
        }
        break;
      }
    case PUMPOVERRUN:
      {
        if (laststate != PUMPOVERRUN) {
          aftercirc = millis();
          laststate = PUMPOVERRUN;
          break;
        }
        if (millis() - aftercirc > AFTERCIRCTIME) {
          heatstate = OFF;
          laststate = PUMPOVERRUN;
          break;
        }
        break;
      }
  }
  SetRelays();
  Serial.printf("DIAG heat: state=%d last=%d R1(%d)=%d R2(%d)=%d actual=%.2f set=%.2f kitchen=%.2f setFloor=%.2f flame=%d water=%.1f floorBlocked=%d\n",
                heatstate, laststate, RELAYPIN1, digitalRead(RELAYPIN1), RELAYPIN2, digitalRead(RELAYPIN2),
                actualTemperature, setValue, kitchenTemp, setFloorTemp, flameON, waterTemperature, floorBlocked);
}

// DIAG: kazán-diagnosztika soros portra, hívásonként egy OpenTherm-kérés
void BoilerDiag(int item) {
  unsigned long r;

  switch (item) {
    case 0:
      {
        r = ot.sendRequest(ot.buildSetBoilerStatusRequest(boilerON, 1, 0, 0, 0));
        Serial.printf("DIAG status: %s", OpenTherm::statusToString(ot.getLastResponseStatus()));
        if (ot.isValidResponse(r)) {
          byte f = r & 0xFF;
          Serial.printf(" fault=%d CH=%d DHW=%d flame=%d diag=%d", f & 1, (f >> 1) & 1, (f >> 2) & 1, (f >> 3) & 1, (f >> 6) & 1);
        }
        Serial.println();
        break;
      }
    case 1:
      {
        r = ot.sendRequest(OpenTherm::buildRequest(OpenThermMessageType::READ_DATA, OpenThermMessageID::ASFflags, 0));
        if (ot.isValidResponse(r)) {
          byte a = (r >> 8) & 0xFF;
          Serial.printf("DIAG ASF: flags=0x%02X (service=%d lockout=%d lowWater=%d gasFlame=%d airPress=%d overTemp=%d) OEM=%u\n",
                        a, a & 1, (a >> 1) & 1, (a >> 2) & 1, (a >> 3) & 1, (a >> 4) & 1, (a >> 5) & 1, (unsigned)(r & 0xFF));
        } else {
          Serial.printf("DIAG ASF: %s\n", OpenTherm::statusToString(ot.getLastResponseStatus()));
        }
        break;
      }
    case 2:
      {
        r = ot.sendRequest(OpenTherm::buildRequest(OpenThermMessageType::READ_DATA, OpenThermMessageID::OEMDiagnosticCode, 0));
        if (ot.isValidResponse(r)) {
          Serial.printf("DIAG OEMdiag: %u\n", OpenTherm::getUInt(r));
        } else {
          Serial.printf("DIAG OEMdiag: %s\n", OpenTherm::statusToString(ot.getLastResponseStatus()));
        }
        break;
      }
    case 3:
      {
        Serial.printf("DIAG Tboiler=%.1f boilerON=%d req=%.1f\n", ot.getBoilerTemperature(), boilerON, temperatureRequest);
        break;
      }
    case 4:
      {
        Serial.printf("DIAG Tret=%.1f\n", ot.getReturnTemperature());
        break;
      }
  }
}

// A percenkénti munka egy lépése. Két lépés között mindig megy OpenTherm-üzenet a kazánnak,
// így a mérések és a lekérdezések nem tartják fel. Igaz, ha ez volt az utolsó lépés.
bool MainTask() {
  static int step = 0;

  switch (step) {
    case 0:
      {
        StartWaterTemp();
        break;
      }
    case 1:
      {
        if (millis() - waterTempStart < DS18B20_CONVTIME) {
          return false;  // még mér, a következő körben újra
        }
        GetWaterTemp();
        UpdateSource(SRC_PRIMARY, ReadSource(SRC_PRIMARY));
        break;
      }
    case 2:
      {
        UpdateSource(SRC_KITCHEN, ReadSource(SRC_KITCHEN));
        break;
      }
    case 3:
      {
        ReadSetpoint();
        break;
      }
    case 4:
      {
        SelectTemperatures();
        ManageHeating();
        break;
      }
    default:
      {
        BoilerDiag(step - 5);
        break;
      }
  }
  step++;
  if (step >= 10) {
    step = 0;
    return true;
  }
  return false;
}

void IRAM_ATTR handleInterrupt() {
  ot.handleInterrupt();
}

float CalculateBoilerTemp(HEAT_SM controlState) {
  float boilerTemp;
  float errorSignal;

  if (FLOOR_ON == controlState) {
    errorSignal = setFloorTemp + HYSTERESIS - kitchenTemp;
    boilerTemp = 30.0 + errorSignal * 50.0;
  } else {
    errorSignal = setValue + HYSTERESIS - actualTemperature;
    boilerTemp = FLOOR_TEMP + errorSignal * 100.0;
  }
  if (boilerTemp > RADIATOR_TEMP) {
    boilerTemp = RADIATOR_TEMP;
  }
  if (emergencyMode && (boilerTemp > EMERGENCY_WATERTEMP)) {
    boilerTemp = EMERGENCY_WATERTEMP;
  }
  if (boilerTemp < 0.0) {
    boilerTemp = 0.0;
  }
  D_print("boilerTemp: ");
  D_println(boilerTemp);
  return boilerTemp;
}

void ProcessOpenTherm() {
  unsigned long request;
  unsigned long response;
  int otErrorCounter = 0;

  if (!boilerON) {
    request = ot.buildSetBoilerStatusRequest(0, 1, 0, 0, 0);
    flameON = 0;
  } else {
    request = ot.buildSetBoilerStatusRequest(1, 1, 0, 0, 0);
    response = ot.sendRequest(request);
    flameON = ot.isFlameOn(response);
    request = ot.buildSetBoilerTemperatureRequest(temperatureRequest);
  }
  response = ot.sendRequest(request);

  while (!ot.isValidResponse(response)) {
    otErrorCounter++;
    response = ot.sendRequest(request);
    ErrorManager(OT_ERROR, otErrorCounter, 5);
    if (otErrorCounter >= 5) {
      return;
    }
  }
  ErrorManager(OT_ERROR, 0, 5);
}

void ErrorManager(ERROR_T errorID, int errorCounter, int errorLimit) {
  static byte errorMask = B00000000;
  static byte prevErrorMask = B00000000;

  if ((errorCounter == 0) && (errorMask & errorID)) {
    errorMask ^= errorID;
    prevErrorMask = errorMask;
  }

  if (errorCounter < errorLimit) {
    return;
  }

  errorMask |= errorID;
  if (errorMask == prevErrorMask) {
    return;
  } else {
    prevErrorMask = errorMask;
  }

  switch (errorID) {
    case DS18B20_ERROR:
      {
        break;
      }
    case TRANSM0_ERROR:
      {
        break;
      }
    case TRANSM1_ERROR:
      {
        break;
      }
    case OT_ERROR:
      {
        break;
      }
    case DISPLAY_ERROR:
      {
        break;
      }
    default:
      {
        break;
      }
  }
}

// Task watchdog a loop taszkra; a core minden loop() előtt eteti
void StartWatchdog() {
  esp_task_wdt_config_t wdtConfig = { .timeout_ms = WDT_TIMEOUT, .idle_core_mask = (1 << 0), .trigger_panic = true };
  if (esp_task_wdt_reconfigure(&wdtConfig) == ESP_ERR_INVALID_STATE) {
    esp_task_wdt_init(&wdtConfig);
  }
  enableLoopWDT();
}

void setup() {
  D_SerialBegin(115200)
    delay(100);
  Serial.printf("DIAG boot: reset reason=%d (1=power-on, 3=sw, 4=panic, 5/6/7=watchdog, 9=brownout)\n", (int)esp_reset_reason());
  pinMode(RELAYPIN1, OUTPUT);
  pinMode(RELAYPIN2, OUTPUT);
  pinMode(WATERPIN, INPUT);
  digitalWrite(RELAYPIN1, 0);
  digitalWrite(RELAYPIN2, 0);

  StartWatchdog();
  prefs.begin("thermostat", false);
  setValue = prefs.getFloat("setValue", setValue);
  setFloorTemp = setValue;

  FindWaterSensor();
  delay(100);

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);

  // Wait for connection
  unsigned long wifitimeout = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    if (millis() - wifitimeout > TIMEOUT) {
      break;
    }
  }

  ArduinoOTA.setHostname("thermostat");
  ArduinoOTA.setPassword(otaPassword);
  ArduinoOTA.onStart(StopHeatingForOTA);  // frissítés alatt a loop() áll, a kazán álljon le
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {  // OTA alatt a loop() áll, itt kell etetni
    esp_task_wdt_reset();
  });
  ArduinoOTA.begin();

  ot.begin(handleInterrupt);
}

// A vezérlés a loop()-ban fut (core 1), nem Ticker-ben: az OpenTherm sendRequest() foglaltan vár,
// az esp_timer taszkban (core 0) ez kiéheztette az IDLE0-t -> task watchdog reset fűtés közben.
void loop() {
  static unsigned long lastMain = millis();
  static unsigned long lastOT = millis();
  static bool mainRunning = 1;  // indulás után azonnal mér
  ArduinoOTA.handle();
  if (otaStopped) {  // sikeres OTA után újraindul, ide csak megszakadt frissítés után jut
    otaStopped = 0;
    SetRelays();  // a kazán a következő ProcessOpenTherm()-ben kapja vissza a kérést
  }
  if (millis() - lastOT >= OTTIMER) {
    lastOT = millis();
    ProcessOpenTherm();
    if (mainRunning) {
      mainRunning = !MainTask();
    }
  }
  if (!mainRunning && (millis() - lastMain >= MAINTIMER)) {
    lastMain = millis();
    mainRunning = 1;
  }
  delay(10);
}
