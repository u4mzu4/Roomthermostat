#pragma once
#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif
extern const lv_font_t font_30, font_50, font_170;
extern const int font_30_top, font_50_top, font_170_top;  // a sor teteje ennyivel van a TFT_eSPI-féle y fölött
extern const lv_image_dsc_t img_thermometer, img_settings, img_info, img_arrow_down, img_arrow_up, img_check, img_cancel;
#ifdef __cplusplus
}
#endif
