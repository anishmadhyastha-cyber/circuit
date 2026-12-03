#ifndef CIRCUIT_J1939_DEFS_H
#define CIRCUIT_J1939_DEFS_H

/*
 * CIRCUIT Shared J1939 Definitions, ID Helpers, and Signal Encoders/Decoders
 *
 * NOTE: All PGN periods, signal byte positions, scalings, offsets, and bounds
 * below are PROPOSED prototype values from SPEC.md v0.2.
 * Verify every layout against SAE J1939-71 or a confirmed DBC file before
 * hardware integration or presentation.
 *
 * Frame format:
 *   - Classical CAN, 29-bit extended identifier, 250 kbit/s, 8-byte payload
 *   - Unused payload bytes filled with 0xFF
 *   - Multi-byte signals encoded in little-endian byte order
 *   - J1939-71 byte positions are 1-based (byte 1 = payload[0])
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------- */
/* Protocol & Address Constants                                               */
/* -------------------------------------------------------------------------- */

#define J1939_CAN_BITRATE_BPS        250000U
#define J1939_FRAME_DLC              8U
#define J1939_UNUSED_BYTE            0xFFU
#define J1939_EXT_ID_MASK            0x1FFFFFFFUL

/* Source addresses (never use 0xFE null or 0xFF global) */
#define J1939_SA_VEHICLE_ECU         0x00U
#define J1939_SA_PROTECTED_ECU       0x10U
#define J1939_SA_ATTACKER_SPOOF      0x31U
#define J1939_SA_NULL                0xFEU
#define J1939_SA_GLOBAL              0xFFU

/* -------------------------------------------------------------------------- */
/* PGNs, Priorities, and Simulation Periods (PROPOSED - verify vs J1939-71)   */
/* -------------------------------------------------------------------------- */

#define J1939_PGN_EEC1               61444UL  /* 0xF004 - Engine speed (SPN 190) */
#define J1939_PGN_EEC2               61443UL  /* 0xF003 - Accel pedal 1 (SPN 91) */
#define J1939_PGN_CCVS1              65265UL  /* 0xFEF1 - Vehicle speed (SPN 84) */
#define J1939_PGN_ET1                65262UL  /* 0xFEEE - Coolant temp (SPN 110) */

#define J1939_PRIO_EEC1              3U
#define J1939_PRIO_EEC2              3U
#define J1939_PRIO_CCVS1             6U
#define J1939_PRIO_ET1               6U

#define J1939_PERIOD_EEC1_MS         20UL
#define J1939_PERIOD_EEC2_MS         50UL
#define J1939_PERIOD_CCVS1_MS        100UL
#define J1939_PERIOD_ET1_MS          1000UL

/* -------------------------------------------------------------------------- */
/* Signal Byte Indices (0-based) & Scaling (PROPOSED - verify vs J1939-71)    */
/* -------------------------------------------------------------------------- */

/* EEC1: SPN 190 Engine Speed, 1-based bytes 4-5 -> indices 3-4, 0.125 rpm/bit */
#define J1939_EEC1_RPM_IDX           3U
#define J1939_EEC1_RPM_SCALE         0.125f

/* EEC2: SPN 91 Accelerator Pedal 1, 1-based byte 2 -> index 1, 0.4 %/bit */
#define J1939_EEC2_PEDAL_IDX         1U
#define J1939_EEC2_PEDAL_SCALE       0.4f

/* CCVS1: SPN 84 Vehicle Speed, 1-based bytes 2-3 -> indices 1-2, 1/256 km/h/bit */
#define J1939_CCVS1_SPEED_IDX        1U
#define J1939_CCVS1_SPEED_SCALE      (1.0f / 256.0f)

/* ET1: SPN 110 Coolant Temp, 1-based byte 1 -> index 0, 1 degC/bit, offset -40 */
#define J1939_ET1_COOLANT_IDX        0U
#define J1939_ET1_COOLANT_SCALE      1.0f
#define J1939_ET1_COOLANT_OFFSET     (-40.0f)

/* -------------------------------------------------------------------------- */
/* Simulation Bounds (PROPOSED prototype bounds)                              */
/* -------------------------------------------------------------------------- */

#define J1939_MIN_RPM                0.0f
#define J1939_MAX_RPM                3500.0f

#define J1939_MIN_PEDAL_PCT          0.0f
#define J1939_MAX_PEDAL_PCT          100.0f

#define J1939_MIN_SPEED_KMH          0.0f
#define J1939_MAX_SPEED_KMH          120.0f

#define J1939_MIN_COOLANT_C          20.0f
#define J1939_MAX_COOLANT_C          110.0f

/* -------------------------------------------------------------------------- */
/* J1939 29-bit Identifier Helpers                                            */
/* -------------------------------------------------------------------------- */

static inline bool j1939_sa_is_valid(uint8_t sa) {
    return (sa != J1939_SA_NULL) && (sa != J1939_SA_GLOBAL);
}

/*
 * Builds a 29-bit J1939 extended CAN ID:
 *   ID = (priority << 26) | (pgn << 8) | sa
 * Example: EEC1 (61444 = 0xF004), priority 3, SA 0x00 -> 0x0CF00400.
 */
static inline uint32_t j1939_build_id(uint8_t priority, uint32_t pgn, uint8_t sa) {
    uint32_t p = (uint32_t)(priority & 0x07U);
    uint32_t g = (pgn & 0x3FFFFUL);
    return ((p << 26) | (g << 8) | (uint32_t)sa) & J1939_EXT_ID_MASK;
}

static inline uint8_t j1939_extract_priority(uint32_t can_id) {
    return (uint8_t)((can_id >> 26) & 0x07U);
}

