// XDOS GPIO interrupts for apps and sketches (R23, see xdos_gpio_api.h).
// Core 0 takes the GPIO IRQ and only counts + timestamps + SEV; callers poll or wait.
#include "xdos_gpio_api.h"
#include "xdos_corejobs.h"
#include <circle/gpiomanager.h>
#include <circle/gpiopin.h>
#include <circle/interrupt.h>
#include <circle/synchronize.h>
#include <circle/timer.h>

namespace {
constexpr unsigned kPins = 8, kCores = 4;
struct Watch {
    volatile unsigned pin = 0;               // 0 = free (GPIO0/1 are not allowed)
    CGPIOPin *gpio = nullptr;
    int owner = -1;
    volatile u32 events = 0;
    volatile u32 lastUs = 0;
    u32 seen[kCores] = {};
};
Watch watches[kPins];
CGPIOManager *manager;

void OnEdge(void *param)                    // IRQ, core 0
{
    Watch &w = *static_cast<Watch *>(param);
    w.lastUs = CTimer::GetClockTicks();
    DataMemBarrier();
    ++w.events;
    DataSyncBarrier();
    asm volatile("sev");
}

struct AttachCall { unsigned pin, mode; int owner; int result; };

void AttachOnCore0(void *arg)
{
    AttachCall &c = *static_cast<AttachCall *>(arg);
    c.result = -1;
    if (!manager || c.pin < 2 || c.pin > 27 || c.pin == 14 || c.pin == 15) return;
    const unsigned edges = c.mode & 3;
    if (!edges) return;
    for (const Watch &w : watches) if (w.pin == c.pin) { c.result = -2; return; }   // already attached
    for (Watch &w : watches) {
        if (w.pin) continue;
        const TGPIOMode mode = (c.mode & XDOS_GPIO_PULLUP) ? GPIOModeInputPullUp :
                               (c.mode & XDOS_GPIO_PULLDOWN) ? GPIOModeInputPullDown : GPIOModeInput;
        w.gpio = new CGPIOPin(c.pin, mode, manager);
        if (!w.gpio) return;
        w.events = 0;
        w.lastUs = 0;
        for (u32 &s : w.seen) s = 0;
        w.owner = c.owner;
        w.gpio->ConnectInterrupt(OnEdge, &w);
        if (edges == XDOS_GPIO_FALLING) w.gpio->EnableInterrupt(GPIOInterruptOnFallingEdge);
        else w.gpio->EnableInterrupt(GPIOInterruptOnRisingEdge);
        if (edges == XDOS_GPIO_CHANGE) w.gpio->EnableInterrupt2(GPIOInterruptOnFallingEdge);
        DataMemBarrier();
        w.pin = c.pin;
        c.result = 0;
        return;
    }
}

void DetachOnCore0(void *arg)
{
    const unsigned pin = *static_cast<unsigned *>(arg);
    for (Watch &w : watches) {
        if (w.pin != pin) continue;
        w.pin = 0;
        DataMemBarrier();
        w.gpio->DisableInterrupt();
        w.gpio->DisableInterrupt2();
        w.gpio->DisconnectInterrupt();
        delete w.gpio;
        w.gpio = nullptr;
        w.owner = -1;
    }
}

Watch *Find(unsigned pin)
{
    for (Watch &w : watches) if (pin && w.pin == pin) return &w;
    return nullptr;
}
} // namespace

// Kernel side, core 0, once at boot (after the interrupt system).
void xdos_gpio_init(CInterruptSystem *interrupts)
{
    if (manager || !interrupts) return;
    manager = new CGPIOManager(interrupts);
    if (manager && !manager->Initialize()) { delete manager; manager = nullptr; }
}

// Kernel side, core 0: an app's slot is being released.
extern "C" void xdos_gpio_release_slot(int slot)
{
    for (Watch &w : watches) {
        if (!w.pin || w.owner != slot) continue;
        unsigned pin = w.pin;
        DetachOnCore0(&pin);
    }
}

extern "C" int xdos_gpio_attach(unsigned pin, unsigned mode)
{
    AttachCall call{pin, mode, xdos_v2_slot_of(__builtin_return_address(0)), -1};
    xdos_call_core0(AttachOnCore0, &call);
    return call.result;
}

extern "C" void xdos_gpio_detach(unsigned pin)
{
    xdos_call_core0(DetachOnCore0, &pin);
}

extern "C" uint32_t xdos_gpio_events(unsigned pin)
{
    const Watch *w = Find(pin);
    return w ? w->events : 0;
}

extern "C" uint32_t xdos_gpio_last_us(unsigned pin)
{
    const Watch *w = Find(pin);
    return w ? w->lastUs : 0;
}

extern "C" int64_t xdos_gpio_wait_event(uint32_t timeout_us)
{
    const unsigned core = (unsigned)xdos_this_core() % kCores;
    const uint32_t start = xdos_core_time_us();
    for (;;) {
        uint32_t mask = 0;
        for (Watch &w : watches) {
            const unsigned pin = w.pin;
            if (!pin) continue;
            const u32 now = w.events;
            if (now != w.seen[core]) { w.seen[core] = now; mask |= 1u << pin; }
        }
        if (mask) return mask;
        if (core == 0 || xdos_core_time_us() - start >= timeout_us) return 0;
        if (xdos_core_sleep_us(100)) return -1;      // stop requested for this core
    }
}
