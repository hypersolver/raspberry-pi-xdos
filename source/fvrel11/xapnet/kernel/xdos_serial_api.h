/* XDOS console serial for apps and Arduino sketches (C14, R22).  Plain C, AAPCS32.
 *
 * The debug console (mini UART, GPIO14/15, 921600) is shared with the XDOS UART
 * command service.  Sketches use it through two rings, callable from ANY core and
 * never blocking:
 *   - TX: xdos_serial_write() queues bytes; core 0 sends them between kernel log lines.
 *   - RX: every console line that is not an "@XDOS ..." command is queued for the
 *     sketch, followed by '\n' (Arduino Serial Monitor sends whole lines).
 * 4 KiB each way; when TX is full, write() returns how many bytes fitted.
 */
#ifndef XDOS_SERIAL_API_H
#define XDOS_SERIAL_API_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

unsigned xdos_serial_write(const void *data, unsigned len);   /* bytes queued */
unsigned xdos_serial_space(void);                             /* availableForWrite() */
unsigned xdos_serial_available(void);                         /* bytes to read */
int      xdos_serial_read(void);                              /* next byte or -1 */
int      xdos_serial_peek(void);                              /* next byte or -1, not removed */
unsigned xdos_serial_read_bytes(void *buffer, unsigned len);  /* bytes copied */

#ifdef __cplusplus
}
/* Kernel side (core 0): feed a non-command console line, and drain TX to the UART. */
class CSerialDevice;
void xdos_serial_feed_line(const char *line);
void xdos_serial_pump(CSerialDevice &serial);
#endif
#endif
