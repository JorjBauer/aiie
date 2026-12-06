#include <ctype.h> // isgraph

#include "teensy-display.h"
#include "iocompat.h"

#include "appleui.h"

#include "globals.h"
#include "applevm.h"

#include "RA8875_t4.h"
#include "ILI9341_wrap.h"

#include "images.h"

uint8_t *dmaBuffer = NULL;
uint16_t *dmaBuffer16 = NULL;

#include <SPI.h>

#define PIN_RST 8
#define PIN_DC 9
#define PIN_CS 0
#define PIN_MOSI 26
#define PIN_MISO 1
#define PIN_SCK 27

TeensyDisplay::TeensyDisplay()
{
  driveIndicator[0] = driveIndicator[1] = true; // assume on so they will redraw immediately the first time

  shellImage = NULL;
  d1OpenImage = d1ClosedImage = d2OpenImage = d2ClosedImage = NULL;
  hdLoadedImage = hdEmptyImage = NULL;
  hd1LoadedImage = hd1EmptyImage = hd2LoadedImage = hd2EmptyImage = NULL;
  appleImage = NULL;
  
  // FIXME abstract pin number, don't hard code it
  pinMode(11, INPUT_PULLUP);
  delay(10); // let it rise before reading it
  
  if (digitalRead(11)) {
    // Default: use older, smaller but faster, ILI display if pin 11 is not connected to ground
    Serial.println("    using ILI9341 display");
    use8875 = false;
    
    dmaBuffer16 = (uint16_t *)malloc((320*240)*2+32); // malloc() happens in the DMAMEM area (RAM2)
    // And we have to be sure dmaBuffer16 is 32-byte aligned for DMA purposes
    // so we intentionally alloc'd an extra 32 bytes in order to shift here
    dmaBuffer16 = (uint16_t *)(((uintptr_t)dmaBuffer16 + 32) &
                               ~((uintptr_t)(31)));
  
    tft = new ILI9341_Wrap(PIN_CS, PIN_RST, PIN_MOSI, PIN_SCK, PIN_MISO, PIN_DC);

    // Load the 9341 images
    getImageInfoAndData(IMG_9341_SHELL, &shellWidth, &shellHeight, &shellImage);
    getImageInfoAndData(IMG_9341_D1OPEN, &driveWidth, &driveHeight, &d1OpenImage);
    getImageInfoAndData(IMG_9341_D1CLOSED, &driveWidth, &driveHeight, &d1ClosedImage);
    getImageInfoAndData(IMG_9341_D2OPEN, &driveWidth, &driveHeight, &d2OpenImage);
    getImageInfoAndData(IMG_9341_D2CLOSED, &driveWidth, &driveHeight, &d2ClosedImage);
    getImageInfoAndData(IMG_9341_APPLEBATTERY, &appleImageWidth, &appleImageHeight, &appleImage);
    
    tft->begin(50000000u);
    tft->setFrameBuffer((uint8_t *)dmaBuffer16);
  } else {
    // If someone grounded pin 11, then use the new RA8875 display
    Serial.println("    using RA8875 display");
    use8875 = true;

    dmaBuffer = (uint8_t *)malloc(800*480+32); // malloc() happens in the DMAMEM area (RAM2)
    // And we have to be sure dmaBuffer is 32-byte aligned for DMA purposes
    // so we intentionally alloc'd an extra 32 bytes in order to shift here
    dmaBuffer = (uint8_t *)(((uintptr_t)dmaBuffer + 32) &
                            ~((uintptr_t)(31)));
    
    tft = new RA8875_t4(PIN_CS, PIN_RST, PIN_MOSI, PIN_SCK, PIN_MISO);

    // Load the 8875 images
    getImageInfoAndData(IMG_8875_SHELL, &shellWidth, &shellHeight, &shellImage);
    getImageInfoAndData(IMG_8875_D1OPEN, &driveWidth, &driveHeight, &d1OpenImage);
    getImageInfoAndData(IMG_8875_D1CLOSED, &driveWidth, &driveHeight, &d1ClosedImage);
    getImageInfoAndData(IMG_8875_D2OPEN, &driveWidth, &driveHeight, &d2OpenImage);
    getImageInfoAndData(IMG_8875_D2CLOSED, &driveWidth, &driveHeight, &d2ClosedImage);
    getImageInfoAndData(IMG_8875_HDLOADED, &driveWidth, &driveHeight, &hdLoadedImage);
    getImageInfoAndData(IMG_8875_HDEMPTY, &driveWidth, &driveHeight, &hdEmptyImage);
    getImageInfoAndData(IMG_8875_HD1LOADED, &driveWidth, &driveHeight, &hd1LoadedImage);
    getImageInfoAndData(IMG_8875_HD1EMPTY, &driveWidth, &driveHeight, &hd1EmptyImage);
    getImageInfoAndData(IMG_8875_HD2LOADED, &driveWidth, &driveHeight, &hd2LoadedImage);
    getImageInfoAndData(IMG_8875_HD2EMPTY, &driveWidth, &driveHeight, &hd2EmptyImage);
    getImageInfoAndData(IMG_8875_APPLEBATTERY, &appleImageWidth, &appleImageHeight, &appleImage);
    // 30MHz: solid performance, 9 FPS
    // 57.5MHz: solid performance, 14/15 FPS
    // 60MHz: unexpected palatte shifts & (may be audio overruns, needs checking since bumping up buffer sizes) 17 FPS
    // And I can't get the SPI bus working at 80MHz or higher. Not sure why yet...
    tft->begin(57500000);
    tft->setFrameBuffer((uint8_t *)dmaBuffer);
  }

  tft->fillWindow();
}

