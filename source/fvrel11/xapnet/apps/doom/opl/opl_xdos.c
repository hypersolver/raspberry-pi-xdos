/* XDOS Doom (0175): software OPL "driver" for Chocolate Doom's OPL music code.
 * Implements the opl.h API directly (no hardware detection, no threads): register writes go
 * to the Nuked OPL3 emulator (opl3.c, LGPL-2.1+), music callbacks are kept in Chocolate
 * Doom's queue (opl_queue.c) and run in sample time while OPL_XDOS_Mix() renders audio,
 * which the Doom sound module calls when it mixes the effects. Based on Chocolate Doom's
 * opl_sdl.c (GPL-2.0+). / 軟體 OPL：音樂回呼依取樣時間執行，由音效混音時一起產生。 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "opl.h"
#include "opl_queue.h"
#ifdef XDOS_OPL_DBOPL
/* 0180: DOSBox DBOPL (GPL-2.0+, from Chocolate Doom 2.2.1) renders directly at 22050 Hz,
 * far cheaper than Nuked OPL3's per-native-sample model. / 改用 DOSBox OPL 模擬，較省 CPU。 */
#include "dbopl.h"
static Chip chip;
static Bit32s dbmix[2 * 512];
#else
#include "opl3.h"
static opl3_chip chip;
#endif

unsigned int opl_sample_rate = 22050;
static opl_callback_queue_t *queue;
static uint64_t current_time, pause_offset;
static int paused, inited, register_num;
static unsigned rate = 22050;

opl_init_result_t OPL_Init(unsigned int port_base)
{
    (void)port_base;
    if (!queue) queue = OPL_Queue_Create();
    OPL_Queue_Clear(queue);
    current_time = pause_offset = 0;
    paused = 0;
    rate = opl_sample_rate ? opl_sample_rate : 22050;
#ifdef XDOS_OPL_DBOPL
    DBOPL_InitTables();
    Chip__Chip(&chip);
    Chip__Setup(&chip, rate);
#else
    OPL3_Reset(&chip, rate);
#endif
    inited = 1;
    return OPL_INIT_OPL3;
}
void OPL_Shutdown(void) { inited = 0; if (queue) OPL_Queue_Clear(queue); }
void OPL_SetSampleRate(unsigned int r) { (void)r; opl_sample_rate = 22050; }   /* mixed at half of 44.1 kHz */
void OPL_WritePort(opl_port_t port, unsigned int value)
{
    if (port == OPL_REGISTER_PORT) register_num = value;
    else if (port == OPL_REGISTER_PORT_OPL3) register_num = value | 0x100;
    else if (port == OPL_DATA_PORT && inited) {
        if (register_num != OPL_REG_TIMER1 && register_num != OPL_REG_TIMER2 && register_num != OPL_REG_TIMER_CTRL)
#ifdef XDOS_OPL_DBOPL
            Chip__WriteReg(&chip, (Bit32u)register_num, (Bit8u)value);
#else
            OPL3_WriteRegBuffered(&chip, (uint16_t)register_num, (uint8_t)value);
#endif
    }
}
unsigned int OPL_ReadPort(opl_port_t port) { return port == OPL_REGISTER_PORT_OPL3 ? 0xff : 0; }
unsigned int OPL_ReadStatus(void) { return 0; }
void OPL_WriteRegister(int reg, int value)
{
    OPL_WritePort(reg & 0x100 ? OPL_REGISTER_PORT_OPL3 : OPL_REGISTER_PORT, (unsigned)reg);
    OPL_WritePort(OPL_DATA_PORT, (unsigned)value);
}
opl_init_result_t OPL_Detect(void) { return OPL_INIT_OPL3; }
void OPL_InitRegisters(int opl3)
{
    int r;
    for (r = OPL_REGS_LEVEL; r <= OPL_REGS_LEVEL + OPL_NUM_OPERATORS; ++r) OPL_WriteRegister(r, 0x3f);
    for (r = OPL_REGS_ATTACK; r <= OPL_REGS_WAVEFORM + OPL_NUM_OPERATORS; ++r) OPL_WriteRegister(r, 0x00);
    for (r = 1; r < OPL_REGS_LEVEL; ++r) OPL_WriteRegister(r, 0x00);
    OPL_WriteRegister(OPL_REG_WAVEFORM_ENABLE, 0x20);
    if (opl3) {
        OPL_WriteRegister(OPL_REG_NEW, 0x01);
        for (r = OPL_REGS_LEVEL; r <= OPL_REGS_LEVEL + OPL_NUM_OPERATORS; ++r) OPL_WriteRegister(r | 0x100, 0x3f);
        for (r = OPL_REGS_ATTACK; r <= OPL_REGS_WAVEFORM + OPL_NUM_OPERATORS; ++r) OPL_WriteRegister(r | 0x100, 0x00);
        for (r = 1; r < OPL_REGS_LEVEL; ++r) OPL_WriteRegister(r | 0x100, 0x00);
    }
    OPL_WriteRegister(OPL_REG_FM_MODE, 0x40);
    if (opl3) OPL_WriteRegister(OPL_REG_NEW, 0x01);
}
void OPL_SetCallback(uint64_t us, opl_callback_t callback, void *data)
{
    if (queue) OPL_Queue_Push(queue, callback, data, current_time - pause_offset + us);
}
void OPL_AdjustCallbacks(float factor) { if (queue) OPL_Queue_AdjustCallbacks(queue, current_time, factor); }
void OPL_ClearCallbacks(void) { if (queue) OPL_Queue_Clear(queue); }
/* 0176: music now renders on a borrowed core while Doom (core 0) starts / stops songs:
 * a recursive spin lock per core guards the chip, the callback queue and the player. */
