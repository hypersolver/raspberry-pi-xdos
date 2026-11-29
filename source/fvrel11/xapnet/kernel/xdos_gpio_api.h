/* XDOS GPIO interrupts for apps and Arduino sketches (C14 draft, R23).  Plain C, AAPCS32.
 *
 * attachInterrupt() on XDOS: the GPIO interrupt is taken on core 0 (Circle CGPIOPin
 * with an IRQ handler that only counts and timestamps), and the sketch, usually on a
 * borrowed core, polls or waits for events.  The user ISR does not run in interrupt
 * context: the SDK calls it from the sketch's own core when xdos_gpio_wait_event()
 * or a poll reports new edges, so the ISR may use any SDK call.  Expected latency:
 * a few microseconds to the core-0 IRQ, then up to ~0.5 ms to wake a WFE wait
 * (event stream granularity) unless the sketch is spinning on xdos_gpio_events().
 *
 * Pins: BCM GPIO numbers 2..27 (14/15 are the console, not allowed).  Up to 8 pins.
 */
#ifndef XDOS_GPIO_API_H
#define XDOS_GPIO_API_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define XDOS_GPIO_RISING   1
#define XDOS_GPIO_FALLING  2
#define XDOS_GPIO_CHANGE   3
#define XDOS_GPIO_PULLUP   0x10   /* or-ed into mode: input pull (attach re-inits the pin) */
#define XDOS_GPIO_PULLDOWN 0x20

/* Start counting edges on pin (made an input, pull from mode bits). 0 ok, <0 error.
 * Callable from any core (the setup runs on core 0). */
int xdos_gpio_attach(unsigned pin, unsigned mode);
void xdos_gpio_detach(unsigned pin);

/* Edges seen so far on pin (wraps), and the time of the last one (xdos_core_time_us()). */
uint32_t xdos_gpio_events(unsigned pin);
uint32_t xdos_gpio_last_us(unsigned pin);

/* Wait on the calling core until any attached pin of this app gets a new edge or
 * timeout_us passes (0 = no wait; on core 0 it never waits).  Returns a bit mask of pins with new edges since
 * the previous call on this core (bit n = GPIO n), 0 on timeout, -1 if a stop was
 * requested for this borrowed core. */
int64_t xdos_gpio_wait_event(uint32_t timeout_us);

#ifdef __cplusplus
}
#endif
#endif
