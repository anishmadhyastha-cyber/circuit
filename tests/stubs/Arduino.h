// Minimal host stub, ONLY for compile-checking the sketches. It does not emulate hardware.
#pragma once
#include <stdint.h>
#include <string.h>
#include <stddef.h>
typedef uint8_t byte;
#define F(x) x
#define HEX 16
#define DEC 10
#define INPUT 0
#define INPUT_PULLUP 2
#define OUTPUT 1
#define HIGH 1
#define LOW 0
#define ESP32 1
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
inline int digitalRead(int) { return 1; }
inline void delay(unsigned long) {}
inline unsigned long millis() { return 0; }
inline unsigned long micros() { return 0; }
inline int64_t esp_timer_get_time() { return 0; }
struct StubSerial {
  void begin(unsigned long) {}
  int available() { return 0; }
  int read() { return -1; }
  size_t print(const char*) { return 0; }
  size_t print(char) { return 0; }
  size_t print(int, int = 10) { return 0; }
  size_t print(unsigned int, int = 10) { return 0; }
  size_t print(long, int = 10) { return 0; }
  size_t print(unsigned long, int = 10) { return 0; }
  size_t print(double, int = 2) { return 0; }
  size_t println() { return 0; }
  size_t println(const char*) { return 0; }
  size_t println(int, int = 10) { return 0; }
  size_t println(unsigned int, int = 10) { return 0; }
  size_t println(unsigned long, int = 10) { return 0; }
  size_t println(double, int = 2) { return 0; }
};
static StubSerial Serial;
