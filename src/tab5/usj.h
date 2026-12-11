// Minimal USB-Serial-JTAG driver with real flow control in both directions.
// Arduino's HWCDC and IDF's usb_serial_jtag driver both drain the hardware RX FIFO in the ISR
// and drop bytes when their buffer is full, so a fast sender loses data. Here the ISR leaves the
// FIFO unread when the ring has no room for a packet; the hardware then NAKs the host until the
// app reads, so the Mac's write() simply waits.
#pragma once
#include <Arduino.h>

namespace usj {
bool begin(size_t rxRing, size_t txRing);
size_t available();
size_t read(uint8_t* dst, size_t max);
// Copies into the TX ring, waiting up to timeoutMs for room. Returns bytes queued.
// If the host has not taken anything for timeoutMs (port closed / cable out) the rest is dropped.
size_t write(const uint8_t* src, size_t n, uint32_t timeoutMs = 200);
extern volatile uint32_t rxStalls, txDrops;
}
