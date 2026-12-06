#include <Arduino.h>
#include <USBHost_t36.h>
#include "teensy-usb.h"

// There are multiple hubs here because without them, USB ports won't work
// if it's a chained hub device. From what I've read, most hubs are 4-port
// devices -- but there are 7-port hubs, which use 2 chained hub chips, so
// for all the USB ports to work on those hubs we have to have 2 hub objects
// managing them. I've decided to limit this to 2 hub objects.
USBHost myusb;
USBHub hub1(myusb);
USBHub hub2(myusb);

// One could have multiple keyboards? I think I'm not going to support that
// just yet, until I understand all of this better.
KeyboardController keyboard1(myusb);
//KeyboardController keyboard2(myusb);

// KeyboardController is a USBHIDInput, not a standalone USBDriver: it claims HID
// collections through a USBHIDParser, so at least one parser must be registered or
// nothing ever claims the keyboard and no keys are delivered. A device can expose
// several HID interfaces/collections, so register a few parsers (the library's
// keyboard example uses five).
USBHIDParser hid1(myusb);
USBHIDParser hid2(myusb);
USBHIDParser hid3(myusb);
// Two more for the mouse: a keyboard and mouse sharing one receiver
// can have three or four collections of their own
USBHIDParser hid4(myusb);
USBHIDParser hid5(myusb);

// The library's mouse keeps only the latest report's motion, and its
// reports come in at 125Hz or more from the USB interrupt. We read it
// at 60Hz, so we'd lose some of the motion. This adds the motion up
// until we properly consume it.
class AiieMouse : public MouseController {
 public:
  AiieMouse(USBHost &host) : MouseController(host) { dx = dy = 0; }

  // The motion since the last take(), and the current button state
  void take(int *x, int *y, uint8_t *b) {
    __disable_irq();
    *x = dx;
    *y = dy;
    dx = dy = 0;
    __enable_irq();
    *b = getButtons();
  }

  bool connected() { return mydevice != NULL; }

 protected:
  virtual void hid_input_data(uint32_t usage, int32_t value) {
    MouseController::hid_input_data(usage, value);
    if ((usage >> 16) == 1) {
      if ((usage & 0xFFFF) == 0x30)
        dx += value;
      else if ((usage & 0xFFFF) == 0x31)
        dy += value;
    }
  }

 private:
  volatile int32_t dx, dy;
};
AiieMouse mouse1(myusb);
static mouseCallback mouseCb = NULL;
static uint8_t lastButtons = 0;

TeensyUSB::TeensyUSB()
{
}

TeensyUSB::~TeensyUSB()
{
}

void TeensyUSB::init()
{
  myusb.begin();
}

void TeensyUSB::attachKeypress(keyboardCallback cb)
{
  keyboard1.attachRawPress(cb);
  //  keyboard2.attachRawPress(cb);
}

void TeensyUSB::attachKeyrelease(keyboardCallback cb)
{
  keyboard1.attachRawRelease(cb);
  //  keyboard2.attachRawRelease(cb);
}

void TeensyUSB::attachMouse(mouseCallback cb)
{
  mouseCb = cb;
}

void TeensyUSB::maintain()
{
  myusb.Task();

  if (mouseCb) {
    int x, y;
    uint8_t b;
    mouse1.take(&x, &y, &b);
    if (x || y || b != lastButtons)
      mouseCb(x, y, b & 1);
    lastButtons = b;
  }
}

bool TeensyUSB::mouseConnected()
{
  return mouse1.connected();
}

bool TeensyUSB::keyboardConnected()
{
  return (bool)keyboard1;
}

void TeensyUSB::setCapsLED(bool on)
{
  // The library keeps this LED in sync with each Caps Lock press on its own; we
  // only seed it (on connect) so it starts matching the emulator's caps state.
  keyboard1.capsLock(on);
}

uint8_t TeensyUSB::getModifiers()
{
  // FIXME: specifically keyboard1? guess the callbacks need a kb #
  return keyboard1.getModifiers();
}

uint8_t TeensyUSB::getOemKey()
{
  // same FIXME as getModifiers
  return keyboard1.getOemKey();
}
