# Legacy TWAI Firmware (Archived)

These sketches (`vehicle_ecu/` and `attacker/`) are the initial ESP32 built-in TWAI (`driver/twai.h`) prototypes preserved for reference only.

They do **not** run on the current CIRCUIT bench hardware (which uses 4x HW-184 MCP2515 SPI CAN modules + 4-channel BSS138 3.3V<->5V level shifters, with no standalone 3.3V CAN transceivers).

Active ESP32 firmware lives in `../firmware/` (`circuit_common/`, `vehicle_attacker/`, and `protected_ecu/`).
