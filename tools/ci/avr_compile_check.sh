#!/usr/bin/env bash
# Compiles the AVR firmware sketches with plain avr-gcc against a checkout of
# ArduinoCore-avr (https://github.com/arduino/ArduinoCore-avr), without
# arduino-cli. Used by CI and by developers who only want a quick check that
# the firmware still builds and fits in flash/RAM.
#
# usage: tools/ci/avr_compile_check.sh <path-to-ArduinoCore-avr> [outdir]
set -euo pipefail

CORE=${1:?path to ArduinoCore-avr}
OUT=${2:-build/avr}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$OUT"

build() { # name sketch mcu variant board_define extra_defines flash_max ram_max
    local name=$1 sketch=$2 mcu=$3 variant=$4 board=$5 extra=$6 flash_max=$7 ram_max=$8
    local dir="$OUT/$name"
    rm -rf "$dir"; mkdir -p "$dir"
    local CFLAGS=(-mmcu="$mcu" -DF_CPU=16000000L -DARDUINO=10819 -D"$board" -DARDUINO_ARCH_AVR
                  -Os -g -flto -ffunction-sections -fdata-sections -Wall -Wextra
                  -I"$CORE/cores/arduino" -I"$CORE/variants/$variant"
                  -I"$CORE/libraries/EEPROM/src" -I"$ROOT/common/src"
                  -I"$ROOT/firmware/libraries/DomiPlatform/src" $extra)
    local objs=()
    for f in "$CORE"/cores/arduino/*.c "$ROOT"/common/src/*.c; do
        avr-gcc -std=gnu11 "${CFLAGS[@]}" -c "$f" -o "$dir/$(basename "$f").o"; objs+=("$dir/$(basename "$f").o")
    done
    for f in "$CORE"/cores/arduino/*.cpp "$ROOT"/firmware/libraries/DomiPlatform/src/*.cpp; do
        avr-g++ -std=gnu++11 -fno-exceptions -fno-threadsafe-statics "${CFLAGS[@]}" -c "$f" -o "$dir/$(basename "$f").o"; objs+=("$dir/$(basename "$f").o")
    done
    for f in "$CORE"/cores/arduino/*.S; do
        avr-gcc -x assembler-with-cpp "${CFLAGS[@]}" -c "$f" -o "$dir/$(basename "$f").o"; objs+=("$dir/$(basename "$f").o")
    done
    { echo '#include <Arduino.h>'; cat "$ROOT/firmware/$sketch/$sketch.ino"; } > "$dir/sketch.cpp"
    avr-g++ -std=gnu++11 -fno-exceptions -fno-threadsafe-statics "${CFLAGS[@]}" -c "$dir/sketch.cpp" -o "$dir/sketch.o"
    avr-gcc -mmcu="$mcu" -Os -flto -fuse-linker-plugin -Wl,--gc-sections -o "$dir/$name.elf" "$dir/sketch.o" "${objs[@]}" -lm
    avr-objcopy -O ihex -R .eeprom "$dir/$name.elf" "$dir/$name.hex"
    read -r text data bss _ < <(avr-size "$dir/$name.elf" | tail -1)
    local flash=$((text + data)) ram=$((data + bss))
    printf '%-14s flash %6d / %6d   static RAM %5d / %5d\n' "$name" "$flash" "$flash_max" "$ram" "$ram_max"
    if (( flash > flash_max || ram > ram_max * 80 / 100 )); then
        echo "  -> too big (RAM limit is 80% to leave room for the stack)"; return 1
    fi
}

build relay-mega   DomiRelay atmega2560 mega     ARDUINO_AVR_MEGA2560 ""                  253952 8192
build key-nano     DomiKey   atmega328p eightanaloginputs ARDUINO_AVR_NANO ""             30720  2048
build key-nano-11  DomiKey   atmega328p eightanaloginputs ARDUINO_AVR_NANO "-DDOMI_KEY_PULLDOWN_11=1" 30720 2048
build sense-nano   DomiSense atmega328p eightanaloginputs ARDUINO_AVR_NANO "-DDOMI_SENSE_DHT22=1" 30720 2048
echo "AVR compile check OK"
