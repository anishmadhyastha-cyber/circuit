/*
 * CIRCUIT - ESP32 #1: Vehicle ECU Simulator
 *
 * Simulates legitimate J1939 traffic on Bus A using a deterministic ~60 s
 * drive cycle (idle -> accelerate -> cruise -> brake) with gradual coolant
 * warm-up, plus a labelled "compromised" mode (Test T5) controlled over Serial.
 *
 * Compile-time CAN switch:
 *   - CAN_ENABLED 0 (default): prints formatted CAN frames to Serial only.
 *   - CAN_ENABLED 1: transmits frames using the ESP32 TWAI driver.
 *     Assumes ESP32 Arduino Core 3.0.x (ESP-IDF v5.x) with "driver/twai.h".
 *
 * NOTE: Copy/sync shared/j1939_defs.h into this sketch folder before building
 * by running: python tools/sync_shared.py
 */

#include <Arduino.h>
#include <math.h>
#include "j1939_defs.h"

/* Set to 1 when CAN transceiver hardware is connected. */
#ifndef CAN_ENABLED
#define CAN_ENABLED 0
#endif

#if CAN_ENABLED
#include "driver/twai.h"
static const gpio_num_t CAN_TX_PIN = GPIO_NUM_5;
static const gpio_num_t CAN_RX_PIN = GPIO_NUM_4;
#endif

static const unsigned long SERIAL_BAUD    = 115200UL;
static const uint32_t      DRIVE_CYCLE_MS = 60000UL;

enum EcuMode {
    MODE_NORMAL = 0,
    MODE_COMPROMISED = 1
};

struct VehicleSignals {
    float rpm;
    float pedal_pct;
    float speed_kmh;
    float coolant_c;
    const char *phase;
};

static EcuMode  g_mode         = MODE_NORMAL;
static uint32_t g_boot_ms      = 0;
static uint32_t g_last_eec1_ms = 0;
static uint32_t g_last_eec2_ms = 0;
static uint32_t g_last_ccvs_ms = 0;
static uint32_t g_last_et1_ms  = 0;

