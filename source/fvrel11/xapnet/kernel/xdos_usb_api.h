/* XDOS USB host devices for apps and Arduino sketches (C14 draft, R26).  Plain C, AAPCS32.
 *
 * Circle's USB host drivers run on core 0 (USB FIQ + plug-and-play in the main loop).
 * This API exposes them to any core through rings and snapshots, never blocking:
 *   - USB serial adapters (CDC-ACM, CH341, CP210x, FT231x, PL2303): "Serial2..Serial5"
 *   - Gamepads (Circle standard/PS3/PS4/Xbox/Switch Pro/8BitDo drivers): state snapshot
 *   - USB MIDI: event queue (4-byte USB-MIDI packets) in and out
 *   - Keyboard / mouse: event queues for sketches (the desktop keeps its own input)
 * Devices are numbered in plug order per class (0 = first).  A device that is unplugged
 * reports XDOS_USB_EGONE until the app closes it; a newly plugged device gets the
 * lowest free number.  Draft: names and limits may change after Codex's review.
 */
#ifndef XDOS_USB_API_H
#define XDOS_USB_API_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define XDOS_USB_ENODEV  -1     /* no such device (yet) */
#define XDOS_USB_EGONE   -2     /* unplugged */

/* ---- USB serial adapters (Arduino: Serial2 = xdos_usbser index 0, ...) ---- */
unsigned xdos_usbser_count(void);
int  xdos_usbser_begin(unsigned index, unsigned baud);          /* 0 ok; 8N1 */
int  xdos_usbser_write(unsigned index, const void *data, unsigned len);   /* bytes queued */
int  xdos_usbser_available(unsigned index);
int  xdos_usbser_read(unsigned index, void *buffer, unsigned len);        /* bytes copied */

/* ---- Gamepads ---- */
typedef struct {
    uint32_t buttons;          /* bit per button, Circle GAMEPAD_BUTTON_* order */
    int16_t  axes[6];          /* -32768..32767 (LX, LY, RX, RY, L2, R2) */
    uint8_t  hat;              /* 0..7 clockwise from up, 8 = centered */
    uint8_t  connected;
    uint16_t sequence;         /* increments on every report */
} XdosGamepadState;
unsigned xdos_gamepad_count(void);
int  xdos_gamepad_state(unsigned index, XdosGamepadState *state);
int  xdos_gamepad_rumble(unsigned index, unsigned strength);    /* 0..255, if supported */

/* ---- USB MIDI (USB-MIDI 1.0 event packets) ---- */
int  xdos_midi_available(void);                                 /* packets waiting */
int  xdos_midi_read(uint8_t packet[4]);                         /* 1 read, 0 none */
int  xdos_midi_write(const uint8_t packet[4]);                  /* 1 queued, 0 full */

/* ---- Keyboard / mouse events for sketches ---- */
int  xdos_usbkey_read(void);         /* next key: ASCII or XDOS key code (>255), -1 none */
typedef struct { int16_t dx, dy, wheel; uint8_t buttons; } XdosMouseEvent;
int  xdos_usbmouse_read(XdosMouseEvent *event);                 /* 1 read, 0 none */
/* Sketch input is only delivered while enabled (default off: the desktop owns input). */
void xdos_usbinput_capture(int enable);

#ifdef __cplusplus
}
#endif
#endif