TeensyDisplay::~TeensyDisplay()
{
  /* FIXME: we mucked with these after alloc to align them, so we can't free them from their offset addresses; need to keep track of the original malloc'd address instead
  if (dmaBuffer)
    free(dmaBuffer);
  if (dmaBuffer16)
    free(dmaBuffer16);
  */
}

// Take one of the abstracted image constants, figure out which one it
// is based on the current display, and display it via
// drawImageOfSizeAt.

void TeensyDisplay::drawUIImage(uint8_t imageIdx)
{
  switch (imageIdx) {
  case IMG_SHELL:
    drawImageOfSizeAt(shellImage, shellWidth, shellHeight, 0, 0);
    break;
  case IMG_D1OPEN:
    drawImageOfSizeAt(d1OpenImage, driveWidth, driveHeight,
                      use8875 ? 4 : 55,
                      use8875 ? LATCH1_Y_8875 : 216);
    break;
  case IMG_D1CLOSED:
    drawImageOfSizeAt(d1ClosedImage, driveWidth, driveHeight,
                      use8875 ? 4 : 55,
                      use8875 ? LATCH1_Y_8875 : 216);
    break;
  case IMG_D2OPEN:
    drawImageOfSizeAt(d2OpenImage, driveWidth, driveHeight,
                      use8875 ? 4 : 189,
                      use8875 ? LATCH2_Y_8875 : 216);
    break;
  case IMG_D2CLOSED:
    drawImageOfSizeAt(d2ClosedImage, driveWidth, driveHeight,
                      use8875 ? 4 : 189,
                      use8875 ? LATCH2_Y_8875 : 216);
    break;
  case IMG_HDLOADED:
    if (use8875) drawImageOfSizeAt(hdLoadedImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD_Y_8875);
    break;
  case IMG_HDEMPTY:
    if (use8875) drawImageOfSizeAt(hdEmptyImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD_Y_8875);
    break;
  case IMG_HD1LOADED:
    if (use8875) drawImageOfSizeAt(hd1LoadedImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD_Y_8875);
    break;
  case IMG_HD1EMPTY:
    if (use8875) drawImageOfSizeAt(hd1EmptyImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD_Y_8875);
    break;
  case IMG_HD2LOADED:
    if (use8875) drawImageOfSizeAt(hd2LoadedImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD2_Y_8875);
    break;
  case IMG_HD2EMPTY:
    if (use8875) drawImageOfSizeAt(hd2EmptyImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD2_Y_8875);
    break;
  case IMG_D1BLANK:
  case IMG_D2BLANK:
  case IMG_HDBLANK:
  case IMG_HD2BLANK:
    // No card behind this latch: paint the shell back over it (8875 only;
    // the small shell keeps its fixed latches).
    if (use8875) {
      uint16_t y0 = (imageIdx == IMG_D1BLANK) ? LATCH1_Y_8875 :
	(imageIdx == IMG_D2BLANK) ? LATCH2_Y_8875 :
	(imageIdx == IMG_HDBLANK) ? LATCHHD_Y_8875 : LATCHHD2_Y_8875;
      for (uint16_t y = 0; y < driveHeight; y++)
	for (uint16_t x = 0; x < driveWidth; x++)
	  drawPixel(LATCH_X_8875 + x, y0 + y, 0xCE37);
    }
    break;
  case IMG_APPLEBATTERY:
    // FIXME ***
    break;
  }
}

