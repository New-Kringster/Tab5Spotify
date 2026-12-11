#include "console.h"
#include "usj.h"
#include <cstdarg>

namespace console {

static SemaphoreHandle_t lock = nullptr;
static char line[256];
static size_t lineLen = 0;

void begin() {
  lock = xSemaphoreCreateMutex();
  usj::begin(4096, 16384);
}

void logf(const char* fmt, ...) {
  char b[400];
  int n = snprintf(b, sizeof b, "%lu ", (unsigned long)millis());
  va_list ap;
  va_start(ap, fmt);
  n += vsnprintf(b + n, sizeof b - n - 1, fmt, ap);
  va_end(ap);
  if (n > (int)sizeof b - 2) n = sizeof b - 2;
  b[n++] = '\n';
  if (lock) xSemaphoreTake(lock, portMAX_DELAY);
  usj::write((const uint8_t*)b, n, 50);
  if (lock) xSemaphoreGive(lock);
}

bool readLine(String& out) {
  uint8_t c;
  while (usj::read(&c, 1) == 1) {
    if (c == '\r') continue;
    if (c == '\n') {
      line[lineLen] = 0;
      out = line;
      lineLen = 0;
      out.trim();
      if (out.length()) return true;
      continue;
    }
    if (lineLen < sizeof line - 1) line[lineLen++] = (char)c;
  }
  return false;
}

void write(const uint8_t* p, size_t n) {
  xSemaphoreTake(lock, portMAX_DELAY);
  while (n) {
    size_t k = usj::write(p, n, 2000);
    if (!k) break;   // the host stopped reading: give up rather than hang the caller
    p += k, n -= k;
  }
  xSemaphoreGive(lock);
}

}  // namespace console
