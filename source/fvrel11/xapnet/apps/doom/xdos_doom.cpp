// XDOS Doom (Z7DOOM.XAPP): doomgeneric's platform layer on XDOS. 0169 (2026-11-28).
// Links doomgeneric (GPL-2.0-only), so the module is GPL-2.0; key mapping after BMDS's
// programs/doom/platform.c (MIT, Jason Howard).
//
// Doom runs in its own cooperative task (DG_SleepMs sleeps, so the desktop, mouse and
// other windows keep running). Every frame it copies its 320x200 8-bit picture into a
// buffer; an LVGL timer on the main loop turns it into RGB565 in a canvas shown at 2x in a
// window, and reads the raw keyboard (xdos_v2_key_state) into Doom's key queue.
// Closing the window, Doom's own quit or I_Error jump back to the task's start, every
// block Doom allocated is returned, and the slot is released.
// Doom 在自己的工作中執行；畫面每幀轉成 RGB565 畫在視窗（2 倍），鍵盤讀原始按鍵狀態。
#include <lvgl.h>
#include <string.h>
#include <circle/sched/scheduler.h>
#include <circle/sched/task.h>
#include <circle/timer.h>
#include "xdos_corejobs.h"
#include "xdos_sdk_v1.h"
#include <fatfs/ff.h>

extern "C" {
#include "doomgeneric.h"
#include "doomkeys.h"
struct color { uint32_t b:8; uint32_t g:8; uint32_t r:8; uint32_t a:8; };
extern struct color colors[256];
void xdos_doom_libc_init(void);
void xdos_doom_free_all(void);
void *doom_malloc(size_t size);
void xdos_doom_sound_close(void);
void xdos_doom_sound_pump(void);
extern int xdos_doom_sound_target;
}