static inline uint32_t j1939_extract_pgn(uint32_t can_id) {
    return (can_id >> 8) & 0x3FFFFUL;
}

static inline uint8_t j1939_extract_sa(uint32_t can_id) {
    return (uint8_t)(can_id & 0xFFU);
}

/* -------------------------------------------------------------------------- */
/* Internal Payload & Rounding Helpers                                        */
/* -------------------------------------------------------------------------- */

static inline void j1939_init_payload(uint8_t payload[8]) {
    memset(payload, J1939_UNUSED_BYTE, J1939_FRAME_DLC);
}

static inline uint16_t j1939_round_u16(double value) {
    if (value <= 0.0) {
        return 0U;
    }
    if (value >= 65535.0) {
        return 65535U;
    }
    return (uint16_t)(value + 0.5);
}

static inline uint8_t j1939_round_u8(double value) {
    if (value <= 0.0) {
        return 0U;
    }
    if (value >= 255.0) {
        return 255U;
    }
    return (uint8_t)(value + 0.5);
}

/* -------------------------------------------------------------------------- */
/* Signal Bounds Checkers                                                     */
/* -------------------------------------------------------------------------- */

static inline bool j1939_rpm_in_bounds(float rpm) {
    return (rpm >= J1939_MIN_RPM) && (rpm <= J1939_MAX_RPM);
}

static inline bool j1939_pedal_in_bounds(float pedal_pct) {
    return (pedal_pct >= J1939_MIN_PEDAL_PCT) && (pedal_pct <= J1939_MAX_PEDAL_PCT);
}

static inline bool j1939_speed_in_bounds(float speed_kmh) {
    return (speed_kmh >= J1939_MIN_SPEED_KMH) && (speed_kmh <= J1939_MAX_SPEED_KMH);
}

static inline bool j1939_coolant_in_bounds(float coolant_c) {
    return (coolant_c >= J1939_MIN_COOLANT_C) && (coolant_c <= J1939_MAX_COOLANT_C);
}

/* -------------------------------------------------------------------------- */
/* Signal Encoders / Decoders (PROPOSED layouts - verify against J1939-71)    */
/* Note: Encoders clamp only to raw wire range (0..65535 or 0..255), NOT      */
/* simulation bounds, so out-of-bounds test frames can also be encoded.       */
/* -------------------------------------------------------------------------- */

/* EEC1 (PGN 61444): SPN 190 Engine Speed, bytes 4-5 (idx 3-4), 0.125 rpm/bit */
static inline void j1939_encode_eec1(uint8_t payload[8], float rpm) {
    j1939_init_payload(payload);
    uint16_t raw = j1939_round_u16((double)rpm / 0.125);
    payload[J1939_EEC1_RPM_IDX]     = (uint8_t)(raw & 0xFFU);
    payload[J1939_EEC1_RPM_IDX + 1] = (uint8_t)((raw >> 8) & 0xFFU);
}

static inline float j1939_decode_eec1(const uint8_t payload[8]) {
    uint16_t raw = (uint16_t)payload[J1939_EEC1_RPM_IDX] |
                   ((uint16_t)payload[J1939_EEC1_RPM_IDX + 1] << 8);
    return (float)raw * J1939_EEC1_RPM_SCALE;
}

/* EEC2 (PGN 61443): SPN 91 Accel Pedal 1, byte 2 (idx 1), 0.4 %/bit */
static inline void j1939_encode_eec2(uint8_t payload[8], float pedal_pct) {
    j1939_init_payload(payload);
    uint8_t raw = j1939_round_u8((double)pedal_pct / 0.4);
    payload[J1939_EEC2_PEDAL_IDX] = raw;
}

static inline float j1939_decode_eec2(const uint8_t payload[8]) {
    return (float)payload[J1939_EEC2_PEDAL_IDX] * J1939_EEC2_PEDAL_SCALE;
}

/* CCVS1 (PGN 65265): SPN 84 Vehicle Speed, bytes 2-3 (idx 1-2), 1/256 km/h/bit */
static inline void j1939_encode_ccvs1(uint8_t payload[8], float speed_kmh) {
    j1939_init_payload(payload);
    uint16_t raw = j1939_round_u16((double)speed_kmh * 256.0);
    payload[J1939_CCVS1_SPEED_IDX]     = (uint8_t)(raw & 0xFFU);
    payload[J1939_CCVS1_SPEED_IDX + 1] = (uint8_t)((raw >> 8) & 0xFFU);
}

static inline float j1939_decode_ccvs1(const uint8_t payload[8]) {
    uint16_t raw = (uint16_t)payload[J1939_CCVS1_SPEED_IDX] |
                   ((uint16_t)payload[J1939_CCVS1_SPEED_IDX + 1] << 8);
    return (float)raw * J1939_CCVS1_SPEED_SCALE;
}

/* ET1 (PGN 65262): SPN 110 Coolant Temp, byte 1 (idx 0), 1 degC/bit, offset -40 */
static inline void j1939_encode_et1(uint8_t payload[8], float temp_c) {
    j1939_init_payload(payload);
    uint8_t raw = j1939_round_u8((double)temp_c - (double)J1939_ET1_COOLANT_OFFSET);
    payload[J1939_ET1_COOLANT_IDX] = raw;
}

static inline float j1939_decode_et1(const uint8_t payload[8]) {
    return (float)payload[J1939_ET1_COOLANT_IDX] * J1939_ET1_COOLANT_SCALE + J1939_ET1_COOLANT_OFFSET;
}

#ifdef __cplusplus
}
#endif

#endif /* CIRCUIT_J1939_DEFS_H */
