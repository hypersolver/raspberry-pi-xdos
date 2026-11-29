/* XDOS Doom: sound effects (0171). Part of Z7DOOM.XAPP (GPL-2.0 with doomgeneric).
 * Doom's DMX lumps (8-bit unsigned, 11025 Hz mostly) are mixed on 16 channels into 44.1 kHz
 * stereo s16 and written to the kernel's PCM stream (xdos_pcm_open, HDMI audio). Each game
 * tic (I_UpdateSound) tops the stream up to about 70 ms ahead. No music yet (stub module).
 * Doom 音效：16 聲道混成 44.1 kHz 立體聲，經核心 PCM 串流從 HDMI 播出；音樂之後再做。 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "doomtype.h"
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"

int xdos_pcm_open(int jack);
int xdos_audio_jack(void);
int xdos_stream_space(void);
int xdos_stream_write(const void *data, int bytes);
void xdos_stream_close(void);
int xdos_stream_status(unsigned *fill, unsigned *underruns);
int doom_snprintf(char *out, size_t size, const char *fmt, ...);

/* config variables Doom binds when FEATURE_SOUND is set (normally in the SDL sound files) */
int use_libsamplerate = 0;
float libsamplerate_scale = 0.65f;
char *timidity_cfg_path = "";
void I_InitTimidityConfig(void) {}

#define CHANNELS 16
#define RATE 44100
#define TARGET_BYTES (12 * 1024)       /* keep ~70 ms queued */
typedef struct { const uint8_t *data; uint32_t len, pos, step; int left, right; int on; } Channel;
static Channel ch[CHANNELS];
/* 0176: the mixer runs on a borrowed core (1..3) so Doom's drawing on core 0 can no longer
 * starve the sound (both builds stuttered once OPL music was added). Without a free core it
 * falls back to mixing on core 0 at each tic, as before. */
int xdos_core_lend_any(int32_t (*job)(void *arg), void *arg);
int xdos_core_job_state(unsigned core, int32_t *result);
void xdos_core_request_stop(unsigned core);
int xdos_core_stop_requested(void);
int xdos_core_reclaim(unsigned core);
int xdos_core_sleep_us(uint32_t us);
void OPL_Lock(void);
void OPL_Unlock(void);
static volatile int chLock;
static void ChLock(void) { while (__sync_lock_test_and_set(&chLock, 1)) {} }
static void ChUnlock(void) { __sync_lock_release(&chLock); }
static int mixCore = -1;
static void MixOnce(void);
static boolean prefix;
static int opened;

