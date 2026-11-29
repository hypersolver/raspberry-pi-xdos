/* XDOS Doom (0175): definitions newer Chocolate Doom code (OPL music, MIDI files) expects
 * on top of doomgeneric's older headers. Forced in with -include for those files. */
#ifndef XDOS_DOOM_COMPAT_H
#define XDOS_DOOM_COMPAT_H
#define PACKED_STRUCT(...) struct __VA_ARGS__ __attribute__((packed))
typedef enum { opl_doom1_1_666, opl_doom2_1_666, opl_doom_1_9 } opl_driver_ver_t;
extern int opl_io_port;
extern char *snd_dmxoption;
#define getenv xdos_doom_getenv   /* no environment: always NULL (xdos_doom_sound.c) */
#endif
