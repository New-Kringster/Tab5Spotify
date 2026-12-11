// The USB serial console: log lines out, command lines in (README, "Serial console"). It runs over
// usj.h, a USB-Serial-JTAG driver that never drops what the host sends.
#pragma once
#include <Arduino.h>

namespace console {

void begin();
// One log line, "<uptime ms> <text>". Safe from any task.
void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// The next complete command line, if one came (the caller's task only).
bool readLine(String& out);
// Raw bytes (screenshots), waiting while the host reads.
void write(const uint8_t* p, size_t n);

}  // namespace console
