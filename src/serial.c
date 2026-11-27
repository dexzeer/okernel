#include "serial.h"
#include "io.h"
#include <stdarg.h>

void serial_init(void) {
    outb(0x3F8 + 1, 0x00); // Disable interrupts
    outb(0x3F8 + 3, 0x80); // Enable DLAB (set baud rate divisor)
    outb(0x3F8 + 0, 0x03); // Set divisor to 3 (lo byte) -> 38400 baud
    outb(0x3F8 + 1, 0x00); //                  (hi byte)
    outb(0x3F8 + 3, 0x03); // 8 bits, no parity, one stop bit
    outb(0x3F8 + 2, 0xC7); // Enable FIFO, clear them, 14-byte threshold
    outb(0x3F8 + 4, 0x0B); // IRQs enabled, RTS/DSR set
}

static int serial_transmit_empty(void) {
    return inb(0x3F8 + 5) & 0x20;
}

// FIFO mode (FCR 0xC7 above): "transmitter empty" means the whole 16-byte
// FIFO is free, so one status read covers 16 characters. Every port access
// is an emulated I/O exit — this halves the cost of serial logging.
static int tx_room = 0;
uint64_t uart_wait_cyc;   // TEMP probe: cycles spent waiting for the transmit FIFO (reported by the [pump]/stallstat path)
uint32_t uart_chars;
static uint64_t uart_tsc(void) { uint32_t lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }

// Everything that goes to the serial port is also kept in a ring: a laptop has no serial port, and klog.c copies the ring to
// the boot stick (the stick log then shows every [okai]/[net]/[js] line a serial console would).
char serial_ring[SERIAL_RING];
volatile uint32_t serial_total;
static int uart_absent = -1;                 // -1 not probed yet; 1 = no UART answers at COM1: skip the port I/O

void serial_putchar(char c) {
    uint32_t fl;
    __asm__ volatile("pushfq; popq %q0; cli" : "=r"(fl) :: "memory");
    serial_ring[serial_total & (SERIAL_RING - 1)] = c;
    serial_total++;
    if (fl & 0x200) __asm__ volatile("sti" ::: "memory");
    if (uart_absent < 0) {
        outb(0x3F8 + 7, 0xA5);               // the scratch register keeps what is written to it; a floating bus reads 0xFF
        uart_absent = inb(0x3F8 + 7) != 0xA5;
    }
    if (uart_absent) return;
    if (tx_room == 0) {
        uint64_t t0 = uart_tsc();
        while (!serial_transmit_empty());
        uart_wait_cyc += uart_tsc() - t0;
        tx_room = 16;
    }
    outb(0x3F8, c);
    uart_chars++;
}

void serial_puts(const char* str) {
    while (*str) {
        if (*str == '\n') serial_putchar('\r');
        serial_putchar(*str++);
    }
}

// Minimal printf-style formatter over the serial port. Supports a useful
// subset: %s %c %d %i %u %x %X and %%. Any flags/width/precision between
// '%' and the conversion are skipped (so "%04x" prints the value, no padding)
// — enough for kernel debug logging.
static void serial_putuint(uint32_t v, int base) {
    char buf[12];
    int i = 0;
    if (v == 0) { serial_putchar('0'); return; }
    while (v > 0) {
        int d = v % base;
        buf[i++] = (d < 10) ? ('0' + d) : ('a' + d - 10);
        v /= base;
    }
    while (i > 0) serial_putchar(buf[--i]);
}

static void serial_putint(int32_t v) {
    if (v < 0) { serial_putchar('-'); serial_putuint((uint32_t)(-v), 10); }
    else serial_putuint((uint32_t)v, 10);
}

void serial_printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    for (const char* p = fmt; *p; p++) {
        if (*p != '%') { serial_putchar(*p); continue; }
        p++;
        if (*p == 0) break;
        if (*p == '%') { serial_putchar('%'); continue; }
        // Skip flags, width, precision (e.g. "-", "0", "4", "." ...)
        while (*p && (*p == '-' || *p == '+' || *p == ' ' ||
               *p == '#' || *p == '.' || (*p >= '0' && *p <= '9'))) {
            p++;
        }
        if (*p == 0) break;
        char c = *p;
        if (c == 'l' || c == 'p') {                     // 64-bit values: %lx %lu %ld %p
            if (c == 'l') { while (*p == 'l') p++; c = *p; if (!c) break; } else c = 'x';
            uint64_t v = va_arg(ap, uint64_t);
            if ((c == 'd' || c == 'i') && (int64_t)v < 0) { serial_putchar('-'); v = (uint64_t)-(int64_t)v; }
            uint64_t base = (c == 'x' || c == 'X') ? 16 : 10;
            char t[24];
            int k = 0;
            if (!v) t[k++] = '0';
            while (v) { t[k++] = "0123456789abcdef"[v % base]; v /= base; }
            while (k) serial_putchar(t[--k]);
            continue;
        }
        if (c == 's') {
            const char* s = va_arg(ap, const char*);
            if (s) serial_puts(s);
        } else if (c == 'c') {
            serial_putchar((char)va_arg(ap, int));
        } else if (c == 'd' || c == 'i') {
            serial_putint(va_arg(ap, int));
        } else if (c == 'u') {
            serial_putuint(va_arg(ap, unsigned int), 10);
        } else if (c == 'x' || c == 'X') {
            serial_putuint(va_arg(ap, unsigned int), 16);
        } else {
            serial_putchar(c);
        }
    }
    va_end(ap);
}