static int GetSfxLumpNum(sfxinfo_t *sfx)
{
    char name[16];
    if (sfx->link) sfx = sfx->link;
    if (prefix) doom_snprintf(name, sizeof name, "ds%s", sfx->name);
    else doom_snprintf(name, sizeof name, "%s", sfx->name);
    return W_CheckNumForName(name);
}
static boolean Init(boolean use_sfx_prefix)
{
    prefix = use_sfx_prefix;
    memset(ch, 0, sizeof ch);
    const int jack = xdos_audio_jack();   /* Settings > System > Sound output (default 3.5 mm) */
    const int r = xdos_pcm_open(jack);
    opened = r == 0;
    printf("XDOS sound: PCM stream to %s %s (%d), %d channels, 44100 Hz\n", jack ? "3.5 mm jack" : "HDMI",
           opened ? "opened" : "FAILED", r, CHANNELS);
    return true;   /* keep Doom happy even without audio */
}
void xdos_doom_sound_close(void)   /* also from the platform layer when the window closes */
{
    if (mixCore >= 0) {   /* stop the mixer before Doom's data goes away */
        int32_t result;
        xdos_core_request_stop((unsigned)mixCore);
        while (xdos_core_job_state((unsigned)mixCore, &result) == 1) {}
        xdos_core_reclaim((unsigned)mixCore);
    }
    mixCore = -1;
    if (opened) xdos_stream_close();
    opened = 0;
}
static void Shutdown(void)
{
    if (opened) xdos_stream_close();
    opened = 0;
}
static void Params(Channel *c, int vol, int sep)
{
    if (vol < 0) vol = 0; if (vol > 127) vol = 127;
    if (sep < 0) sep = 0; if (sep > 254) sep = 254;
    c->left = vol * (254 - sep) / 127;   /* 0..254 */
    c->right = vol * sep / 127;
}
static int StartSound(sfxinfo_t *sfx, int channel, int vol, int sep)
{
    static unsigned started;
    if (++started <= 3) printf("XDOS sound: start %s on channel %d, vol %d sep %d\n", sfx->name, channel, vol, sep);
    if (channel < 0 || channel >= CHANNELS) return -1;
    const int lump = sfx->lumpnum >= 0 ? sfx->lumpnum : GetSfxLumpNum(sfx);
    if (lump < 0) return -1;
    const uint8_t *d = (const uint8_t *)W_CacheLumpNum(lump, PU_STATIC);
    const int size = W_LumpLength(lump);
    if (!d || size < 8 || d[0] != 3 || d[1] != 0) return -1;
    const uint32_t rate = d[2] | (d[3] << 8);
    uint32_t len = d[4] | (d[5] << 8) | (d[6] << 16) | ((uint32_t)d[7] << 24);
    if (len > (uint32_t)size - 8) len = (uint32_t)size - 8;
    if (len <= 32 || !rate) return -1;
    Channel *c = &ch[channel];
    ChLock();
    c->data = d + 8 + 16;          /* DMX pads 16 bytes at both ends */
    c->len = (len - 32) << 16;
    c->pos = 0;
    c->step = (rate << 16) / RATE;
    Params(c, vol, sep);
    c->on = 1;
    ChUnlock();
    return channel;
}
static void StopSound(int channel) { if (channel >= 0 && channel < CHANNELS) { ChLock(); ch[channel].on = 0; ChUnlock(); } }
static boolean IsPlaying(int channel) { return channel >= 0 && channel < CHANNELS && ch[channel].on; }
static void UpdateParams(int channel, int vol, int sep) { if (channel >= 0 && channel < CHANNELS) { ChLock(); Params(&ch[channel], vol, sep); ChUnlock(); } }
void OPL_XDOS_Mix(int32_t *out, unsigned n, int volume);
#define TARGET_BYTES_WINDOW (24 * 1024)   /* ~140 ms: the window build shares core 0 with LVGL */
int xdos_doom_sound_target = TARGET_BYTES;
static int32_t MixerJob(void *arg)
{
    (void)arg;
    while (!xdos_core_stop_requested()) {
        MixOnce();
        if (xdos_core_sleep_us(4000)) break;
    }
    return 0;
}
static void Update(void)
{
    if (!opened) return;
    if (mixCore < 0) {
        mixCore = xdos_core_lend_any(MixerJob, 0);
        if (mixCore >= 0) printf("XDOS sound: mixing on core %d\n", mixCore);
        else mixCore = -2;   /* no free core: mix here on core 0 */
    }
    static unsigned calls;
    if ((++calls % 350) == 1) {   /* about every 10 s, from core 0 */
        unsigned fill = 0, under = 0;
        const int state = xdos_stream_status(&fill, &under);
        printf("XDOS sound: stream state %d, %u bytes queued, %u underruns, mixer core %d\n", state, fill, under, mixCore);
    }
    if (mixCore == -2) MixOnce();
}
static void MixOnce(void)
{
    unsigned fill = 0, under = 0;
    const int state = xdos_stream_status(&fill, &under);
    if (state < 0) return;
    int want = xdos_doom_sound_target - (int)fill;
    const int space = xdos_stream_space();
    if (want > space) want = space;
    want &= ~7;   /* whole pairs of frames (music runs at half rate) */
    static int16_t buf[2048];
    static int32_t music[1024];   /* 512 frames of OPL stereo at 22050 Hz */
    while (want > 0) {
        const int frames = want / 4 > 1024 ? 1024 : want / 4;
        memset(music, 0, (size_t)frames * 4);   /* frames/2 stereo OPL frames */
        OPL_XDOS_Mix(music, (unsigned)frames / 2, 128);
        ChLock();
        for (int i = 0; i < frames; ++i) {
            int l = music[(i / 2) * 2], r = music[(i / 2) * 2 + 1];
            for (int k = 0; k < CHANNELS; ++k) {
                Channel *c = &ch[k];
                if (!c->on) continue;
                const int s = ((int)c->data[c->pos >> 16] - 128) << 8;   /* 8-bit unsigned -> 16-bit */
                l += s * c->left >> 8;
                r += s * c->right >> 8;
                c->pos += c->step;
                if (c->pos >= c->len) c->on = 0;
            }
            l = l > 32767 ? 32767 : l < -32768 ? -32768 : l;
            r = r > 32767 ? 32767 : r < -32768 ? -32768 : r;
            buf[2 * i] = (int16_t)l;
            buf[2 * i + 1] = (int16_t)r;
        }
        ChUnlock();
        xdos_stream_write(buf, frames * 4);
        want -= frames * 4;
    }
}
void xdos_doom_sound_pump(void) { Update(); }   /* also from the platform layer between tics */
static void CacheSounds(sfxinfo_t *sounds, int num) { (void)sounds; (void)num; }

