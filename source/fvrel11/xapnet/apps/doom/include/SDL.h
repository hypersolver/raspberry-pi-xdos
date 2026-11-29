/* XDOS Doom: the few SDL helpers Chocolate Doom's midifile.c uses (0175). */
#ifndef XDOS_DOOM_SDL_H
#define XDOS_DOOM_SDL_H
#include <stdint.h>
static inline uint32_t SDL_SwapBE32(uint32_t v) { return __builtin_bswap32(v); }
static inline uint16_t SDL_SwapBE16(uint16_t v) { return __builtin_bswap16(v); }
#endif
