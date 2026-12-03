// MCP2515 port layer (ESP32 ONLY — do NOT reuse for the UNO Q gateway; the gateway needs
// its own two-MCP2515 port layer). All ESP32 hardware access is in this one file so the CAN
// library can be swapped without touching the sketches.
// Hardware profile: HW-184 MCP2515 (8 MHz crystal = MCP_8MHZ), 4-channel BSS138 shifters
// (ESP32 sketches use USE_INT_PIN 0 with INT unwired).
// Library: coryjfowler "MCP_CAN_lib" (header mcp_can.h). NOT tested on hardware.
// Override any of these before including this header:
//   CIRCUIT_PIN_SCK/MISO/MOSI/CS/INT, CIRCUIT_MCP_CLOCK (MCP_8MHZ or MCP_16MHZ), CIRCUIT_SPI_HZ
#pragma once
#include <Arduino.h>
#include <SPI.h>
#include <mcp_can.h>
#include "circuit_j1939.h"

#ifndef CIRCUIT_PIN_SCK
#define CIRCUIT_PIN_SCK 18
#endif
#ifndef CIRCUIT_PIN_MISO
#define CIRCUIT_PIN_MISO 19
#endif
#ifndef CIRCUIT_PIN_MOSI
#define CIRCUIT_PIN_MOSI 23
#endif
#ifndef CIRCUIT_PIN_CS
#define CIRCUIT_PIN_CS 5
#endif
#ifndef CIRCUIT_PIN_INT
#define CIRCUIT_PIN_INT 4
#endif
#ifndef CIRCUIT_MCP_CLOCK
#define CIRCUIT_MCP_CLOCK MCP_8MHZ     // read the crystal marking on the module
#endif
#ifndef CIRCUIT_SPI_HZ
#define CIRCUIT_SPI_HZ 1000000UL       // start low: shifters and jumper wires
#endif

namespace circuit {

class CanPort {
 public:
  CanPort() : can_(CIRCUIT_PIN_CS), useInt_(true), rxExt_(0), rxStd_(0) {}

  // loopback = true keeps frames inside the MCP2515 (bring-up steps 3 and 4).
  // useIntPin = false polls the controller over SPI instead (use while INT is not wired yet).
  bool begin(bool loopback = false, bool useIntPin = true) {
    useInt_ = useIntPin;
    SPI.begin(CIRCUIT_PIN_SCK, CIRCUIT_PIN_MISO, CIRCUIT_PIN_MOSI, CIRCUIT_PIN_CS);
    SPI.setFrequency(CIRCUIT_SPI_HZ);   // the CAN library may override this with its own settings
    pinMode(CIRCUIT_PIN_INT, INPUT);
    if (can_.begin(MCP_ANY, CAN_250KBPS, CIRCUIT_MCP_CLOCK) != CAN_OK) return false;
    can_.setMode(loopback ? MCP_LOOPBACK : MCP_NORMAL);
    return true;
  }

  // Blocks until the frame is sent or the library gives up. Returns true on success.
  bool send(const Frame& f) {
    uint8_t d[8];
    memcpy(d, f.data, 8);
    return can_.sendMsgBuf(f.id & 0x1FFFFFFFu, 1, f.len, d) == CAN_OK;
  }

  // Non-blocking. Standard (11-bit) frames are counted and skipped.
  bool recv(Frame& f) {
    if (useInt_ && digitalRead(CIRCUIT_PIN_INT) == HIGH) return false;
    while (can_.checkReceive() == CAN_MSGAVAIL) {
      unsigned long id = 0; byte len = 0; byte buf[8];
      if (can_.readMsgBuf(&id, &len, buf) != CAN_OK) return false;
      if (!(id & 0x80000000UL)) { rxStd_++; continue; }
      rxExt_++;
      f.id = (uint32_t)(id & 0x1FFFFFFFUL);
      f.len = len > 8 ? 8 : len;
      memset(f.data, 0xFF, 8);
      memcpy(f.data, buf, f.len);
      return true;
    }
    return false;
  }

  uint32_t rxExtended() const { return rxExt_; }
  uint32_t rxStandard() const { return rxStd_; }

 private:
  MCP_CAN can_;
  bool useInt_;
  uint32_t rxExt_, rxStd_;
};

}  // namespace circuit