namespace {
constexpr int W = DOOMGENERIC_RESX, H = DOOMGENERIC_RESY;   // 320 x 200
int slot = -1;
lv_obj_t *body, *canvas;
lv_timer_t *timer;
uint16_t *rgb;                 // canvas buffer, RGB565 (window: 640x400, doubled here; overlay: 320x200)
constexpr int CW = 2 * W, CH = 2 * H;
uint8_t frame[W * H];          // last finished Doom frame (palette indexes)
bool frameReady;
#ifdef XDOS_DOOM_FULL
bool overlay;          // 0173: the picture is shown by the HVS overlay, full screen
#else
constexpr bool overlay = false;
#endif
volatile bool quitRequested, taskRunning;
CTask *task;
unsigned startMs;
void *exitJump[5];             // __builtin_setjmp buffer
// key queue: (pressed << 8) | doom key; filled on the main loop, read by the Doom task
uint16_t queue[64];
unsigned qHead, qTail;
unsigned char held[6];
unsigned char heldMods;

unsigned char DoomKey(unsigned char usage)
{
    if (usage >= 0x04 && usage <= 0x1d) return (unsigned char)('a' + usage - 0x04);
    if (usage >= 0x1e && usage <= 0x26) return (unsigned char)('1' + usage - 0x1e);
    if (usage >= 0x3a && usage <= 0x45) {
        static const unsigned char f[] = {KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6,
                                          KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12};
        return f[usage - 0x3a];
    }
    switch (usage) {
    case 0x27: return '0';
    case 0x28: case 0x58: return KEY_ENTER;
    case 0x29: return KEY_ESCAPE;
    case 0x2a: return KEY_BACKSPACE;
    case 0x2b: return KEY_TAB;
    case 0x2c: return KEY_USE;            // space opens doors
    case 0x2d: case 0x56: return KEY_MINUS;
    case 0x2e: case 0x57: return KEY_EQUALS;
    case 0x36: return KEY_STRAFE_L;       // ,
    case 0x37: return KEY_STRAFE_R;       // .
    case 0x48: return KEY_PAUSE;
    case 0x4f: return KEY_RIGHTARROW;
    case 0x50: return KEY_LEFTARROW;
    case 0x51: return KEY_DOWNARROW;
    case 0x52: return KEY_UPARROW;
    default: return 0;
    }
}
void Push(bool pressed, unsigned char key)
{
    if (!key) return;
    const unsigned next = (qHead + 1) & 63;
    if (next == qTail) return;
    queue[qHead] = (uint16_t)((pressed ? 0x100 : 0) | key);
    qHead = next;
}
void PollKeys()
{
    unsigned char keys[6];
    const unsigned state = xdos_v2_key_state(slot, keys);
    const unsigned char mods = state & 0xFF;
    // modifiers: Ctrl = fire, Shift = run, Alt = strafe
    struct { unsigned char mask, key; } modMap[] = {{0x11, KEY_FIRE}, {0x22, KEY_RSHIFT}, {0x44, KEY_RALT}};
    for (auto &m : modMap)
        if ((mods & m.mask) != (heldMods & m.mask)) Push((mods & m.mask) != 0, m.key);
    heldMods = mods;
    for (unsigned i = 0; i < 6; ++i) {   // released
        if (!held[i]) continue;
        bool still = false;
        for (unsigned j = 0; j < 6; ++j) still |= keys[j] == held[i];
        if (!still) Push(false, DoomKey(held[i]));
    }
    for (unsigned i = 0; i < 6; ++i) {   // pressed
        if (!keys[i]) continue;
        bool was = false;
        for (unsigned j = 0; j < 6; ++j) was |= held[j] == keys[i];
        if (!was) Push(true, DoomKey(keys[i]));
    }
    memcpy(held, keys, sizeof held);
}
void Release()
{
    if (timer) lv_timer_delete(timer);
    timer = nullptr;
#ifdef XDOS_DOOM_FULL
    if (overlay) xdos_overlay_close();
    overlay = false;
#endif
    if (canvas) lv_obj_delete(canvas);   // before its buffer is freed
    canvas = nullptr;
    xdos_doom_sound_close();
    xdos_doom_free_all();   // Doom's zone, WAD lumps and our canvas buffer
    rgb = nullptr;
    xdos_v2_exit(slot);     // the runtime deletes the window
}
void Tick(lv_timer_t *)
{
    if (!taskRunning) {     // Doom quit (menu, I_Error) or the window was closed
        // the task object (and its vtable in this slot) must be gone before the slot is freed
        if (task && CScheduler::Get()->IsValidTask(task)) return;
        task = nullptr;
        Release();
        return;
    }
    PollKeys();
    if (!frameReady || !rgb) return;
    frameReady = false;
    uint16_t pal[256];
    for (unsigned i = 0; i < 256; ++i)
        pal[i] = (uint16_t)(((colors[i].r & 0xF8) << 8) | ((colors[i].g & 0xFC) << 3) | (colors[i].b >> 3));
#ifdef XDOS_DOOM_FULL
    if (overlay) {
        for (unsigned i = 0; i < W * H; ++i) rgb[i] = pal[frame[i]];
        xdos_overlay_frame(rgb, W * 2);
        return;
    }
#endif
    // 0175: double the pixels here instead of an LVGL transform (much cheaper on core 0,
    // which also runs Doom and its sound: the window build stuttered)
    for (int y = 0; y < H; ++y) {
        const uint8_t *in = frame + y * W;
        uint16_t *a = rgb + (2 * y) * CW, *b = a + CW;
        for (int x = 0; x < W; ++x) { const uint16_t c = pal[in[x]]; a[2 * x] = a[2 * x + 1] = b[2 * x] = b[2 * x + 1] = c; }
    }
    lv_obj_invalidate(canvas);
}
void Close(void *)
{
    quitRequested = true;   // the Doom task sees it at its next sleep and jumps out; Tick releases
}

class DoomTask : public CTask {
public:
    DoomTask() : CTask(64 * 1024) { SetName("doom"); }
    void Run() override
    {
        // 0175: Doom's folders (config, saves, the temp MIDI file of the music player)
        f_mkdir("SD:/XDOS/DOOM");
        f_mkdir("SD:/XDOS/DOOM/tmp");
        f_mkdir("SD:/XDOS/DOOM/.savegame");
        if (__builtin_setjmp(exitJump) == 0) {
            static char arg0[] = "doom", arg1[] = "-iwad", arg2[96];
            strcpy(arg2, iwad);
            char *argv[] = {arg0, arg1, arg2, nullptr};
            doomgeneric_Create(3, argv);
            while (!quitRequested) doomgeneric_Tick();
        }
        taskRunning = false;   // Tick() on the main loop releases the slot
    }
    static char iwad[96];
};
char DoomTask::iwad[96];

bool FindIwad(char *out, unsigned size)
{
    static const char *const names[] = {"SD:/XDOS/DOOM/freedoom1.wad", "SD:/XDOS/DOOM/doom1.wad", "SD:/XDOS/DOOM/doom.wad",
                                        "SD:/XDOS/DOOM/freedoom2.wad", "SD:/XDOS/DOOM/doom2.wad",
                                        "SD:/XDOS/INBOX/freedoom1.wad", "SD:/XDOS/INBOX/doom1.wad"};
    for (auto *name : names) {
        FILINFO info;
        if (f_stat(name, &info) == FR_OK) { strncpy(out, name, size - 1); out[size - 1] = 0; return true; }
    }
    return false;
}
}