void TeensyDisplay::drawDriveActivity(int8_t drive0, int8_t drive1, int8_t hd, int8_t hd2)
{
  // Always repaint both: the UI only asks when a state changed or when the
  // drive-door image, which overlaps the LEDs, was just redrawn over them.
  // Skipping an LED whose state "has not changed" left a spinning drive
  // with a dark light after every disk insert.
  for (int y=0; y<(use8875 ? LED_HEIGHT_8875 : LED_HEIGHT_9341); y++) {
    for (int x=0; x<(use8875 ? LED_WIDTH_8875 : LED_WIDTH_9341); x++) {
      if (drive0 >= 0)
	drawPixel(x+(use8875 ? LED1_X_8875 : LED1_X_9341), y+(use8875 ? LED1_Y_8875 : LED1_Y_9341), drive0 ? 0xFA00 : 0x58A2);
      if (drive1 >= 0)
	drawPixel(x+(use8875 ? LED2_X_8875 : LED2_X_9341), y+(use8875 ? LED2_Y_8875 : LED2_Y_9341), drive1 ? 0xFA00 : 0x58A2);
      if (use8875 && hd >= 0)
	drawPixel(x+LEDHD_X_8875, y+LEDHD_Y_8875, hd ? 0xFA00 : 0x58A2);
      if (use8875 && hd2 >= 0)
	drawPixel(x+LEDHD_X_8875, y+LEDHD2_Y_8875, hd2 ? 0xFA00 : 0x58A2);
    }
  }
  driveIndicator[0] = drive0;
  driveIndicator[1] = drive1;
}

void TeensyDisplay::drawWiFiSignal(uint8_t litLevels, uint16_t litColor, uint16_t dimColor)
{
  const int16_t cx    = use8875 ? WIFI_X_8875     : WIFI_X_9341;   // dot (base) x
  const int16_t cy    = use8875 ? WIFI_Y_8875     : WIFI_Y_9341;   // dot (base) y
  const int16_t rstep = use8875 ? WIFI_RSTEP_8875 : WIFI_RSTEP_9341;
  const int16_t dotr  = use8875 ? WIFI_DOTR_8875  : WIFI_DOTR_9341;
  const int16_t r3    = 3 * rstep;                                 // outermost arc

  // Solid black background behind the whole symbol, so it reads clearly over the
  // shell art regardless of the dim (grey) state. Hugs the (narrow) fan rather
  // than the full radius, so the box is not wider than the icon.
  const int16_t bxw = 2 * rstep + 2;   // box half-width
  for (int16_t y = cy - r3 - 1; y <= cy + dotr + 1; y++)
    for (int16_t x = cx - bxw; x <= cx + bxw; x++)
      drawPixel(x, y, 0x0000);

  // The dot at the base (lit whenever anything is active).
  uint16_t dotColor = (litLevels >= 1) ? litColor : dimColor;
  for (int16_t dy = -dotr; dy <= dotr; dy++)
    for (int16_t dx = -dotr; dx <= dotr; dx++)
      if (dx * dx + dy * dy <= dotr * dotr + 1)
        drawPixel(cx + dx, cy + dy, dotColor);

  // Three concentric arcs -- the top ~120-degree fan of circles centered on the
  // dot. Arc k (1..3) is lit when k <= litLevels.
  for (int16_t dy = -r3 - 1; dy <= -1; dy++) {
    int16_t up = -dy;                             // height above the dot
    for (int16_t dx = -r3 - 1; dx <= r3 + 1; dx++) {
      int16_t adx = dx < 0 ? -dx : dx;
      if (adx > up) continue;                     // outside the ~+-45 deg fan (narrower)
      int32_t d2 = (int32_t)dx * dx + (int32_t)dy * dy;
      for (uint8_t k = 1; k <= 3; k++) {
        int16_t r = k * rstep;
        // 1px-thick ring: (r-0.5)^2 <= d2 <= (r+0.5)^2, done in integers.
        if (4 * d2 >= (int32_t)(2 * r - 1) * (2 * r - 1) &&
            4 * d2 <= (int32_t)(2 * r + 1) * (2 * r + 1)) {
          drawPixel(cx + dx, cy + dy, (k <= litLevels) ? litColor : dimColor);
          break;
        }
      }
    }
  }
}

