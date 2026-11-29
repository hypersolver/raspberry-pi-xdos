/* XDOS hardware PWM for apps and Arduino sketches (analogWrite, C14 R24).  Plain C, AAPCS32.
 *
 * Pi 3 has two PWM channels: channel 1 on GPIO12 or GPIO18, channel 2 on GPIO13 or
 * GPIO19 (one pin per channel at a time).  Both channels share one clock, so the
 * frequency and range set by xdos_pwm_config() apply to both.  Default: 490 Hz,
 * range 255 (Arduino analogWrite on an Uno).  M/S mode (fixed period).
 *
 * The 3.5 mm headphone audio uses the same PWM block: while music plays on the
 * headphone jack, PWM output is not available (attach returns -2) and vice versa.
 * Setup calls run on core 0 (any core may call); xdos_pwm_write() writes the duty
 * register directly and is safe from any core.
 */
#ifndef XDOS_PWM_API_H
#define XDOS_PWM_API_H
#ifdef __cplusplus
extern "C" {
#endif

int  xdos_pwm_config(unsigned frequency_hz, unsigned range);  /* 0 ok, -1 bad values */
int  xdos_pwm_attach(unsigned pin);                           /* 0 ok, -1 bad pin / channel busy, -2 audio */
int  xdos_pwm_write(unsigned pin, unsigned value);            /* 0..range; 0 ok, -1 pin not attached */
void xdos_pwm_detach(unsigned pin);                           /* pin back to input */

#ifdef __cplusplus
}
#endif
#endif
