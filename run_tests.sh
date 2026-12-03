#!/bin/sh
# Host tests (ASan+UBSan when supported by host toolchain, C++11, warnings as errors)
# and a stub-based compile check of both ESP32 sketches.
set -e
cd "$(dirname "$0")"
INC=firmware/circuit_common/src
SAN_FLAGS=""
if printf 'int main(){return 0;}\n' | g++ -x c++ -fsanitize=address,undefined -fno-sanitize-recover=undefined - -o /tmp/circuit_san_probe 2>/dev/null; then
  rm -f /tmp/circuit_san_probe /tmp/circuit_san_probe.exe
  SAN_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
else
  echo "note: ASan/UBSan libraries not available on this host compiler; running without sanitizers"
fi
g++ -std=c++11 -Wall -Wextra -Werror -O1 -g $SAN_FLAGS \
    -I"$INC" tests/test_common.cpp -o /tmp/circuit_test_common
/tmp/circuit_test_common
for s in firmware/vehicle_attacker/vehicle_attacker.ino firmware/protected_ecu/protected_ecu.ino firmware/gateway/gateway.ino; do
  g++ -std=c++11 -Wall -Wextra -Werror -x c++ -I"$INC" -Ifirmware/gateway -Itests/stubs -include Arduino.h -fsyntax-only "$s"
  echo "stub compile OK: $s"
done
