#include "ui.h"
#include "ui_assets.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define FEEDBACK_MS 400        // ennyi ideig fehér a megnyomott ikon, mielőtt lapot vált
#define INFO_TIMEOUT 5000      // 5 sec
#define SETTINGS_TIMEOUT 50000 // 50 sec az utolsó érintéstől

// A TFT_eSPI színei
#define C_WHITE lv_color_hex(0xFFFFFF)
#define C_BLACK lv_color_hex(0x000000)
#define C_RED lv_color_hex(0xFF0000)
#define C_GREEN lv_color_hex(0x00FF00)
#define C_BLUE lv_color_hex(0x0000FF)
#define C_GOLD lv_color_hex(0xFFD700)

typedef void (*Action)();

static UiCallbacks cb;
static lv_obj_t *mainScreen, *infoScreen, *settingsScreen;
static lv_obj_t *mainTemp;
static lv_obj_t *infoDate, *infoTime, *infoTemp, *infoHum, *infoPres;
static lv_obj_t *actualLabel, *newLabel;
static lv_timer_t *pageTimer;      // visszalépés a főoldalra
static lv_obj_t *pendingIcon;      // megnyomott ikon, a művelete FEEDBACK_MS múlva fut
static Action pendingAction;
static float newValue;

static void FormatValue(char *buf, size_t size, float value, const char *unit) {
  if (isnan(value)) {
    snprintf(buf, size, "--.-%s", unit);
  } else {
    snprintf(buf, size, "%.1f%s", value, unit);
  }
}

static void SetText(lv_obj_t *label, const char *text) {
  if (strcmp(lv_label_get_text(label), text) != 0) {
    lv_label_set_text(label, text);
  }
}

static void SetValue(lv_obj_t *label, float value, const char *unit) {
  char buf[24];
  FormatValue(buf, sizeof(buf), value, unit);
  SetText(label, buf);
}

static lv_obj_t *MakeScreen() {
  lv_obj_t *scr = lv_obj_create(NULL);
  lv_obj_remove_style_all(scr);
  lv_obj_set_style_bg_color(scr, C_BLACK, 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_set_style_text_color(scr, C_WHITE, 0);
  lv_obj_set_scrollable(scr, false);
  return scr;
}

static lv_obj_t *MakeLabel(lv_obj_t *parent, const lv_font_t *font, int x, int y, const char *text) {
  lv_obj_t *label = lv_label_create(parent);
  lv_obj_remove_style_all(label);
  lv_obj_set_style_text_font(label, font, 0);
  int top = font == &font_170 ? font_170_top : font == &font_50 ? font_50_top : font_30_top;
  lv_obj_set_pos(label, x, y - top);
  lv_label_set_text(label, text);
  return label;
}

static lv_obj_t *MakeImage(lv_obj_t *parent, const lv_image_dsc_t *img, lv_color_t color, int x, int y) {
  lv_obj_t *obj = lv_image_create(parent);
  lv_obj_remove_style_all(obj);
  lv_image_set_src(obj, img);
  lv_obj_set_style_image_recolor(obj, color, 0);
  lv_obj_set_style_image_recolor_opa(obj, LV_OPA_COVER, 0);
  lv_obj_set_pos(obj, x, y);
  return obj;
}

static lv_obj_t *MakeButton(lv_obj_t *parent, const lv_image_dsc_t *img, lv_color_t color, int x, int y, int extraArea) {
  lv_obj_t *obj = MakeImage(parent, img, color, x, y);
  lv_obj_set_clickable(obj, true);
  lv_obj_set_ext_click_area(obj, extraArea);
  lv_obj_set_style_bg_color(obj, C_WHITE, LV_STATE_USER_1);
  lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_STATE_USER_1);
  return obj;
}

static void ShowPage(lv_obj_t *screen, uint32_t timeout) {
  lv_screen_load(screen);
  if (timeout) {
    lv_timer_set_period(pageTimer, timeout);
    lv_timer_reset(pageTimer);
    lv_timer_resume(pageTimer);
  } else {
    lv_timer_pause(pageTimer);
  }
}

static void ShowMain() {
  ShowPage(mainScreen, 0);
}

static void ShowInfo() {
  UiInfo info = {};
  char buf[40];

  cb.getInfo(&info);
  if (info.timeValid) {
    snprintf(buf, sizeof(buf), "%i-%02i-%02i", info.time.tm_year + 1900, info.time.tm_mon + 1, info.time.tm_mday);
    SetText(infoDate, buf);
    snprintf(buf, sizeof(buf), "%02i:%02i:%02i", info.time.tm_hour, info.time.tm_min, info.time.tm_sec);
    SetText(infoTime, buf);
  } else {
    SetText(infoDate, "----------");
    SetText(infoTime, "--:--:--");
  }
  SetValue(infoTemp, info.temperature, "  °C");
  SetValue(infoHum, info.humidity, " %");
  SetValue(infoPres, info.pressure, " mbar");
  ShowPage(infoScreen, INFO_TIMEOUT);
}

