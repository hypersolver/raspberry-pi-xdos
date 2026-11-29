// XDOS I2C / SPI for apps and sketches (R25, see xdos_bus_api.h).
#include "xdos_bus_api.h"
#include "xdos_corejobs.h"
#include <circle/i2cmaster.h>
#include <circle/spimaster.h>

namespace {
CI2CMaster *i2c;
CSPIMaster *spi;
volatile u32 i2cLock, spiLock;

void Lock(volatile u32 &l) { while (__atomic_exchange_n(&l, 1, __ATOMIC_ACQUIRE)) {} }
void Unlock(volatile u32 &l) { __atomic_store_n(&l, 0, __ATOMIC_RELEASE); }

struct Begin { unsigned clock, mode; int result; };

void I2cBeginOnCore0(void *arg)
{
    Begin &b = *static_cast<Begin *>(arg);
    if (!i2c) {
        i2c = new CI2CMaster(1, b.clock > 100000);
        if (!i2c || !i2c->Initialize()) { delete i2c; i2c = nullptr; b.result = -1; return; }
    }
    i2c->SetClock(b.clock);
    b.result = 0;
}

void SpiBeginOnCore0(void *arg)
{
    Begin &b = *static_cast<Begin *>(arg);
    if (!spi) {
        spi = new CSPIMaster(b.clock, (b.mode >> 1) & 1, b.mode & 1);
        if (!spi || !spi->Initialize()) { delete spi; spi = nullptr; b.result = -1; return; }
    } else {
        spi->SetClock(b.clock);
        spi->SetMode((b.mode >> 1) & 1, b.mode & 1);
    }
    b.result = 0;
}
} // namespace

extern "C" int xdos_i2c_begin(unsigned clock_hz)
{
    if (clock_hz < 10000 || clock_hz > 1000000) return -1;
    Lock(i2cLock);
    Begin b{clock_hz, 0, -1};
    xdos_call_core0(I2cBeginOnCore0, &b);
    Unlock(i2cLock);
    return b.result;
}

extern "C" int xdos_i2c_write(unsigned addr, const void *data, unsigned len)
{
    if (!i2c || addr > 0x7F) return -1;
    Lock(i2cLock);
    const int r = i2c->Write((u8)addr, data, len);
    Unlock(i2cLock);
    return r;
}

extern "C" int xdos_i2c_read(unsigned addr, void *buffer, unsigned len)
{
    if (!i2c || addr > 0x7F) return -1;
    Lock(i2cLock);
    const int r = i2c->Read((u8)addr, buffer, len);
    Unlock(i2cLock);
    return r;
}

extern "C" int xdos_i2c_write_read(unsigned addr, const void *wdata, unsigned wlen, void *rbuffer, unsigned rlen)
{
    if (!i2c || addr > 0x7F) return -1;
    Lock(i2cLock);
    const int r = i2c->WriteReadRepeatedStart((u8)addr, wdata, wlen, rbuffer, rlen);
    Unlock(i2cLock);
    return r;
}

extern "C" int xdos_spi_begin(unsigned clock_hz, unsigned mode)
{
    if (clock_hz < 4000 || clock_hz > 125000000 || mode > 3) return -1;
    Lock(spiLock);
    Begin b{clock_hz, mode, -1};
    xdos_call_core0(SpiBeginOnCore0, &b);
    Unlock(spiLock);
    return b.result;
}

extern "C" int xdos_spi_transfer(unsigned cs, const void *tx, void *rx, unsigned len)
{
    if (!spi || cs > 1 || !len) return -1;
    Lock(spiLock);
    int r;
    if (tx && rx) r = spi->WriteRead(cs, tx, rx, len);
    else if (tx) r = spi->Write(cs, tx, len);
    else if (rx) r = spi->Read(cs, rx, len);
    else r = -1;
    Unlock(spiLock);
    return r;
}
