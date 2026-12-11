#include "usj.h"
#include <hal/usb_serial_jtag_ll.h>
#include <esp_intr_alloc.h>
#include <soc/interrupts.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace usj {

struct Ring { uint8_t* b; uint32_t mask; volatile uint32_t head, tail; };   // head: writer, tail: reader
static inline uint32_t used(const Ring& r) { return r.head - r.tail; }
static inline uint32_t space(const Ring& r) { return r.mask + 1 - used(r); }
static Ring rx, tx;
static intr_handle_t ih;
static volatile bool rxPaused = false;
static TaskHandle_t txWaiter = nullptr;
volatile uint32_t rxStalls = 0, txDrops = 0;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

static bool alloc(Ring& r, size_t n) {
  size_t p = 1; while (p < n) p <<= 1;
  r.b = (uint8_t*)heap_caps_malloc(p, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!r.b) r.b = (uint8_t*)heap_caps_malloc(p, MALLOC_CAP_SPIRAM);
  r.mask = p - 1; r.head = r.tail = 0;
  return r.b != nullptr;
}

static void IRAM_ATTR isr(void*) {
  uint32_t st = usb_serial_jtag_ll_get_intsts_mask();
  BaseType_t woken = pdFALSE;
  if (st & USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT) {
    if (space(rx) >= 64) {
      usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
      uint8_t tmp[64];
      int n = usb_serial_jtag_ll_read_rxfifo(tmp, 64);
      for (int i = 0; i < n; i++) rx.b[(rx.head + i) & rx.mask] = tmp[i];
      __sync_synchronize();
      rx.head += n;
    } else {
      // No room: leave the packet in the hardware FIFO (the host gets NAKs) until read() drains.
      usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
      rxPaused = true; rxStalls++;
    }
  }
  if (st & USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY) {
    // The host took the last packet. Same scheme as IDF's driver: refill, or send a ZLP (which
    // also ends a transfer that finished on a full 64-byte packet) and go quiet. The ZLP being
    // picked up sets IN_EMPTY again, so re-enabling the interrupt later fires it at once.
    usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
    if (usb_serial_jtag_ll_txfifo_writable()) {
      uint32_t n = used(tx);
      if (n) {
        if (n > 64) n = 64;
        uint8_t tmp[64];
        for (uint32_t i = 0; i < n; i++) tmp[i] = tx.b[(tx.tail + i) & tx.mask];
        int w = usb_serial_jtag_ll_write_txfifo(tmp, n);
        tx.tail += w;
        usb_serial_jtag_ll_txfifo_flush();
        if (txWaiter) vTaskNotifyGiveFromISR(txWaiter, &woken);
      } else {
        usb_serial_jtag_ll_txfifo_flush();
        usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
        if (used(tx)) usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
      }
    }
  }
  if (woken) portYIELD_FROM_ISR();
}

bool begin(size_t rxRing, size_t txRing) {
  if (!alloc(rx, rxRing) || !alloc(tx, txRing)) return false;
  usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
  // Leave IN_EMPTY's status alone (it is what kicks the first transmit) and send a ZLP so that
  // the host's next poll sets it if it is not set already.
  usb_serial_jtag_ll_txfifo_flush();
  if (esp_intr_alloc(ETS_USB_SERIAL_JTAG_INTR_SOURCE, ESP_INTR_FLAG_IRAM, isr, nullptr, &ih) != ESP_OK) return false;
  usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
  return true;
}

size_t available() { return used(rx); }

size_t read(uint8_t* dst, size_t max) {
  uint32_t n = used(rx); if (n > max) n = max;
  for (uint32_t i = 0; i < n; i++) dst[i] = rx.b[(rx.tail + i) & rx.mask];
  rx.tail += n;
  if (rxPaused && space(rx) >= 64) {
    rxPaused = false;
    usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);   // pending status re-fires the ISR
  }
  return n;
}

size_t write(const uint8_t* src, size_t n, uint32_t timeoutMs) {
  static bool hostGone = false;
  size_t done = 0;
  txWaiter = xTaskGetCurrentTaskHandle();
  while (done < n) {
    uint32_t room = space(tx);
    if (!room) {
      if (hostGone) break;
      portENTER_CRITICAL(&mux); usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY); portEXIT_CRITICAL(&mux);
      if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(timeoutMs)) && !space(tx)) { hostGone = true; break; }
      continue;
    }
    hostGone = false;
    uint32_t k = n - done < room ? n - done : room;
    for (uint32_t i = 0; i < k; i++) tx.b[(tx.head + i) & tx.mask] = src[done + i];
    __sync_synchronize();
    tx.head += k; done += k;
    portENTER_CRITICAL(&mux); usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY); portEXIT_CRITICAL(&mux);
  }
  txWaiter = nullptr;
  if (done < n) txDrops += n - done;
  return done;
}

}  // namespace usj
