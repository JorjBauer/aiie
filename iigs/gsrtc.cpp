#include <stdio.h>
#include <string.h>
#include <time.h>
#ifdef TEENSYDUINO
#include <Arduino.h>
#endif

#include "gsrtc.h"
#include "gsbram.h"
#include "globals.h"
#include "serialize.h"

#define RTCMAGIC 0x33

GSRTC::GSRTC()
{
  memcpy(bram, gsDefaultBram, sizeof(bram));
  writeProtect = false;
  offset = 0;
  testNow = -1;
  data = 0;
  unhandledCommand = NULL;
  Reset();
}

void GSRTC::Reset()
{
  control = 0;
  state = IDLE;
}

int64_t GSRTC::hostSeconds()
{
  if (testNow >= 0)
    return testNow;

#ifdef TEENSYDUINO
  // The Teensy's own clock already holds local time (the loader sets
  // it from the computer's clock), so there's no time zone wonkiness
  // here (we've already wonkied it up).
  return (int64_t)Teensy3Clock.get() + RTC_EPOCH_1970;
#else
  time_t t = time(NULL);
  struct tm lt;
  localtime_r(&t, &lt);
  return (int64_t)t + lt.tm_gmtoff + RTC_EPOCH_1970;
#endif
}

uint32_t GSRTC::seconds()
{
  return (uint32_t)(hostSeconds() + offset);
}

void GSRTC::setSeconds(uint32_t s)
{
  offset = (int64_t)s - hostSeconds();
}

void GSRTC::writeControl(uint8_t v)
{
  control = v & RTC_CTLBITS;

  // Clearing the select bit ends the transaction
  if (!(v & RTC_SELECT)) {
    state = IDLE;
    return;
  }

  // Bit 7 stays 0: every transfer is done by the time it's read
  if (v & RTC_START)
    transfer(v & RTC_READ);
}

void GSRTC::transfer(bool isRead)
{
  switch (state) {
  case IDLE:
    if (!isRead)
      command(data);
    return;

  case ADDRESS:
    if (isRead)
      return;
    index |= (data >> 2) & 0x1F;
    state = DATA;
    return;

  case DATA:
    // A transfer the wrong way for the command is ignored
    if (isRead != cmdRead)
      return;
    state = DONE;

    if (isRead) {
      if (target == SECONDS)
        data = seconds() >> (8 * index);
      else if (target == BRAM)
        data = bram[index];
      return;
    }

    if (target == PROTECT) {
      writeProtect = data & 0x80;
      return;
    }
    if (writeProtect)
      return;
    if (target == SECONDS) {
      uint32_t s = seconds() & ~(0xFFu << (8 * index));
      setSeconds(s | ((uint32_t)data << (8 * index)));
    } else if (target == BRAM) {
      bram[index] = data;
    }
    return;

  case DONE:
    return;
  }
}

void GSRTC::command(uint8_t cmd)
{
  cmdRead = cmd & 0x80;
  state = DATA;

  if ((cmd & 0x78) == 0x38) {
    target = BRAM;
    index = (cmd & 7) << 5;
    state = ADDRESS;
    return;
  }

  switch (cmd & 0x7C) {
  case 0x00: case 0x04: case 0x08: case 0x0C:
    target = SECONDS;
    index = (cmd >> 2) & 3;
    return;
  case 0x30:
    target = TEST;
    if (!cmdRead)
      return;
    break;
  case 0x34:
    target = PROTECT;
    if (!cmdRead)
      return;
    break;
  }

  state = DONE;
  if (unhandledCommand)
    unhandledCommand(cmd);
}

bool GSRTC::Serialize(int8_t fd)
{
  serializeMagic(RTCMAGIC);
  serialize8(writeProtect);
  serialize8(cmdRead);
  serialize8(index);
  serialize8(data);
  serialize8(control);
  serialize8(state);
  serialize8(target);
  if (g_filemanager->write(fd, bram, sizeof(bram)) != (int)sizeof(bram))
    goto err;
  serializeMagic(RTCMAGIC);
  return true;

 err:
  return false;
}

bool GSRTC::Deserialize(int8_t fd)
{
  uint8_t s, t;
  deserializeMagic(RTCMAGIC);
  deserialize8(writeProtect);
  deserialize8(cmdRead);
  deserialize8(index);
  deserialize8(data);
  deserialize8(control);
  deserialize8(s);
  deserialize8(t);
  if (s > DONE || t > BRAM)
    goto err;
  state = (decltype(state))s;
  target = (decltype(target))t;
  if (g_filemanager->read(fd, bram, sizeof(bram)) != (int)sizeof(bram))
    goto err;
  deserializeMagic(RTCMAGIC);
  return true;

 err:
  return false;
}
