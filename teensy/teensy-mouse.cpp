#include <Arduino.h>
#include "teensy-mouse.h"

#include "globals.h"

#include "applevm.h"

TeensyMouse::TeensyMouse() : PhysicalMouse()
{
  xpos = ypos = 0;
  button = false;
  xFraction = yFraction = 0;
}

TeensyMouse::~TeensyMouse()
{
}

void TeensyMouse::gotMouseEvent(uint32_t buttonState, int32_t x, int32_t y)
{
  xpos += x; ypos += y;

  if (xpos < lowClamp[XCLAMP]) xpos=lowClamp[XCLAMP];
  if (xpos > highClamp[XCLAMP]) xpos=highClamp[XCLAMP];
  if (ypos < lowClamp[YCLAMP]) ypos = lowClamp[YCLAMP];
  if (ypos > highClamp[YCLAMP]) ypos = highClamp[YCLAMP];
}

void TeensyMouse::mouseButtonEvent(bool state)
{
  button = state;
}

// How far to move for a paddle reading (0-255, centered on 128):
// nothing in a dead zone around the middle, then up to STICK_MAX
// steps a call at either end. The speed is in 16ths of a step, and
// the leftover fraction carries over to the next call, so a small
// push still does someting.
#define STICK_DEAD 24
#define STICK_MAX 6
static int16_t stickSpeed(uint8_t p, int16_t *fraction)
{
  int16_t d = (int16_t)p - 128;
  int16_t mag = (d < 0) ? -d : d;
  if (mag <= STICK_DEAD) {
    *fraction = 0;
    return 0;
  }
  int32_t sixteenths = (int32_t)(mag - STICK_DEAD) * STICK_MAX * 16 / (128 - STICK_DEAD);
  *fraction += (int16_t)((d < 0) ? -sixteenths : sixteenths);
  int16_t steps = *fraction / 16;
  *fraction -= steps * 16;
  return steps;
}

void TeensyMouse::maintainMouse()
{
  if (((AppleVM *)g_vm)->isMouseEnabled()) {
    // only do this if the mouse card is enabled, so we're not incurring
    // analogRead delays constantly
    uint8_t paddle0 = g_paddles->paddle0();
    uint8_t paddle1 = g_paddles->paddle1();
    // The farther the stick is pushed, the faster the mouse goes. It used
    // to move one step a call (60 a second) near either end, and nothing
    // in between, which was too slow to be usable.
    int16_t dx = stickSpeed(paddle0, &xFraction);
    int16_t dy = stickSpeed(paddle1, &yFraction);
    if (dx || dy) {
      gotMouseEvent(button, dx, dy);
    }
  }
}

void TeensyMouse::setPosition(uint16_t x, uint16_t y)
{
  xpos = x;
  ypos = y;
  
  if (xpos < lowClamp[XCLAMP]) xpos=lowClamp[XCLAMP];
  if (xpos > highClamp[XCLAMP]) xpos=highClamp[XCLAMP];
  if (ypos < lowClamp[YCLAMP]) ypos = lowClamp[YCLAMP];
  if (ypos > highClamp[YCLAMP]) ypos = highClamp[YCLAMP];
}

void TeensyMouse::getPosition(uint16_t *x, uint16_t *y)
{
  if (xpos < lowClamp[XCLAMP]) xpos=lowClamp[XCLAMP];
  if (xpos > highClamp[XCLAMP]) xpos=highClamp[XCLAMP];
  if (ypos < lowClamp[YCLAMP]) ypos = lowClamp[YCLAMP];
  if (ypos > highClamp[YCLAMP]) ypos = highClamp[YCLAMP];

  uint16_t outx = xpos;
  uint16_t outy = ypos;

  *x = outx;
  *y = outy;
}

bool TeensyMouse::getButton()
{
  return button;
}