extern "C" void exit(int code)
{
    (void)code;
    __builtin_longjmp(exitJump, 1);
}

// ---- doomgeneric's platform functions (called on the Doom task) ----
extern "C" void DG_Init() { startMs = CTimer::GetClockTicks() / 1000; }
static unsigned drawnFrames;   // 0178 diagnostics
extern "C" { extern int gamestate, gametic, wipegamestate, paused, menuactive; int I_GetTime(void); int printf(const char *, ...); }
extern "C" void DG_DrawFrame()
{
    ++drawnFrames;
    memcpy(frame, DG_ScreenBuffer, sizeof frame);
    frameReady = true;
    if (quitRequested) __builtin_longjmp(exitJump, 1);
    CScheduler::Get()->Yield();   // let the main loop draw it
}
extern "C" void DG_SleepMs(uint32_t ms)
{
    if (quitRequested) __builtin_longjmp(exitJump, 1);
    xdos_doom_sound_pump();   // 0175: top the sound up between tics too
    {   // 0178: progress line every 2 s (game state, tics, frames) to find stalls
        static uint32_t last;
        const uint32_t now = CTimer::GetClockTicks() / 1000;
        if (now - last >= 2000) {
            last = now;
            printf("XDOS doom: state %d wipe %d gametic %d time %d frames %u paused %d menu %d\n",
                   gamestate, wipegamestate, gametic, I_GetTime(), drawnFrames, paused, menuactive);
        }
    }
    CScheduler::Get()->MsSleep(ms ? ms : 1);
}
extern "C" uint32_t DG_GetTicksMs() { return CTimer::GetClockTicks() / 1000 - startMs; }
extern "C" int DG_GetKey(int *pressed, unsigned char *key)
{
    if (qTail == qHead) return 0;
    const uint16_t e = queue[qTail];
    qTail = (qTail + 1) & 63;
    *pressed = (e >> 8) & 1;
    *key = (unsigned char)e;
    return 1;
}
extern "C" void DG_SetWindowTitle(const char *) {}

extern "C" int32_t xapp_entry(const XdosHostApiV1 *base)
{
    if (!base || base->abi_version != XDOS_ABI_VERSION) return -1;
    slot = xdos_v2_slot_of(reinterpret_cast<const void *>(xapp_entry));
    if (slot < 0) return -1;
    xdos_doom_libc_init();
#ifdef XDOS_DOOM_FULL
    body = xdos_v2_window(slot, "Doom (full screen)", 2 * W + 8, 2 * H + 8);
#else
    body = xdos_v2_window(slot, "Doom", 2 * W + 8, 2 * H + 8);
#endif
    if (!body) return -1;
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLLABLE);
    if (!FindIwad(DoomTask::iwad, sizeof DoomTask::iwad)) {
        auto *label = lv_label_create(body);
        lv_label_set_text(label, "No Doom data (IWAD) found.\n\nCopy freedoom1.wad (Freedoom, BSD licence)\n"
                                 "or doom1.wad to SD:/XDOS/DOOM/ and start Doom again.");
        lv_obj_center(label);
        xdos_v2_register_close(slot, [](void *) { xdos_v2_exit(slot); }, nullptr);
        return 0;
    }
    rgb = static_cast<uint16_t *>(doom_malloc(CW * CH * 2));
    if (!rgb) return -1;
    memset(rgb, 0, CW * CH * 2);
    canvas = lv_canvas_create(body);
    lv_canvas_set_buffer(canvas, rgb, CW, CH, LV_COLOR_FORMAT_RGB565);
    lv_obj_center(canvas);
    xdos_doom_sound_target = 24 * 1024;   // window build: more sound queued (LVGL shares core 0)
#ifdef XDOS_DOOM_FULL
    // 0173: full screen through the display hardware; 320x200 is shown 4:3 like on a CRT.
    // The window stays underneath (keys, Alt+F4); without the overlay it plays in the window.
    overlay = xdos_overlay_open(W, H, 4, 3) == 0;
#endif
    xdos_v2_register_key(slot, [](void *, unsigned) {}, nullptr);   // keys come from xdos_v2_key_state
    xdos_v2_register_close(slot, Close, nullptr);
    quitRequested = false;
    taskRunning = true;
    task = new DoomTask;
    if (!task) { taskRunning = false; Release(); return -1; }
    timer = lv_timer_create(Tick, 15, nullptr);
    return 0;
}