static snddevice_t devices[] = {SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS, SNDDEVICE_WAVEBLASTER,
                                SNDDEVICE_SOUNDCANVAS, SNDDEVICE_AWE32};
sound_module_t DG_sound_module = {
    devices, sizeof devices / sizeof devices[0],
    Init, Shutdown, GetSfxLumpNum, Update, UpdateParams, StartSound, StopSound, IsPlaying, CacheSounds,
};

/* music (0175): Chocolate Doom's OPL music player (i_oplmusic.c) on the software OPL3 in
 * opl/opl_xdos.c; the songs are rendered with the effects in Update(). */
extern music_module_t music_opl_module;
char *xdos_doom_getenv(const char *name) { (void)name; return 0; }
static boolean MInit(void) { OPL_Lock(); const boolean r = music_opl_module.Init(); OPL_Unlock(); return r; }
static void MShutdown(void) { OPL_Lock(); music_opl_module.Shutdown(); OPL_Unlock(); }
static void MVol(int v) { OPL_Lock(); music_opl_module.SetMusicVolume(v); OPL_Unlock(); }
static void MPause(void) { OPL_Lock(); music_opl_module.PauseMusic(); OPL_Unlock(); }
static void MResume(void) { OPL_Lock(); music_opl_module.ResumeMusic(); OPL_Unlock(); }
static void *MReg(void *d, int l) { OPL_Lock(); void *h = music_opl_module.RegisterSong(d, l); OPL_Unlock(); return h; }
static void MUnreg(void *h) { OPL_Lock(); music_opl_module.UnRegisterSong(h); OPL_Unlock(); }
static void MPlay(void *h, boolean loop) { OPL_Lock(); music_opl_module.PlaySong(h, loop); OPL_Unlock(); }
static void MStop(void) { OPL_Lock(); music_opl_module.StopSong(); OPL_Unlock(); }
static boolean MIsPlaying(void) { OPL_Lock(); const boolean r = music_opl_module.MusicIsPlaying(); OPL_Unlock(); return r; }
static void MPoll(void) { if (music_opl_module.Poll) { OPL_Lock(); music_opl_module.Poll(); OPL_Unlock(); } }
music_module_t DG_music_module = {
    devices, sizeof devices / sizeof devices[0],
    MInit, MShutdown, MVol, MPause, MResume, MReg, MUnreg, MPlay, MStop, MIsPlaying, MPoll,
};

/* helpers Chocolate Doom's MIDI code expects (newer than doomgeneric's) */
uint32_t SDL_SwapBE32(uint32_t v) { return __builtin_bswap32(v); }
uint16_t SDL_SwapBE16(uint16_t v) { return __builtin_bswap16(v); }
FILE *M_fopen(const char *path, const char *mode) { return fopen(path, mode); }
int M_remove(const char *path) { return remove(path); }
void *I_Realloc(void *p, size_t size) { return realloc(p, size); }
