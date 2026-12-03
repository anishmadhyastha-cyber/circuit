// Dual-MCP2515 port layer for Arduino UNO Q (STM32U585 / Arduino Core on Zephyr).
// Completely separate from ESP32 circuit_can_port.h — uses standard Arduino SPI.begin()
// and zero ESP32-specific APIs.
//
// IMPORTANT:
//   - Pin numbers below are PROPOSALS only and NOT hardware-verified on the UNO Q core yet.
//   - Avoid UNO Q 1.8 V JCTL / MEDIA pins. Header SPI/GPIO pins are strictly 3.3 V logic
//     and connect to 5 V HW-184 MCP2515 modules through 4-channel BSS138 level shifters.
//   - HW-184 crystals are 8 MHz (MCP_8MHZ).
//   - Remember coryjfowler MCP_CAN_lib defaults to 10 MHz SPI transactions in mcp_can.cpp;
//     with BSS138 shifters, lower SPI speed in MCP_CAN_lib to <= 1 MHz if init fails.
//   - NOT compiled against arduino:zephyr core yet (host-stub checked only).
#pragma once
#include <Arduino.h>
#include <SPI.h>
#include <mcp_can.h>
#include <circuit_j1939.h>

#ifndef UNOQ_PIN_CS_A
#define UNOQ_PIN_CS_A 10     // D10 -> MCP2515 #1 (Bus A, untrusted) [PROPOSED]
#endif
#ifndef UNOQ_PIN_CS_B
#define UNOQ_PIN_CS_B 9      // D9  -> MCP2515 #2 (Bus B, protected) [PROPOSED]
#endif
#ifndef UNOQ_PIN_INT_A
#define UNOQ_PIN_INT_A 2     // D2  <- INT_A from MCP2515 #1 [PROPOSED]
#endif
#ifndef UNOQ_PIN_INT_B
#define UNOQ_PIN_INT_B 3     // D3  <- INT_B from MCP2515 #2 [PROPOSED]
#endif
#ifndef UNOQ_MCP_CLOCK
#define UNOQ_MCP_CLOCK MCP_8MHZ
#endif

namespace circuit {

class UnoQDualCanPort {
 public:
  UnoQDualCanPort()
      : canA_(UNOQ_PIN_CS_A), canB_(UNOQ_PIN_CS_B), txFailB_(0) {}

  // Initializes both MCP2515 controllers on shared SPI (D13 SCK, D11 MOSI, D12 MISO).
  // Returns true only when BOTH Bus A and Bus B controllers enter 250 kbit/s mode.
  bool begin(bool loopbackA = false, bool loopbackB = false) {
    // Deselect both SPI slaves before touching the bus to prevent MISO contention.
    pinMode(UNOQ_PIN_CS_A, OUTPUT);
    pinMode(UNOQ_PIN_CS_B, OUTPUT);
    digitalWrite(UNOQ_PIN_CS_A, HIGH);
    digitalWrite(UNOQ_PIN_CS_B, HIGH);

    pinMode(UNOQ_PIN_INT_A, INPUT);
    pinMode(UNOQ_PIN_INT_B, INPUT);

    SPI.begin();

    if (canA_.begin(MCP_ANY, CAN_250KBPS, UNOQ_MCP_CLOCK) != CAN_OK) {
      return false;
    }
    canA_.setMode(loopbackA ? MCP_LOOPBACK : MCP_NORMAL);

    if (canB_.begin(MCP_ANY, CAN_250KBPS, UNOQ_MCP_CLOCK) != CAN_OK) {
      return false;
    }
    canB_.setMode(loopbackB ? MCP_LOOPBACK : MCP_NORMAL);

    return true;
  }

  // Non-blocking receive from Bus A (MCP2515 #1) gated by active-low INT_A on D2.
  bool recvA(Frame& f, bool& isExtended) {
    if (digitalRead(UNOQ_PIN_INT_A) == HIGH) return false;
    if (canA_.checkReceive() != CAN_MSGAVAIL) return false;

    unsigned long id = 0;
    byte len = 0;
    byte buf[8];
    if (canA_.readMsgBuf(&id, &len, buf) != CAN_OK) return false;

    isExtended = (id & 0x80000000UL) != 0;
    f.id = (uint32_t)(id & 0x1FFFFFFFUL);
    f.len = (len > 8) ? 8 : len;
    memset(f.data, 0xFF, 8);
    memcpy(f.data, buf, f.len);
    return true;
  }

  // Forward a permitted 29-bit frame onto Bus B (MCP2515 #2).
  bool sendB(const Frame& f) {
    uint8_t d[8];
    memcpy(d, f.data, 8);
    bool ok = (canB_.sendMsgBuf(f.id & 0x1FFFFFFFUL, 1, f.len, d) == CAN_OK);
    if (!ok) txFailB_++;
    return ok;
  }

  // Diagnostic check: returns true if INT_B indicates an unexpected frame appeared on Bus B.
  bool busBHasPending() {
    return digitalRead(UNOQ_PIN_INT_B) == LOW;
  }

  uint32_t txFailB() const { return txFailB_; }

 private:
  MCP_CAN canA_;
  MCP_CAN canB_;
  uint32_t txFailB_;
};

}  // namespace circuit
