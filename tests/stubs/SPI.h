#pragma once
#include "Arduino.h"
struct StubSPI {
  void begin() {}
  void begin(int, int, int, int) {}
  void setFrequency(unsigned long) {}
};
static StubSPI SPI;
