/* XDOS I2C (Wire) and SPI for apps and Arduino sketches (C14 R25).  Plain C, AAPCS32.
 *
 * I2C: bus 1 on GPIO2 (SDA) / GPIO3 (SCL), 100 kHz or 400 kHz.
 * SPI: SPI0 on GPIO7..11 (CE1, CE0, MISO, MOSI, SCLK), chip select 0 or 1, modes 0..3.
 * begin() calls run on core 0 (pin setup); transfers run on the CALLING core, polled,
 * so a sketch on a borrowed core never stalls the desktop.  One transfer at a time
 * per bus across all cores (an internal spin lock); keep transfers short.
 * WriteRead with a repeated start: at most 16 bytes written (controller limit).
 * Return values: bytes transferred, or < 0 on error (NACK, timeout, bad args).
 */
#ifndef XDOS_BUS_API_H
#define XDOS_BUS_API_H
#ifdef __cplusplus
extern "C" {
#endif

int xdos_i2c_begin(unsigned clock_hz);                               /* 0 ok */
int xdos_i2c_write(unsigned addr, const void *data, unsigned len);
int xdos_i2c_read(unsigned addr, void *buffer, unsigned len);
/* Write then read with a repeated start (register read). */
int xdos_i2c_write_read(unsigned addr, const void *wdata, unsigned wlen, void *rbuffer, unsigned rlen);

int xdos_spi_begin(unsigned clock_hz, unsigned mode);                 /* mode 0..3, 0 ok */
int xdos_spi_transfer(unsigned cs, const void *tx, void *rx, unsigned len);   /* tx or rx may be 0 */

#ifdef __cplusplus
}
#endif
#endif