int xdos_this_core(void);
static volatile int lock_flag, lock_owner = -1, lock_depth;
void OPL_Lock(void)
{
    const int me = xdos_this_core();
    if (lock_owner == me) { ++lock_depth; return; }
    while (__sync_lock_test_and_set(&lock_flag, 1)) {}
    lock_owner = me;
    lock_depth = 1;
}
void OPL_Unlock(void)
{
    if (--lock_depth) return;
    lock_owner = -1;
    __sync_lock_release(&lock_flag);
}
void OPL_Delay(uint64_t us) { (void)us; }
void OPL_SetPaused(int p) { paused = p; }

static void Advance(unsigned n)
{
    const uint64_t us = (uint64_t)n * OPL_SECOND / rate;
    current_time += us;
    if (paused) pause_offset += us;
    opl_callback_t cb; void *cbdata;
    while (!OPL_Queue_IsEmpty(queue) && current_time >= OPL_Queue_Peek(queue) + pause_offset) {
        if (!OPL_Queue_Pop(queue, &cb, &cbdata)) break;
        cb(cbdata);
    }
}
/* Adds n frames of OPL music (stereo, at the OPL rate) scaled by volume/128 to out. */
void OPL_XDOS_Mix(int32_t *out, unsigned n, int volume)
{
    static int16_t buf[2 * 512];
    if (!inited || !queue) return;
    OPL_Lock();
    unsigned done = 0;
    while (done < n) {
        unsigned chunk = n - done;
        if (chunk > 512) chunk = 512;
        if (!paused && !OPL_Queue_IsEmpty(queue)) {
            const uint64_t next = OPL_Queue_Peek(queue) + pause_offset;
            uint64_t until = next > current_time ? ((next - current_time) * rate + OPL_SECOND - 1) / OPL_SECOND : 0;
            if (until == 0) { Advance(0); continue; }
            if (until < chunk) chunk = (unsigned)until;
        }
#ifdef XDOS_OPL_DBOPL
        if (chip.opl3Active) {
            Chip__GenerateBlock3(&chip, chunk, dbmix);
            for (unsigned i = 0; i < 2 * chunk; ++i) buf[i] = (int16_t)(dbmix[i] > 32767 ? 32767 : dbmix[i] < -32768 ? -32768 : dbmix[i]);
        } else {
            Chip__GenerateBlock2(&chip, chunk, dbmix);
            for (unsigned i = 0; i < chunk; ++i) {
                const int16_t v = (int16_t)(dbmix[i] > 32767 ? 32767 : dbmix[i] < -32768 ? -32768 : dbmix[i]);
                buf[2 * i] = buf[2 * i + 1] = v;
            }
        }
#else
        OPL3_GenerateStream(&chip, buf, chunk);
#endif
        for (unsigned i = 0; i < chunk; ++i) {
            out[2 * (done + i)] += buf[2 * i] * volume / 128;
            out[2 * (done + i) + 1] += buf[2 * i + 1] * volume / 128;
        }
        done += chunk;
        Advance(chunk);
    }
    OPL_Unlock();
}

#ifdef XDOS_OPL_DBOPL
/* DBOPL builds its tables once with pow() and sin(); the kernel exports no libm, so small
 * double-precision versions are here (only called by DBOPL_InitTables). */
static double xexp(double x)
{
    int k = 0;
    while (x > 0.5) { x -= 0.69314718055994530942; ++k; }
    while (x < -0.5) { x += 0.69314718055994530942; --k; }
    double term = 1, sum = 1;
    for (int n = 1; n < 30; ++n) { term *= x / n; sum += term; }
    while (k > 0) { sum *= 2; --k; }
    while (k < 0) { sum /= 2; ++k; }
    return sum;
}
static double xlog(double x)   /* x > 0 */
{
    int k = 0;
    while (x > 1.5) { x /= 2; ++k; }
    while (x < 0.75) { x *= 2; --k; }
    const double y = (x - 1) / (x + 1), y2 = y * y;
    double term = y, sum = 0;
    for (int n = 1; n < 80; n += 2) { sum += term / n; term *= y2; }
    return 2 * sum + k * 0.69314718055994530942;
}
double dbopl_pow(double b, double e) { return xexp(e * xlog(b)); }
double dbopl_log10(double x) { return xlog(x) / 2.30258509299404568402; }
double dbopl_sin(double x)
{
    const double PI2 = 6.28318530717958647692;
    while (x > 3.14159265358979323846) x -= PI2;
    while (x < -3.14159265358979323846) x += PI2;
    double term = x, sum = x;
    for (int n = 1; n < 20; ++n) { term *= -x * x / ((2 * n) * (2 * n + 1)); sum += term; }
    return sum;
}
#endif
