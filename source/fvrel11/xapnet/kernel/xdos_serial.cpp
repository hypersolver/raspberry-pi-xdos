// XDOS console serial rings for apps / Arduino sketches (R22, see xdos_serial_api.h).
#include "xdos_serial_api.h"
#include <circle/serial.h>
#include <circle/synchronize.h>
#include <string.h>

namespace {
constexpr unsigned kRing = 4096;            // power of two
struct Ring {
    volatile u32 head = 0, tail = 0;
    u8 data[kRing];
    unsigned Used() const { return head - tail; }
    unsigned Space() const { return kRing - Used(); }
};
Ring tx, rx;
volatile u32 txLock;                         // several cores may write

void Lock() { while (__atomic_exchange_n(&txLock, 1, __ATOMIC_ACQUIRE)) {} }
void Unlock() { __atomic_store_n(&txLock, 0, __ATOMIC_RELEASE); }
}

extern "C" unsigned xdos_serial_write(const void *data, unsigned len)
{
    const u8 *p = static_cast<const u8 *>(data);
    Lock();
    unsigned n = len < tx.Space() ? len : tx.Space();
    for (unsigned i = 0; i < n; ++i) tx.data[(tx.head + i) & (kRing - 1)] = p[i];
    DataMemBarrier();
    tx.head += n;
    Unlock();
    return n;
}

extern "C" unsigned xdos_serial_space(void) { return tx.Space(); }
extern "C" unsigned xdos_serial_available(void) { return rx.Used(); }

extern "C" int xdos_serial_peek(void)
{
    if (!rx.Used()) return -1;
    return rx.data[rx.tail & (kRing - 1)];
}

extern "C" int xdos_serial_read(void)
{
    if (!rx.Used()) return -1;
    const int c = rx.data[rx.tail & (kRing - 1)];
    DataMemBarrier();
    ++rx.tail;
    return c;
}

extern "C" unsigned xdos_serial_read_bytes(void *buffer, unsigned len)
{
    u8 *p = static_cast<u8 *>(buffer);
    unsigned n = len < rx.Used() ? len : rx.Used();
    for (unsigned i = 0; i < n; ++i) p[i] = rx.data[(rx.tail + i) & (kRing - 1)];
    DataMemBarrier();
    rx.tail += n;
    return n;
}

// Core 0 (UART service): a console line that is not an @XDOS command.
void xdos_serial_feed_line(const char *line)
{
    const unsigned len = strlen(line);
    if (len + 1 > rx.Space()) return;        // drop whole lines, never half of one
    for (unsigned i = 0; i < len; ++i) rx.data[(rx.head + i) & (kRing - 1)] = (u8)line[i];
    rx.data[(rx.head + len) & (kRing - 1)] = '\n';
    DataMemBarrier();
    rx.head += len + 1;
}

// Core 0 main loop: send queued sketch output.
void xdos_serial_pump(CSerialDevice &serial)
{
    u8 chunk[256];
    while (tx.Used()) {
        unsigned n = tx.Used() < sizeof chunk ? tx.Used() : sizeof chunk;
        for (unsigned i = 0; i < n; ++i) chunk[i] = tx.data[(tx.tail + i) & (kRing - 1)];
        DataMemBarrier();
        tx.tail += n;
        serial.Write(chunk, n);
    }
}