// *** this probably needs to be private now FIXME
void TeensyDisplay::drawImageOfSizeAt(const uint8_t *img,
				      uint16_t sizex, uint16_t sizey, 
				      uint16_t wherex, uint16_t wherey)
{
  const uint8_t *p = img;
  for (uint16_t y=0; y<sizey; y++) {
    for (uint16_t x=0; x<sizex; x++) {
      uint16_t v = pgm_read_byte(p++);
      v <<= 8;
      v |= pgm_read_byte(p++);
      tft->drawPixel(x+wherex, y+wherey, v);
    }
  }
}

// "LOW BATTERY" in red on a black box, centered in the 13 rows of
// bezel above the //e's picture. With show==false, the shell image goes
// back over the box.
// FIXME: just the ILI9341; the RA8875's shell is laid out differently
// and needs some attention
void TeensyDisplay::drawBatteryWarning(bool show)
{
  if (use8875 || !shellImage)
    return;
  static const char msg[] = "LOW BATTERY";
  const uint16_t w = (sizeof(msg) - 1) * 8 + 8, h = 11;
  const uint16_t x0 = (ILI9341_WIDTH - w) / 2, y0 = 1;
  for (uint16_t y = y0; y < y0 + h; y++) {
    for (uint16_t x = x0; x < x0 + w; x++) {
      uint16_t c = 0x0000;
      if (!show) {
        const uint8_t *p = shellImage + (y * shellWidth + x) * 2;
        c = (pgm_read_byte(p) << 8) | pgm_read_byte(p + 1);
      }
      tft->drawPixel(x, y, c);
    }
  }
  if (!show)
    return;
  for (uint16_t i = 0; msg[i]; i++) {
    const unsigned char *g = PhysicalDisplay::glyphFor(msg[i]);
    for (uint16_t row = 0; row < 8; row++)
      for (uint16_t col = 0; col < 7; col++)
        if (g[row] & (1 << col))
          tft->drawPixel(x0 + 4 + i * 8 + col, y0 + 2 + row, 0xF800);
  }
}

uint16_t *TeensyDisplay::frame16()
{
  return use8875 ? NULL : dmaBuffer16;
}

void TeensyDisplay::blit()
{
  if (!tft)
    return;
  
  // Start updates, if they're not running already
  if (!tft->asyncUpdateActive())
    tft->updateScreenAsync(true);

  // draw overlay, if any, occasionally
  {
    static uint32_t nextMessageTime = 0;
    if (millis() >= nextMessageTime) {
      if (overlayMessage[0]) {
        if (use8875) {
          drawString(M_SELECTDISABLED, 1, RA8875_HEIGHT-18, overlayMessage);
        } else {
          drawString(M_SELECTDISABLED, 1, ILI9341_HEIGHT - (16+12), overlayMessage);
        }
      }
      nextMessageTime = millis() + 1000;
    }
  }
}

void TeensyDisplay::drawPixel(uint16_t x, uint16_t y, uint16_t color)
{
  tft->drawPixel(x,y,color);
}

void TeensyDisplay::drawPixel(uint16_t x, uint16_t y, uint8_t r, uint8_t g, uint8_t b)
{
  uint16_t color16 = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | ((b & 0xF8) >> 3);

  tft->drawPixel(x,y,color16);
}

void TeensyDisplay::clrScr(uint8_t coloridx)
{
  tft->fillWindow(coloridx);
}

void TeensyDisplay::cachePixel(uint16_t x, uint16_t y, uint8_t coloridx)
{
  tft->cacheApplePixel(x,y,coloridx);
}

// "DoubleWide" means "please double the X because I'm in low-res
// width mode".
void TeensyDisplay::cacheDoubleWidePixel(uint16_t x, uint16_t y, uint8_t coloridx)
{
  tft->cacheDoubleWideApplePixel(x, y, coloridx);
}

uint32_t TeensyDisplay::frameCount()
{
  if (!tft)
    return 0;
  
  return tft->frameCount();
}