static float smoothstep(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

static VehicleSignals compute_signals(uint32_t now_ms) {
    VehicleSignals sig;

    /* Gradual warm-up from 25 C toward 88 C (always within 20..110 C bounds). */
    float elapsed_s = (float)(now_ms - g_boot_ms) / 1000.0f;
    sig.coolant_c = 25.0f + elapsed_s * 0.25f;
    if (sig.coolant_c > 88.0f) {
        sig.coolant_c = 88.0f;
    }

    if (g_mode == MODE_COMPROMISED) {
        /*
         * Test T5 (contextual anomaly): valid SA, valid periods, all values
         * inside simulation bounds, but physically inconsistent signals.
         */
        sig.rpm       = 2200.0f;
        sig.pedal_pct = 0.0f;
        sig.speed_kmh = 0.0f;
        sig.phase     = "COMPROMISED";
        return sig;
    }

    uint32_t cycle_ms = (now_ms - g_boot_ms) % DRIVE_CYCLE_MS;

    if (cycle_ms < 10000UL) {
        /* 0 - 10 s: Idle */
        sig.phase     = "IDLE";
        sig.pedal_pct = 0.0f;
        sig.speed_kmh = 0.0f;
        sig.rpm       = 800.0f;
    } else if (cycle_ms < 25000UL) {
        /* 10 - 25 s: Accelerate smoothly from 0 to 80 km/h */
        sig.phase     = "ACCEL";
        float u       = (float)(cycle_ms - 10000UL) / 15000.0f;
        float s       = smoothstep(u);
        sig.speed_kmh = 80.0f * s;
        sig.pedal_pct = 22.0f + 43.0f * sinf((float)M_PI * u);
        sig.rpm       = 800.0f + (sig.speed_kmh / 80.0f) * 1400.0f + sig.pedal_pct * 10.0f;
    } else if (cycle_ms < 45000UL) {
        /* 25 - 45 s: Steady cruise at 80 km/h */
        sig.phase     = "CRUISE";
        sig.pedal_pct = 22.0f;
        sig.speed_kmh = 80.0f;
        sig.rpm       = 2200.0f;
    } else {
        /* 45 - 60 s: Brake smoothly back to 0 km/h */
        sig.phase     = "BRAKE";
        float u       = (float)(cycle_ms - 45000UL) / 15000.0f;
        float s       = smoothstep(u);
        sig.pedal_pct = 0.0f;
        sig.speed_kmh = 80.0f * (1.0f - s);
        sig.rpm       = 800.0f + (sig.speed_kmh / 80.0f) * 1400.0f;
    }

    return sig;
}

static void print_frame(const char *tag, uint32_t can_id, const uint8_t payload[8],
                        const char *sig_name, float decoded_val, const char *unit) {
    char hex_bytes[24];
    snprintf(hex_bytes, sizeof(hex_bytes),
             "%02X %02X %02X %02X %02X %02X %02X %02X",
             payload[0], payload[1], payload[2], payload[3],
             payload[4], payload[5], payload[6], payload[7]);

    Serial.printf("[%s] ID=0x%08lX DATA=[%s] %s=%.2f %s\n",
                  tag, (unsigned long)can_id, hex_bytes,
                  sig_name, (double)decoded_val, unit);
}

static void emit_frame(const char *tag, uint32_t can_id, const uint8_t payload[8],
                       const char *sig_name, float decoded_val, const char *unit) {
#if CAN_ENABLED
    twai_message_t tx_msg = {};
    tx_msg.identifier       = can_id;
    tx_msg.extd             = 1;
    tx_msg.rtr              = 0;
    tx_msg.data_length_code = J1939_FRAME_DLC;
    memcpy(tx_msg.data, payload, J1939_FRAME_DLC);

    esp_err_t err = twai_transmit(&tx_msg, pdMS_TO_TICKS(5));
    if (err != ESP_OK) {
        Serial.printf("[TWAI_ERR] ID=0x%08lX err=0x%x\n",
                      (unsigned long)can_id, (unsigned int)err);
    }
#else
    print_frame(tag, can_id, payload, sig_name, decoded_val, unit);
#endif
}

static void handle_serial_commands() {
    while (Serial.available() > 0) {
        int ch = Serial.read();
        if (ch == 'n' || ch == 'N') {
            if (g_mode != MODE_NORMAL) {
                g_mode = MODE_NORMAL;
                Serial.println("#MODE NORMAL (legitimate consistent drive cycle)");
            } else {
                Serial.println("#MODE NORMAL (already active)");
            }
        } else if (ch == 'c' || ch == 'C') {
            if (g_mode != MODE_COMPROMISED) {
                g_mode = MODE_COMPROMISED;
                Serial.println("#MODE COMPROMISED (T5: high RPM with 0 speed and 0 pedal)");
            } else {
                Serial.println("#MODE COMPROMISED (already active)");
            }
        }
    }
}

void setup() {
    Serial.begin(SERIAL_BAUD);
    delay(200);

#if CAN_ENABLED
    /* ESP32 Arduino Core 3.0.x (ESP-IDF v5.x) TWAI initialization at 250 kbit/s */
    twai_general_config_t g_config = TWAI_GENERAL_CONFIG_DEFAULT(CAN_TX_PIN, CAN_RX_PIN, TWAI_MODE_NORMAL);
    twai_timing_config_t  t_config = TWAI_TIMING_CONFIG_250KBITS();
    twai_filter_config_t  f_config = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    if (twai_driver_install(&g_config, &t_config, &f_config) == ESP_OK &&
        twai_start() == ESP_OK) {
        Serial.printf("#TWAI STARTED 250kbps TX=%d RX=%d\n", (int)CAN_TX_PIN, (int)CAN_RX_PIN);
    } else {
        Serial.println("#TWAI INIT FAILED");
    }
#else
    Serial.println("#CAN_ENABLED=0 (Serial simulation mode only)");
#endif

    Serial.println("#CIRCUIT ESP32 #1 Vehicle ECU Simulator ready. Commands: 'n' normal, 'c' compromised");
    Serial.println("#MODE NORMAL (legitimate consistent drive cycle)");

    uint32_t now = millis();
    g_boot_ms      = now;
    g_last_eec1_ms = now;
    g_last_eec2_ms = now;
    g_last_ccvs_ms = now;
    g_last_et1_ms  = now;
}

void loop() {
    handle_serial_commands();

    uint32_t now = millis();
    VehicleSignals sig = compute_signals(now);
    const char *mode_prefix = (g_mode == MODE_COMPROMISED) ? "COMP" : sig.phase;

    if ((uint32_t)(now - g_last_eec1_ms) >= J1939_PERIOD_EEC1_MS) {
        g_last_eec1_ms += J1939_PERIOD_EEC1_MS;
        if ((uint32_t)(now - g_last_eec1_ms) >= J1939_PERIOD_EEC1_MS) {
            g_last_eec1_ms = now;
        }
        uint8_t payload[8];
        j1939_encode_eec1(payload, sig.rpm);
        uint32_t id = j1939_build_id(J1939_PRIO_EEC1, J1939_PGN_EEC1, J1939_SA_VEHICLE_ECU);
        emit_frame(mode_prefix, id, payload, "EEC1_RPM", j1939_decode_eec1(payload), "rpm");
    }

    if ((uint32_t)(now - g_last_eec2_ms) >= J1939_PERIOD_EEC2_MS) {
        g_last_eec2_ms += J1939_PERIOD_EEC2_MS;
        if ((uint32_t)(now - g_last_eec2_ms) >= J1939_PERIOD_EEC2_MS) {
            g_last_eec2_ms = now;
        }
        uint8_t payload[8];
        j1939_encode_eec2(payload, sig.pedal_pct);
        uint32_t id = j1939_build_id(J1939_PRIO_EEC2, J1939_PGN_EEC2, J1939_SA_VEHICLE_ECU);
        emit_frame(mode_prefix, id, payload, "EEC2_PEDAL", j1939_decode_eec2(payload), "%");
    }

    if ((uint32_t)(now - g_last_ccvs_ms) >= J1939_PERIOD_CCVS1_MS) {
        g_last_ccvs_ms += J1939_PERIOD_CCVS1_MS;
        if ((uint32_t)(now - g_last_ccvs_ms) >= J1939_PERIOD_CCVS1_MS) {
            g_last_ccvs_ms = now;
        }
        uint8_t payload[8];
        j1939_encode_ccvs1(payload, sig.speed_kmh);
        uint32_t id = j1939_build_id(J1939_PRIO_CCVS1, J1939_PGN_CCVS1, J1939_SA_VEHICLE_ECU);
        emit_frame(mode_prefix, id, payload, "CCVS1_SPD", j1939_decode_ccvs1(payload), "km/h");
    }

    if ((uint32_t)(now - g_last_et1_ms) >= J1939_PERIOD_ET1_MS) {
        g_last_et1_ms += J1939_PERIOD_ET1_MS;
        if ((uint32_t)(now - g_last_et1_ms) >= J1939_PERIOD_ET1_MS) {
            g_last_et1_ms = now;
        }
        uint8_t payload[8];
        j1939_encode_et1(payload, sig.coolant_c);
        uint32_t id = j1939_build_id(J1939_PRIO_ET1, J1939_PGN_ET1, J1939_SA_VEHICLE_ECU);
        emit_frame(mode_prefix, id, payload, "ET1_TEMP", j1939_decode_et1(payload), "C");
    }
}