static void ShowSettings() {
  newValue = cb.getSetpoint();
  SetValue(actualLabel, newValue, "  °C");
  SetValue(newLabel, newValue, "  °C");
  ShowPage(settingsScreen, SETTINGS_TIMEOUT);
}

static void SaveSetpoint() {
  cb.setSetpoint(newValue);
  ShowMain();
}

static void PageTimeout(lv_timer_t *) {
  if (!pendingAction) {  // egy épp megnyomott gomb művelete elsőbbséget kap
    ShowMain();
  }
}

static void RunPending(lv_timer_t *) {
  Action action = pendingAction;
  pendingAction = NULL;
  lv_obj_remove_state(pendingIcon, LV_STATE_USER_1);
  action();
}

// Lapváltó ikon: fehérre vált, a művelet rövid késéssel fut
static void NavPressed(lv_event_t *e) {
  if (pendingAction) {
    return;
  }
  pendingIcon = lv_event_get_target_obj(e);
  pendingAction = (Action)lv_event_get_user_data(e);
  lv_obj_add_state(pendingIcon, LV_STATE_USER_1);
  lv_timer_t *timer = lv_timer_create(RunPending, FEEDBACK_MS, NULL);
  lv_timer_set_repeat_count(timer, 1);
}

// Nyíl: nyomva tartva ismétel
static void ArrowEvent(lv_event_t *e) {
  lv_event_code_t code = lv_event_get_code(e);
  lv_obj_t *obj = lv_event_get_target_obj(e);

  if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
    lv_obj_remove_state(obj, LV_STATE_USER_1);
    return;
  }
  if ((code != LV_EVENT_PRESSED && code != LV_EVENT_LONG_PRESSED_REPEAT) || pendingAction) {
    return;
  }
  lv_obj_add_state(obj, LV_STATE_USER_1);
  newValue += lv_event_get_user_data(e) ? SETPOINT_STEP : -SETPOINT_STEP;
  newValue = LV_CLAMP(SETPOINT_MIN, newValue, SETPOINT_MAX);
  SetValue(newLabel, newValue, "  °C");
  lv_timer_reset(pageTimer);
}

void UiSetTemperature(float temperature) {
  SetValue(mainTemp, temperature, " °C");
}

void UiInit(const UiCallbacks &callbacks) {
  lv_obj_t *obj;

  cb = callbacks;
  pageTimer = lv_timer_create(PageTimeout, INFO_TIMEOUT, NULL);
  lv_timer_pause(pageTimer);

  mainScreen = MakeScreen();
  mainTemp = MakeLabel(mainScreen, &font_170, 20, 40, "--.- °C");
  obj = MakeButton(mainScreen, &img_settings, C_GOLD, 298, 246, 15);
  lv_obj_add_event_cb(obj, NavPressed, LV_EVENT_PRESSED, (void *)ShowSettings);
  obj = MakeButton(mainScreen, &img_info, C_BLUE, 394, 246, 22);
  lv_obj_add_event_cb(obj, NavPressed, LV_EVENT_PRESSED, (void *)ShowInfo);

  infoScreen = MakeScreen();
  infoDate = MakeLabel(infoScreen, &font_30, 10, 10, "");
  infoTime = MakeLabel(infoScreen, &font_30, 300, 10, "");
  MakeLabel(infoScreen, &font_30, 10, 50, "Nappali: ");
  infoTemp = MakeLabel(infoScreen, &font_30, 160, 50, "");
  MakeLabel(infoScreen, &font_50, 10, 210, "Para: ");
  infoHum = MakeLabel(infoScreen, &font_50, 160, 210, "");
  MakeLabel(infoScreen, &font_50, 10, 270, "Nyomas: ");
  infoPres = MakeLabel(infoScreen, &font_50, 160, 270, "");

  settingsScreen = MakeScreen();
  MakeImage(settingsScreen, &img_thermometer, C_WHITE, 10, 55);
  obj = MakeButton(settingsScreen, &img_arrow_up, C_RED, 120, 40, 25);
  lv_obj_add_event_cb(obj, ArrowEvent, LV_EVENT_ALL, (void *)1);
  obj = MakeButton(settingsScreen, &img_arrow_down, C_BLUE, 120, 200, 25);
  lv_obj_add_event_cb(obj, ArrowEvent, LV_EVENT_ALL, NULL);
  obj = MakeButton(settingsScreen, &img_cancel, C_RED, 280, 250, 10);
  lv_obj_add_event_cb(obj, NavPressed, LV_EVENT_PRESSED, (void *)ShowMain);
  obj = MakeButton(settingsScreen, &img_check, C_GREEN, 410, 250, 10);
  lv_obj_add_event_cb(obj, NavPressed, LV_EVENT_PRESSED, (void *)SaveSetpoint);
  // A régi program a 0. oszlopban kezdődő szöveget a betű bal margójával balra húzta
  MakeLabel(settingsScreen, &font_50, 210 - 2, 40, "Actual:");
  actualLabel = MakeLabel(settingsScreen, &font_50, 340, 40, "");
  MakeLabel(settingsScreen, &font_50, 210 - 2, 135, "New:");
  newLabel = MakeLabel(settingsScreen, &font_50, 340, 135, "");

  ShowMain();
}
