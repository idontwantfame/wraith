// The downloaded library, as changed by tools/library_fixes.py.
#include <cinttypes>
#include <new>
#include <utility>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// It defines these itself when built without Arduino.
#define millis libraryMillis
#define micros libraryMicros
#define IPAddress(number) ip_addr_t{number}
#include "AsyncTCP/src/AsyncTCP.cpp"
