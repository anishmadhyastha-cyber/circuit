// Stub with the subset of the coryjfowler MCP_CAN_lib API used by circuit_can_port.h.
// The real signatures must be checked against the installed library version.
#pragma once
#include "Arduino.h"
#define MCP_ANY 0
#define CAN_250KBPS 5
#define MCP_8MHZ 1
#define MCP_16MHZ 2
#define CAN_OK 0
#define CAN_MSGAVAIL 3
#define MCP_NORMAL 0
#define MCP_LOOPBACK 2
class MCP_CAN {
 public:
  explicit MCP_CAN(byte) {}
  byte begin(byte, byte, byte) { return CAN_OK; }
  byte setMode(byte) { return CAN_OK; }
  byte sendMsgBuf(unsigned long, byte, byte, byte*) { return CAN_OK; }
  byte checkReceive() { return 0; }
  byte readMsgBuf(unsigned long*, byte*, byte*) { return CAN_OK; }
};
