#ifndef __TEENSY_DISPLAY_H
#define __TEENSY_DISPLAY_H

#include <Arduino.h>
#include <SPI.h>
#include "basedisplay.h"

#include "physicaldisplay.h"

class BIOS;

class TeensyDisplay : public PhysicalDisplay {
  friend class BIOS;

 public:
  TeensyDisplay();
  virtual ~TeensyDisplay();
  
  virtual void blit();
  virtual void flush() { };

  virtual void clrScr(uint8_t coloridx);
  virtual uint16_t width() { return use8875 ? 800 : 320; }
  virtual uint16_t height() { return use8875 ? 480 : 240; }

  virtual void drawUIImage(uint8_t imageIdx);
  virtual void drawDriveActivity(int8_t drive0, int8_t drive1, int8_t hd, int8_t hd2);

  // WiFi signal indicator: the round "dot + fanning arcs" symbol on a black
  // background. `litLevels` (0-3) arcs are drawn in litColor, the rest in
  // dimColor: 3/white = connected, N/white-on-grey = connecting (animated),
  // 0/grey = not connected. See WIFI_* in images.h.
  void drawWiFiSignal(uint8_t litLevels, uint16_t litColor, uint16_t dimColor);

  virtual void drawImageOfSizeAt(const uint8_t *img, uint16_t sizex, uint16_t sizey, uint16_t wherex, uint16_t wherey);

  virtual void cacheDoubleWidePixel(uint16_t x, uint16_t y, uint8_t color);
  virtual void cachePixel(uint16_t x, uint16_t y, uint8_t color);

  uint32_t frameCount();

  // The ILI9341's 320x240 RGB565 frame buffer, which the IIgs draws
  // into, or NULL on the RA8875
  uint16_t *frame16();

  // The //e's low battery warning, in the bezel above the picture: shown,
  // or a redraw of the bezel's image
  void drawBatteryWarning(bool show);
 private:
  virtual void drawPixel(uint16_t x, uint16_t y, uint16_t color);
  virtual void drawPixel(uint16_t x, uint16_t y, uint8_t r, uint8_t g, uint8_t b);

  bool driveIndicator[2];

private:
  // These were declared const but are populated in the constructor
  // body via getImageInfoAndData(). With strict modern compilers
  // that's UB (writing to const) and can cause the optimizer to
  // assume they're whatever zero-init value they had, leading to
  // bogus zero widths and out-of-bounds buffer math at runtime.
  uint8_t *shellImage;
  uint16_t shellWidth, shellHeight;
  uint8_t *d1OpenImage;
  uint16_t driveWidth, driveHeight; // assume all the latches are the same width/height
  uint8_t *d1ClosedImage;
  uint8_t *d2OpenImage;
  uint8_t *d2ClosedImage;
  uint8_t *hdLoadedImage;
  uint8_t *hdEmptyImage;
  uint8_t *hd1LoadedImage, *hd1EmptyImage, *hd2LoadedImage, *hd2EmptyImage;
  uint8_t *appleImage;
  uint16_t appleImageWidth, appleImageHeight;

  bool use8875;
  
  BaseDisplay *tft;
};

#endif
