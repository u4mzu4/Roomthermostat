// WT32-SC01: ST7796 kijelző SPI-n, FT6336 érintő I2C-n (közös busz a BME280-nal)
#pragma once
#include <LovyanGFX.hpp>
#include <Wire.h>

#define TFT_BL 23
#define TOUCH_ADDR 0x38
#define TOUCH_THRESH 40

class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796 panel;
  lgfx::Bus_SPI bus;

public:
  LGFX() {
    auto b = bus.config();
    b.spi_host = SPI2_HOST;
    b.spi_mode = 0;
    b.freq_write = 40000000;
    b.spi_3wire = true;
    b.use_lock = true;
    b.dma_channel = SPI_DMA_CH_AUTO;
    b.pin_sclk = 14;
    b.pin_mosi = 13;
    b.pin_miso = -1;
    b.pin_dc = 21;
    bus.config(b);
    panel.setBus(&bus);

    auto p = panel.config();
    p.pin_cs = 15;
    p.pin_rst = 22;
    p.pin_busy = -1;
    p.readable = false;
    p.bus_shared = false;
    panel.config(p);
    setPanel(&panel);
  }
};

inline void TouchBegin() {
  Wire.beginTransmission(TOUCH_ADDR);
  Wire.write(0x80);  // érzékenységi küszöb
  Wire.write(TOUCH_THRESH);
  Wire.endTransmission();
}

// Fekvő képernyő-koordinátát ad; hamis, ha nincs érintés
inline bool TouchRead(int32_t *x, int32_t *y) {
  uint8_t d[5];
  Wire.beginTransmission(TOUCH_ADDR);
  Wire.write(0x02);
  if (Wire.endTransmission() != 0 || Wire.requestFrom(TOUCH_ADDR, 5) != 5) {
    return false;
  }
  for (uint8_t &b : d) {
    b = Wire.read();
  }
  uint8_t touches = d[0] & 0x0F;
  if (touches == 0 || touches > 2) {
    return false;
  }
  *x = constrain(((d[3] & 0x0F) << 8) | d[4], 0, 479);
  *y = constrain(319 - (((d[1] & 0x0F) << 8) | d[2]), 0, 319);
  return true;
}
