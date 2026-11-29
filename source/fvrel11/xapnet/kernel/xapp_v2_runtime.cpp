#include "xapp_v2_runtime.h"
#include "xdos_net_api.h"
#include "xdos_serial_api.h"
#include "xdos_gpio_api.h"
#include "xdos_pwm_api.h"
#include "xdos_bus_api.h"
#include "xapp_loader_v2.h"
#include "xdos_corejobs.h"
#include "xapp_ipc.h"
#include <fatfs/ff.h>
#include "xdos_ipc_api.h"
#include "xdos_xapp_memory.h"
#include <circle/memory.h>
#include <circle/new.h>
#include <circle/string.h>
#include <lvgl/lvgl.h>
#include <string.h>
#include <strings.h>
#include <fatfs/ff.h>

extern "C" void xdos_core0_service(void);

namespace {

struct Instance {
    void (*onClose)(void *);
    void *ctx;
    bool closing;
    bool exitPending;
    lv_obj_t *window;                       /* xdos_v2_window(), owned by the runtime */
    void (*onKey)(void *, unsigned);
    void *keyCtx;
    XdosScreen screen;                      /* R16-B: Full apps are exclusive */
    char name[24];                          /* taskbar / status name */
    char path[96];                          /* 0195: module file (single-instance check) */
    unsigned sliceStart;                    /* core-0 shared mode budget */
    unsigned slicesOver2ms;
    unsigned longStreak;                    /* consecutive slices over 10 ms */
    unsigned skip;
    bool throttled;
};
Instance instances[XappLoaderV2::Slots];
int throttledNotice = -1;                   /* slot to report once on the desktop */

constexpr unsigned kSliceBudgetUs = 2000;   /* aim per core-0 slice */
constexpr unsigned kSliceLongUs = 10000;    /* 3 in a row -> throttle */
static_assert(XappIpc::Slots == XappLoaderV2::Slots, "IPC slots must match loader");
static_assert(XappIpc::Payload == XDOS_IPC_PAYLOAD, "IPC payload must match public ABI");
XappIpc ipc;
XappIpc::Endpoint endpoints[XappLoaderV2::Slots];
char ipcNames[XappLoaderV2::Slots][24];     /* 0122: name given with xdos_ipc_register */
int focused = -1;                           /* slot whose window gets the keyboard */
bool capture = false;                       /* button went down on a V2 window */

constexpr int kTitleH = 34;
void PlaceWindow(lv_obj_t *window, int32_t x, int32_t y, int32_t width, int32_t height)
{
    auto *display=lv_obj_get_display(window);
    const int32_t maxX=LV_MAX(0,lv_display_get_horizontal_resolution(display)-width);
    const int32_t maxY=LV_MAX(0,lv_display_get_vertical_resolution(display)-height);
    lv_obj_set_pos(window,LV_CLAMP(0,x,maxX),LV_CLAMP(0,y,maxY));
}

bool Held(int slot)
{
    return slot >= 0 && slot < (int)XappLoaderV2::Slots && XappLoaderV2::IsHeld(slot);
}

bool Valid(lv_obj_t *obj) { return obj && lv_obj_is_valid(obj); }

void Focus(int slot)
{
    focused = slot;
    for (unsigned i = 0; i < XappLoaderV2::Slots; ++i) {
        lv_obj_t *w = instances[i].window;
        if (!Valid(w)) continue;
        lv_obj_t *bar = lv_obj_get_child(w, 0);
        if (bar) lv_obj_set_style_bg_color(bar, (int)i == slot ? lv_color_hex(0x1F5FAF) : lv_color_hex(0x5A6470), 0);
    }
    if (slot >= 0 && Valid(instances[slot].window)) lv_obj_move_foreground(instances[slot].window);
}

/* 0116 (user 2026-11-25 20:46 "點後面的視窗不會跑到前面"): with LVGL the USB mouse goes
 * straight to LVGL, so XappV2Runtime::Pointer (fed by the kernel mouse queue, used only
 * without LVGL) never saw the press. Every pointer input device now reports its presses
 * here: a press anywhere in a V2 window focuses it and brings it to the front.
 * 按下任何 XAPP 視窗（含其中元件）就移到最前面並取得焦點。 */
void OskPressed(lv_obj_t *obj);   /* 0121 on-screen keyboard, below */

void WindowPressed(lv_event_t *e)
{
    lv_obj_t *obj = static_cast<lv_obj_t *>(lv_event_get_param(e));
    if (!Valid(obj)) return;
    OskPressed(obj);
    lv_obj_t *screen = lv_obj_get_screen(obj);
    while (obj && lv_obj_get_parent(obj) && lv_obj_get_parent(obj) != screen) obj = lv_obj_get_parent(obj);
    for (unsigned i = 0; obj && i < XappLoaderV2::Slots; ++i)
        if (Held(i) && instances[i].window == obj) {
            if (!instances[i].closing && !instances[i].exitPending && (focused != (int)i ||
                lv_obj_get_index(obj) != (int32_t)lv_obj_get_child_count(screen) - 1))
                Focus((int)i);
            return;
        }
}


/* ---- 0121 on-screen keyboard (user 2026-11-25 21:48: "LVGL 鍵盤 Library，分 GUI／KIOSK、
 * 橫式／直式，會自動在螢幕畫一個鍵盤"). Touching a text area shows an LVGL keyboard on the
 * top layer; its keys go the same way as a USB keyboard (the window's key handler when the
 * app registered one, otherwise straight into the text area).
 *  - GUI (a V2 window smaller than the screen): floating keyboard at the bottom middle,
 *    the window is moved up while the keyboard is shown when it would be covered.
 *  - KIOSK / full screen: docked full width at the bottom; a full-screen window is made
 *    shorter while the keyboard is shown.
 *  - Landscape: 40 % (docked) / 36 % (GUI) of the height; portrait: 30 % / 28 %, full width.
 * Apps with their own lv_keyboard for that text area (Settings, Wi-Fi) are left alone.
 * XDOS.CFG OSK=OFF turns the automatic keyboard off (xdos_keyboard_show still works). */
struct Osk {
    lv_obj_t *panel, *keyboard, *target;
    lv_obj_t *window;          /* window moved or shortened while shown */
    int32_t winX, winY, winW, winH;
    int slot;                  /* window slot of the target, -1 none */
    int autoMode;              /* -1 not read yet, 0 off, 1 on */
} osk = {nullptr, nullptr, nullptr, nullptr, 0, 0, 0, 0, -1, -1};

lv_obj_t *TopOf(lv_obj_t *obj)
{
    lv_obj_t *screen = lv_obj_get_screen(obj);
    while (obj && lv_obj_get_parent(obj) && lv_obj_get_parent(obj) != screen) obj = lv_obj_get_parent(obj);
    return obj;
}

bool HasOwnKeyboard(lv_obj_t *root, lv_obj_t *ta)
{
    if (!root) return false;
    if (root != osk.keyboard && lv_obj_check_type(root, &lv_keyboard_class) &&
        lv_keyboard_get_textarea(root) == ta) return true;
    const uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; ++i) if (HasOwnKeyboard(lv_obj_get_child(root, i), ta)) return true;
    return false;
}

bool OskAuto()
{
    if (osk.autoMode < 0) {
        osk.autoMode = 1;
        FIL f;
        static char text[1024];
        UINT got = 0;
        if (f_open(&f, "SD:/XDOS/XDOS.CFG", FA_READ) == FR_OK) {
            f_read(&f, text, sizeof text - 1, &got);
            f_close(&f);
        }
        text[got] = 0;
        for (const char *line = text; *line;) {
            while (*line == ' ' || *line == '\t') ++line;
            if ((line[0] | 32) == 'o' && (line[1] | 32) == 's' && (line[2] | 32) == 'k' && line[3] == '=' &&
                (line[4] | 32) == 'o' && (line[5] | 32) == 'f' && (line[6] | 32) == 'f') osk.autoMode = 0;
            const char *next = strchr(line, '\n');
            if (!next) break;
            line = next + 1;
        }
    }
    return osk.autoMode > 0;
}

void OskRestoreWindow()
{
    if (osk.window && Valid(osk.window))
        PlaceWindow(osk.window, osk.winX, osk.winY, osk.winW, osk.winH);
    osk.window = nullptr;
}

void OskHide()
{
    OskRestoreWindow();
    if (osk.panel && Valid(osk.panel)) lv_obj_add_flag(osk.panel, LV_OBJ_FLAG_HIDDEN);
    osk.target = nullptr;
    osk.slot = -1;
}

void OskSend(unsigned key, const char *text)
{
    lv_obj_t *ta = osk.target;
    if (!Valid(ta)) { OskHide(); return; }
    if (osk.slot >= 0 && Held(osk.slot) && instances[osk.slot].onKey && key) {
        instances[osk.slot].onKey(instances[osk.slot].keyCtx, key);   /* like a USB key */
        return;
    }
    switch (key) {
    case 8: lv_textarea_delete_char(ta); return;
    case 256: lv_textarea_cursor_left(ta); return;
    case 257: lv_textarea_cursor_right(ta); return;
    case 13:
        if (lv_textarea_get_one_line(ta)) lv_obj_send_event(ta, LV_EVENT_READY, nullptr);
        else lv_textarea_add_char(ta, '\n');
        return;
    default:
        if (key) lv_textarea_add_char(ta, key);
        else if (text) lv_textarea_add_text(ta, text);
    }
}

void OskKey(lv_event_t *e)
{
    lv_obj_t *kb = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
    const uint32_t id = lv_buttonmatrix_get_selected_button(kb);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE) return;
    const char *t = lv_buttonmatrix_get_button_text(kb, id);
    if (!t || !strcmp(t, "abc") || !strcmp(t, "ABC") || !strcmp(t, "1#")) return;  /* mode keys */
    if (!strcmp(t, LV_SYMBOL_KEYBOARD) || !strcmp(t, LV_SYMBOL_CLOSE)) { OskHide(); return; }
    if (!strcmp(t, LV_SYMBOL_OK)) {
        /* OK = done. A one-line field also gets Enter (Terminal runs the command);
         * a multi-line one (Notepad) just closes the keyboard. */
        if (Valid(osk.target) && lv_textarea_get_one_line(osk.target)) {
            const bool handler = osk.slot >= 0 && Held(osk.slot) && instances[osk.slot].onKey;
            if (handler) OskSend(13, nullptr);
            else lv_obj_send_event(osk.target, LV_EVENT_READY, nullptr);
        }
        OskHide();
        return;
    }
    if (!strcmp(t, LV_SYMBOL_BACKSPACE)) { OskSend(8, nullptr); return; }
    if (!strcmp(t, LV_SYMBOL_NEW_LINE)) { OskSend(13, nullptr); return; }
    if (!strcmp(t, LV_SYMBOL_LEFT)) { OskSend(256, nullptr); return; }
    if (!strcmp(t, LV_SYMBOL_RIGHT)) { OskSend(257, nullptr); return; }
    const unsigned char c = static_cast<unsigned char>(t[0]);
    if (c >= 32 && c < 127 && !t[1]) OskSend(c, nullptr);
    else OskSend(0, t);   /* other UTF-8 text */
}

int SlotOfTop(lv_obj_t *top)
{
    for (unsigned i = 0; top && i < XappLoaderV2::Slots; ++i)
        if (Held(i) && instances[i].window == top) return (int)i;
    return -1;
}

void OskShow(lv_obj_t *ta)
{
    if (!Valid(ta)) return;
    lv_obj_t *layer = lv_layer_top();
    const int32_t W = lv_obj_get_width(layer), H = lv_obj_get_height(layer);
    const bool portrait = H > W;
    lv_obj_t *top = TopOf(ta);
    const int slot = SlotOfTop(top);
    const bool gui = slot >= 0 && lv_obj_get_width(top) < W - 8 && lv_obj_get_height(top) < H - 8;
    if (osk.target != ta) OskRestoreWindow();
    if (!osk.panel || !Valid(osk.panel)) {
        osk.panel = lv_obj_create(layer);
        lv_obj_remove_flag(osk.panel, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_pad_all(osk.panel, 6, 0);
        lv_obj_set_style_radius(osk.panel, 12, 0);
        lv_obj_set_style_border_width(osk.panel, 2, 0);
        lv_obj_set_style_border_color(osk.panel, lv_color_hex(0x5A7FA0), 0);
        osk.keyboard = lv_keyboard_create(osk.panel);
        lv_obj_set_size(osk.keyboard, lv_pct(100), lv_pct(100));
        lv_obj_center(osk.keyboard);
        lv_obj_add_event_cb(osk.keyboard, OskKey, LV_EVENT_VALUE_CHANGED, nullptr);
    }
    int32_t pw, ph;
    if (gui) {
        pw = portrait ? W : (W * 6 / 10 > 1100 ? 1100 : W * 6 / 10);
        ph = portrait ? H * 28 / 100 : H * 36 / 100;
    } else {
        pw = W;
        ph = portrait ? H * 30 / 100 : H * 40 / 100;
    }
    lv_obj_set_size(osk.panel, pw, ph);
    lv_obj_align(osk.panel, LV_ALIGN_BOTTOM_MID, 0, gui ? -8 : 0);
    lv_obj_set_style_radius(osk.panel, gui ? 12 : 0, 0);
    lv_obj_remove_flag(osk.panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(osk.panel);
    osk.target = ta;
    osk.slot = slot;
    /* Keep the text area's window clear of the keyboard. */
    const int32_t kbTop = H - ph - (gui ? 8 : 0);
    if (slot >= 0 && !osk.window) {
        const int32_t x = lv_obj_get_x(top), y = lv_obj_get_y(top);
        const int32_t w = lv_obj_get_width(top), h = lv_obj_get_height(top);
        if (y + h > kbTop) {
            osk.window = top; osk.winX = x; osk.winY = y; osk.winW = w; osk.winH = h;
            if (gui) PlaceWindow(top, x, kbTop - h > 0 ? kbTop - h : 0, w, h);
            else PlaceWindow(top, x, y, w, kbTop - y > 120 ? kbTop - y : h);
        }
    }
    lv_obj_update_layout(ta);
    lv_obj_scroll_to_view_recursive(ta, LV_ANIM_OFF);
}

void OskPressed(lv_obj_t *obj)
{
    if (osk.panel && Valid(osk.panel) && !lv_obj_has_flag(osk.panel, LV_OBJ_FLAG_HIDDEN)) {
        for (lv_obj_t *p = obj; p; p = lv_obj_get_parent(p))
            if (p == osk.panel) return;          /* a key press */
    }
    lv_obj_t *ta = nullptr;
    for (lv_obj_t *p = obj; p && !ta; p = lv_obj_get_parent(p))
        if (lv_obj_check_type(p, &lv_textarea_class)) ta = p;
    if (ta && !lv_obj_has_flag(ta, LV_OBJ_FLAG_CLICK_FOCUSABLE)) ta = nullptr;   /* read-only output */
    if (ta && OskAuto() && !HasOwnKeyboard(lv_obj_get_screen(ta), ta) &&
        !HasOwnKeyboard(lv_screen_active(), ta)) {
        OskShow(ta);
        return;
    }
    if (osk.target) {                            /* touched somewhere else */
        /* 0152 (user 2026-11-26 22:39): a press inside the window the keyboard pushed up
         * (e.g. its title bar to drag it) must not move that window back down: the drag
         * moves by pointer deltas, so the pointer would end up off the title bar. The
         * window stays where it is; it only goes back when the press is outside it.
         * 點的是被鍵盤推上去的視窗本身（例如標題列）時，只收鍵盤、視窗留在原地。 */
        for (lv_obj_t *p = obj; p && osk.window; p = lv_obj_get_parent(p))
            if (p == osk.window) { osk.window = nullptr; break; }
        OskHide();
    }
}

void OskService()
{
    if (osk.target && (!Valid(osk.target) || (osk.slot >= 0 && !Held(osk.slot)))) OskHide();
}

void HookPointers()
{
    static lv_indev_t *hooked[8];
    for (lv_indev_t *indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev)) {
        if (lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) continue;
        bool known = false;
        unsigned freeSlot = 8;
        for (unsigned i = 0; i < 8; ++i) {
            if (hooked[i] == indev) known = true;
            else if (!hooked[i] && freeSlot == 8) freeSlot = i;
        }
        if (known || freeSlot == 8) continue;
        lv_indev_add_event_cb(indev, WindowPressed, LV_EVENT_PRESSED, nullptr);
        hooked[freeSlot] = indev;
    }
}

void TitleDrag(lv_event_t *e)
{
    lv_obj_t *win = (lv_obj_t *)lv_event_get_user_data(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev || !Valid(win)) return;
    lv_point_t v;
    lv_indev_get_vect(indev, &v);
    if (!v.x && !v.y) return;
    PlaceWindow(win,lv_obj_get_x(win)+v.x,lv_obj_get_y(win)+v.y,
                lv_obj_get_width(win),lv_obj_get_height(win));
}

void CloseClicked(lv_event_t *e)
{
    XappV2Runtime::Close((int)(intptr_t)lv_event_get_user_data(e));
}

void DropWindow(unsigned slot)
{
    if (Valid(instances[slot].window)) lv_obj_delete(instances[slot].window);
    instances[slot].window = nullptr;
    if (focused != (int)slot) return;
    int next=-1;
    for (unsigned i=0;i<XappLoaderV2::Slots;++i) {
        const auto &candidate=instances[i];
        if (!Held(i) || candidate.closing || candidate.exitPending || !Valid(candidate.window))
            continue;
        if (next<0 || lv_obj_get_index(candidate.window)>lv_obj_get_index(instances[next].window))
            next=i;
    }
    Focus(next);
}

// Circle's heap does not recycle arbitrary large allocations. Reserve one
// arena at startup and recycle its blocks independently of the system heap.
constexpr size_t Alignment = alignof(max_align_t);
struct alignas(Alignment) Block {
    size_t capacity;
    Block *next;
    int owner;
};
constexpr int Free = -1;
Block *arena;
size_t slotLimit;
size_t used[XappLoaderV2::Slots];
bool memoryInitialized;

void InitializeMemory()
{
    if (memoryInitialized) return;
    memoryInitialized = true;
    const size_t bytes = CMemorySystem::Get()->GetHeapFreeSpace(HEAP_LOW) / 2
                         & ~(Alignment - 1);
    if (bytes <= sizeof(Block)) return;
    void *memory = CMemorySystem::HeapAllocate(bytes, HEAP_LOW);
    if (!memory) return;
    arena = new (memory) Block{bytes - sizeof(Block), nullptr, Free};
    slotLimit = bytes / XappLoaderV2::Slots;
}

void Coalesce()
{
    for (Block *block = arena; block && block->next;) {
        Block *next = block->next;
        if (block->owner == Free && next->owner == Free) {
            block->capacity += sizeof(Block) + next->capacity;
            block->next = next->next;
        } else {
            block = next;
        }
    }
}

void ReleaseMemory(unsigned slot)
{
    for (Block *block = arena; block; block = block->next)
        if (block->owner == static_cast<int>(slot))
            block->owner = Free;
    used[slot] = 0;
    Coalesce();
}

bool ValidSlot(int slot)
{
    return slot >= 0 && slot < static_cast<int>(XappLoaderV2::Slots)
        && XappLoaderV2::IsHeld(slot);
}

} // namespace

/* 0121 on-screen keyboard API (core 0). */
extern "C" void xdos_keyboard_show(lv_obj_t *textarea) { if (xdos_this_core() == 0) OskShow(textarea); }
extern "C" void xdos_keyboard_hide(void) { if (xdos_this_core() == 0) OskHide(); }
extern "C" int xdos_keyboard_visible(void)
{
    return osk.panel && Valid(osk.panel) && !lv_obj_has_flag(osk.panel, LV_OBJ_FLAG_HIDDEN);
}
extern "C" void xdos_keyboard_auto(int on) { osk.autoMode = on ? 1 : 0; if (!on) OskHide(); }

/* 0122 (user 2026-11-25 "Arduino 互相通訊的 IPC"): every IPC call works from any core
 * (marshalled to core 0); apps find each other by name. / IPC 可在任何核心呼叫，用名稱找對象。 */
namespace {
bool SameName(const char *a, const char *b)
{
    if (!a || !b || !*a) return false;
    for (; *a && *b; ++a, ++b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return false;
    }
    return !*a && !*b;
}
struct IpcCall {
    int op;
    unsigned slot;
    XdosIpcEndpoint a, b;
    const void *data;
    unsigned size;
    XdosIpcMessage *message;
    const char *name;
    char *out;
    int result;
};
void IpcCore0(void *arg)
{
    auto &c = *static_cast<IpcCall *>(arg);
    switch (c.op) {
    case 0:
        c.a = c.slot < XappLoaderV2::Slots ? XdosIpcEndpoint{c.slot, endpoints[c.slot].generation}
                                           : XdosIpcEndpoint{c.slot, 0};
        return;
    case 1:
        c.result = ipc.Send({c.a.slot, c.a.generation}, {c.b.slot, c.b.generation}, c.data, c.size);
        return;
    case 2: {
        XappIpc::Message value;
        c.result = ipc.Receive({c.a.slot, c.a.generation}, value);
        if (c.result == XappIpc::Ok) {
            c.message->source = {value.source.slot, value.source.generation};
            c.message->size = value.size;
            memcpy(c.message->data, value.data, sizeof c.message->data);
        }
        return;
    }
    case 3:   /* register */
        c.result = -1;
        if (c.slot < XappLoaderV2::Slots && Held((int)c.slot) && c.name) {
            unsigned i = 0;
            for (; c.name[i] && i + 1 < sizeof ipcNames[0]; ++i) ipcNames[c.slot][i] = c.name[i];
            ipcNames[c.slot][i] = 0;
            c.result = 0;
        }
        return;
    case 4:   /* find by registered name, then by window / taskbar name */
        c.result = -1;
        for (int pass = 0; pass < 2 && c.result; ++pass)
            for (unsigned i = 0; i < XappLoaderV2::Slots; ++i)
                if (Held((int)i) && endpoints[i].generation &&
                    SameName(c.name, pass ? instances[i].name : ipcNames[i])) {
                    c.a = {i, endpoints[i].generation};
                    c.result = 0;
                    break;
                }
        return;
    case 5:   /* name of an endpoint */
        c.result = -1;
        c.out[0] = 0;
        if (c.a.slot < XappLoaderV2::Slots && Held((int)c.a.slot) &&
            endpoints[c.a.slot].generation == c.a.generation) {
            const char *n = ipcNames[c.a.slot][0] ? ipcNames[c.a.slot] : instances[c.a.slot].name;
            unsigned i = 0;
            for (; n[i] && i < 23; ++i) c.out[i] = n[i];
            c.out[i] = 0;
            c.result = 0;
        }
        return;
    case 6:   /* broadcast: returns how many received it */
        c.result = 0;
        for (unsigned i = 0; i < XappLoaderV2::Slots; ++i)
            if (i != c.a.slot && Held((int)i) && endpoints[i].generation &&
                ipc.Send({c.a.slot, c.a.generation}, {i, endpoints[i].generation}, c.data, c.size) ==
                    XappIpc::Ok)
                ++c.result;
        return;
    }
}
int IpcRun(IpcCall &c)
{
    xdos_call_core0(IpcCore0, &c);
    return c.result;
}
}

extern "C" XdosIpcEndpoint xdos_ipc_endpoint(unsigned slot)
{
    IpcCall c{}; c.op = 0; c.slot = slot;
    IpcRun(c);
    return c.a;
}

extern "C" int xdos_ipc_send(XdosIpcEndpoint source, XdosIpcEndpoint target,
                              const void *data, unsigned size)
{
    IpcCall c{}; c.op = 1; c.a = source; c.b = target; c.data = data; c.size = size;
    return IpcRun(c);
}

extern "C" int xdos_ipc_receive(XdosIpcEndpoint receiver, XdosIpcMessage *message)
{
    if (!message) return XDOS_IPC_INVALID_PAYLOAD;
    IpcCall c{}; c.op = 2; c.a = receiver; c.message = message;
    return IpcRun(c);
}

extern "C" int xdos_ipc_register(unsigned slot, const char *name)
{
    IpcCall c{}; c.op = 3; c.slot = slot; c.name = name;
    return IpcRun(c);
}

extern "C" int xdos_ipc_find(const char *name, XdosIpcEndpoint *out)
{
    IpcCall c{}; c.op = 4; c.name = name;
    const int r = IpcRun(c);
    if (!r && out) *out = c.a;
    return r;
}

extern "C" int xdos_ipc_name_of(XdosIpcEndpoint endpoint, char *out24)
{
    if (!out24) return -1;
    IpcCall c{}; c.op = 5; c.a = endpoint; c.out = out24;
    return IpcRun(c);
}

extern "C" int xdos_ipc_broadcast(XdosIpcEndpoint source, const void *data, unsigned size)
{
    IpcCall c{}; c.op = 6; c.a = source; c.data = data; c.size = size;
    return IpcRun(c);
}

extern "C" size_t xdos_v2_memory_limit(void)
{
    return xdos_this_core() == 0 ? slotLimit : 0;
}

extern "C" void *xdos_v2_alloc(int slot, size_t bytes)
{
    if (xdos_this_core() != 0 || !ValidSlot(slot) || instances[slot].closing
        || instances[slot].exitPending || !bytes || bytes > slotLimit)
        return nullptr;

    const size_t aligned = (bytes + Alignment - 1) & ~(Alignment - 1);
    const size_t remaining = slotLimit - used[slot];
    for (Block *block = arena; block; block = block->next) {
        if (block->owner != Free || block->capacity < aligned) continue;
        const size_t spare = block->capacity - aligned;
        const bool split = spare >= sizeof(Block) + Alignment;
        const size_t capacity = split ? aligned : block->capacity;
        if (capacity + sizeof(Block) > remaining) continue;
        if (split) {
            void *tail = reinterpret_cast<unsigned char *>(block + 1) + aligned;
            block->next = new (tail) Block{spare - sizeof(Block), block->next, Free};
            block->capacity = aligned;
        }
        block->owner = slot;
        used[slot] += capacity + sizeof(Block);
        return block + 1;
    }
    return nullptr;
}

extern "C" int xdos_v2_free(int slot, void *pointer)
{
    if (xdos_this_core() != 0 || !ValidSlot(slot) || !pointer) return -1;
    for (Block *block = arena; block; block = block->next) {
        if (pointer != block + 1 || block->owner != slot) continue;
        used[slot] -= block->capacity + sizeof(Block);
        block->owner = Free;
        Coalesce();
        return 0;
    }
    return -1;
}

extern "C" int xdos_v2_slot_of(const void *address)
{
    const uintptr_t a = reinterpret_cast<uintptr_t>(address);
    for (unsigned i = 0; i < XappLoaderV2::Slots; ++i) {
        const uintptr_t base = XappLoaderV2::SlotBase(i);
        if (a >= base && a < base + XappLoaderV2::SlotBytes(i)) return (int)i;
    }
    return -1;
}

extern "C" void xdos_v2_register_close(int slot, void (*on_close)(void *), void *ctx)
{
    if (slot < 0 || slot >= (int)XappLoaderV2::Slots || !XappLoaderV2::IsHeld(slot)) return;
    instances[slot].onClose = on_close;
    instances[slot].ctx = ctx;
}

/* R19 modes (core 0 only). */
static bool headlessMode, kioskMode;

/* A movable window on its owning screen with a title bar and close button that
 * calls the app's registered on_close. Returns the content area; the runtime
 * deletes the window when the slot is released. Core 0 only. */
extern "C" lv_obj_t *xdos_v2_window(int slot, const char *title, int width, int height)
{
    if (!Held(slot)) return nullptr;
    Instance &in = instances[slot];
    if (Valid(in.window)) return lv_obj_get_child(in.window, 1);
    HookPointers();   /* 0116: presses raise windows (also a pointer added since) */
    const int32_t sw = lv_display_get_horizontal_resolution(lv_display_get_default());
    const int32_t sh = lv_display_get_vertical_resolution(lv_display_get_default());
    if (sw<=0 || sh<=kTitleH) return nullptr;
    if (width < 200) width = 200;
    if (height < 120) height = 120;
    if (width > sw) width = sw;
    if (height > sh - kTitleH) height = sh - kTitleH;
    /* R19 kiosk: the Full app fills the screen; the title bar (child 0) is kept
     * for the child layout but hidden, so the app cannot be moved or closed. */
    const bool kioskWindow = kioskMode && in.screen == XdosScreen::Full;
    const int32_t titleH = kioskWindow ? 0 : kTitleH;
    if (kioskWindow) { width = sw; height = sh; }
    lv_obj_t *win = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(win);
    lv_obj_set_size(win, width, height + titleH);
    /* 0114 (user 2026-11-25 20:16): the first window opens in the middle of the desktop,
     * each next one 36x44 px further right/down (1080p, scaled with the screen), in the
     * order they are opened. When the next step would leave the screen, or no XAPP window
     * is open, the cascade starts again in the middle. / 第一個視窗在桌面正中，之後依開啟順序錯開。 */
    static unsigned cascade;
    bool anyOpen = false;
    for (unsigned i = 0; i < XappLoaderV2::Slots; ++i)
        if ((int) i != slot && Valid(instances[i].window)) anyOpen = true;
    if (!anyOpen) cascade = 0;
    const int32_t stepX = LV_MAX(12, 36 * sh / 1080), stepY = LV_MAX(14, 44 * sh / 1080);
    const int32_t fullH = height + titleH;
    int32_t x = (sw - width) / 2 + (int32_t) cascade * stepX;
    int32_t y = (sh - fullH) / 2 + (int32_t) cascade * stepY;
    if (cascade && (x + width > sw || y + fullH > sh)) {
        cascade = 0;
        x = (sw - width) / 2;
        y = (sh - fullH) / 2;
    }
    ++cascade;
    if (kioskWindow) lv_obj_set_pos(win, 0, 0);
    else PlaceWindow(win,x,y,width,height+kTitleH);
    lv_obj_set_style_bg_color(win, lv_color_hex(0xF4F6F8), 0);
    lv_obj_set_style_bg_opa(win, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(win, lv_color_hex(0x30363D), 0);
    lv_obj_set_style_border_width(win, kioskWindow ? 0 : 1, 0);
    lv_obj_set_style_shadow_width(win, kioskWindow ? 0 : 12, 0);
    lv_obj_set_style_shadow_opa(win, LV_OPA_30, 0);
    lv_obj_remove_flag(win, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *bar = lv_obj_create(win);                   /* child 0 */
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, lv_pct(100), kTitleH);
    if (kioskWindow) lv_obj_add_flag(bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x1F5FAF), 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(bar, TitleDrag, LV_EVENT_PRESSING, win);
    lv_obj_t *label = lv_label_create(bar);
    lv_label_set_text(label, title ? title : "XAPP");
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 10, 0);
    lv_obj_t *close = lv_button_create(bar);
    lv_obj_set_size(close, kTitleH - 6, kTitleH - 6);
    lv_obj_align(close, LV_ALIGN_RIGHT_MID, -3, 0);
    lv_obj_set_style_bg_color(close, lv_color_hex(0xC0392B), 0);
    lv_obj_t *x_label = lv_label_create(close);
    lv_label_set_text(x_label, LV_SYMBOL_CLOSE);
    lv_obj_center(x_label);
    lv_obj_add_event_cb(close, CloseClicked, LV_EVENT_CLICKED, (void *)(intptr_t)slot);

    lv_obj_t *body = lv_obj_create(win);                  /* child 1: content */
    lv_obj_remove_style_all(body);
    lv_obj_set_pos(body, 0, titleH);
    lv_obj_set_size(body, width, height);
    lv_obj_set_style_pad_all(body, 8, 0);

    in.window = win;
    Focus(slot);
    return body;
}

/* Keys (ASCII, or the XDOS key codes above 255) go to the focused V2 window. */
extern "C" void xdos_v2_register_key(int slot, void (*on_key)(void *ctx, unsigned key), void *ctx)
{
    if (!Held(slot)) return;
    instances[slot].onKey = on_key;
    instances[slot].keyCtx = ctx;
}

/* 0195 (user 2026-11-28 23:43 "A 在 XAPP 做"): an app that wants one window calls this
 * at start. If another running instance of the same module exists, its window comes to
 * the front and 1 is returned (the caller then exits); otherwise 0. Core 0 only.
 * 只允許一個視窗的 App 在開頭呼叫：已有同一個模組在跑就把它帶到前面並回 1。 */
extern "C" int xdos_v2_single_instance(int slot)
{
    if (!Held(slot) || !instances[slot].path[0]) return 0;
    for (unsigned i = 0; i < XappLoaderV2::Slots; ++i) {
        if ((int) i == slot || !Held((int) i) || instances[i].closing || instances[i].exitPending) continue;
        if (strcasecmp(instances[i].path, instances[slot].path)) continue;
        Focus((int) i);
        return 1;
    }
    return 0;
}

/* 0195: name of a running app (taskbar name), for "sound is in use by ..." notices. */
extern "C" const char *xdos_v2_name_of(int slot)
{
    return Held(slot) ? instances[slot].name : "";
}

extern "C" void xdos_v2_exit(int slot)
{
    if (slot < 0 || slot >= (int)XappLoaderV2::Slots || !XappLoaderV2::IsHeld(slot)) return;
    instances[slot].exitPending = true;
}

/* Core 0 shared mode budget: see xdos_corejobs.h. */
extern "C" int xdos_v2_shared_begin(int slot)
{
    if (!Held(slot)) return 0;
    Instance &in = instances[slot];
    if (in.throttled && (in.skip++ & 3) != 0) return 0;
    in.sliceStart = xdos_core_time_us();
    return 1;
}

extern "C" void xdos_v2_shared_end(int slot)
{
    if (!Held(slot)) return;
    Instance &in = instances[slot];
    const unsigned us = xdos_core_time_us() - in.sliceStart;
    if (us > kSliceBudgetUs) ++in.slicesOver2ms;
    in.longStreak = us > kSliceLongUs ? in.longStreak + 1 : 0;
    if (in.longStreak >= 3 && !in.throttled) {
        in.throttled = true;
        throttledNotice = slot;
    }
}

extern "C" unsigned xdos_v2_shared_stats(int slot)
{
    return Held(slot) ? instances[slot].slicesOver2ms : 0;
}

void XappV2Runtime::SetName(int slot, const char *name)
{
    if (!Held(slot) || !name) return;
    strncpy(instances[slot].name, name, sizeof instances[slot].name - 1);
    instances[slot].name[sizeof instances[slot].name - 1] = 0;
}

static void AppendName(char *line, const char *name)
{
    const unsigned used = strlen(line);
    if (used + 3 >= 64) return;
    if (used) strcat(line, ", ");
    strncat(line, name, 63 - strlen(line));
}

void XappV2Runtime::CoreApps(char (*cpu)[64])
{
    for (unsigned c = 0; c < 4; ++c) cpu[c][0] = 0;
    bool onCore[XappLoaderV2::Slots] = {};
    for (unsigned core = 1; core < 4; ++core) {
        const void *owner = xdos_core_lend_owner(core);
        if (!owner) continue;
        const int slot = xdos_v2_slot_of(owner);
        if (slot >= 0 && Held(slot)) {
            AppendName(cpu[core], instances[slot].name);
            onCore[slot] = true;
        } else {
            AppendName(cpu[core], "app");
        }
    }
    for (unsigned i = 0; i < XappLoaderV2::Slots; ++i)
        if (XappLoaderV2::IsHeld(i) && !onCore[i] && !instances[i].closing)
            AppendName(cpu[0], instances[i].name);
}

void XappV2Runtime::SetHeadless(bool headless) { headlessMode = headless; }
bool XappV2Runtime::Headless() { return headlessMode; }
void XappV2Runtime::SetKiosk(bool kiosk) { kioskMode = kiosk; }
bool XappV2Runtime::Running(int slot) { return Held(slot) && !instances[slot].closing; }

unsigned XappV2Runtime::CloseScreenApps()
{
    unsigned asked = 0;
    for (unsigned i = 0; i < XappLoaderV2::Slots; ++i) {
        if (!XappLoaderV2::IsHeld(i) || instances[i].closing || instances[i].screen == XdosScreen::None)
            continue;
        if (!Close((int)i)) instances[i].exitPending = true;
        ++asked;
    }
    return asked;
}

bool XappV2Runtime::FullActive()
{
    for (unsigned i = 0; i < XappLoaderV2::Slots; ++i)
        if (XappLoaderV2::IsHeld(i) && instances[i].screen == XdosScreen::Full &&
            !instances[i].closing && !instances[i].exitPending) return true;
    return false;
}

int XappV2Runtime::TakeThrottled()
{
    const int slot = throttledNotice;
    throttledNotice = -1;
    return slot;
}

/* Module-only kernel exports (R16-B): nothing in the kernel calls them, so keep them
 * referenced from a live function or --gc-sections drops them before packing. */
extern "C" void xdos_net_release_slot(int slot);
extern "C" void xdos_gpio_release_slot(int slot);
extern "C" void xdos_pwm_release_slot(int slot);
extern "C" void xdos_lv_fs_init(void);                    /* C15-7 */
extern "C" const lv_font_t *xdos_lv_font_tc(int px);     /* C15-8 */
#include "xdos_lang_api.h"
extern "C" int xdos_audio_spectrum(unsigned char *out, int count);
extern "C" int xdos_stream_open(int jack);
extern "C" int xdos_stream_space(void);
extern "C" int xdos_stream_write(const void *data, int bytes);
extern "C" void xdos_stream_close(void);
extern "C" int xdos_stream_status(unsigned *fill, unsigned *underruns);
static const void *const kModuleExports[] = {
    (const void *)xdos_audio_spectrum, (const void *)xdos_stream_open, (const void *)xdos_stream_space,
    (const void *)xdos_stream_write, (const void *)xdos_stream_close, (const void *)xdos_stream_status,
    (const void *)xdos_tr, (const void *)xdos_lang_code, (const void *)xdos_lang_font, (const void *)xdos_lang_revision,
    (const void *)xdos_lv_fs_init, (const void *)xdos_lv_font_tc,
    (const void *)lv_binfont_create, (const void *)lv_binfont_destroy,
    (const void *)xdos_net_ready, (const void *)xdos_net_local_ip,
    (const void *)xdos_dns_start, (const void *)xdos_dns_poll,
    (const void *)xdos_tcp_open, (const void *)xdos_tcp_state, (const void *)xdos_tcp_send,
    (const void *)xdos_tcp_available, (const void *)xdos_tcp_recv, (const void *)xdos_tcp_close,
    (const void *)xdos_tcp_listen, (const void *)xdos_tcp_accept,
    (const void *)xdos_udp_open, (const void *)xdos_udp_sendto, (const void *)xdos_udp_recvfrom,
    (const void *)xdos_udp_close,
    (const void *)xdos_serial_write, (const void *)xdos_serial_space, (const void *)xdos_serial_available,
    (const void *)xdos_serial_read, (const void *)xdos_serial_peek, (const void *)xdos_serial_read_bytes,
    (const void *)xdos_gpio_attach, (const void *)xdos_gpio_detach, (const void *)xdos_gpio_events,
    (const void *)xdos_gpio_last_us, (const void *)xdos_gpio_wait_event,
    (const void *)xdos_pwm_config, (const void *)xdos_pwm_attach, (const void *)xdos_pwm_write,
    (const void *)xdos_pwm_detach,
    (const void *)xdos_i2c_begin, (const void *)xdos_i2c_write, (const void *)xdos_i2c_read,
    (const void *)xdos_i2c_write_read, (const void *)xdos_spi_begin, (const void *)xdos_spi_transfer,
    (const void *)xdos_core_sleep_us, (const void *)xdos_core_time_us,
    (const void *)xdos_core_lent_count, (const void *)xdos_core_lend_limit,
    (const void *)xdos_v2_shared_begin, (const void *)xdos_v2_shared_end,
    (const void *)xdos_v2_shared_stats,
};

int XappV2Runtime::Open(const char *path, const XdosHostApiV1 *api, bool large, XdosScreen screen)
{
    asm volatile("" :: "r"(kModuleExports) : "memory");
    InitializeMemory();
    if (headlessMode && screen != XdosScreen::None) return NO_SCREEN;
    if (screen == XdosScreen::Full && FullActive()) return SCREEN_BUSY;
    if (!large) {   /* 0169: a module bigger than a small slot (Doom) needs the large one */
        FILINFO info;
        if (f_stat(path, &info) == FR_OK && info.fsize > XDOS_XAPP_V2_SLOT_BYTES) large = true;
    }
    const int slot = XappLoaderV2::AcquireSlot(large);
    if (slot < 0) return XappLoaderV2::NO_SLOT;
    instances[slot] = Instance{};
    instances[slot].screen = screen;
    strncpy(instances[slot].path, path, sizeof instances[slot].path - 1);
    {   /* default name: file name without directory and extension */
        const char *leaf = path;
        for (const char *p = path; *p; ++p) if (*p == '/' || *p == ':') leaf = p + 1;
        unsigned n = 0;
        while (leaf[n] && leaf[n] != '.' && n + 1 < sizeof instances[slot].name) {
            instances[slot].name[n] = leaf[n];
            ++n;
        }
        instances[slot].name[n] = 0;
    }
    endpoints[slot] = ipc.Activate(slot);
    const XappLoaderV2::Result r = XappLoaderV2::ExecuteFile(path, api, (unsigned)slot, true);
    if (r != XappLoaderV2::OK) {
        /* A failing entry must not leave LVGL objects behind; release now. */
        DropWindow((unsigned)slot);
        instances[slot] = Instance{};
        ReleaseMemory(static_cast<unsigned>(slot));
        ipc.Deactivate(endpoints[slot]);
        endpoints[slot] = {};
        XappLoaderV2::ReleaseSlot((unsigned)slot);
        return r;
    }
    return slot;
}

/* 0168: raw keyboard state for the focused window: returns 0x100 | HID modifier bits and
 * fills keys[6] with the HID usages held (0 = none), or 0 (and zeros) when the slot's
 * window does not have the focus. Lets games see key up/down, Ctrl, Shift and Alt. */
extern "C" { extern volatile unsigned char xdos_kbd_mods, xdos_kbd_keys[6]; }
extern "C" unsigned xdos_v2_key_state(int slot, unsigned char keys[6])
{
    const bool mine = slot >= 0 && slot == focused && Held(slot) && instances[slot].window && !instances[slot].closing;
    for (unsigned i = 0; i < 6; ++i) keys[i] = mine ? xdos_kbd_keys[i] : 0;
    return mine ? 0x100u | xdos_kbd_mods : 0u;
}

/* UART CLOSE (Codex 2026-11-23): the focused V2 window, or -1. */
int XappV2Runtime::FocusedWindow()
{
    return Held(focused) && instances[focused].window && !instances[focused].closing ? focused : -1;
}

bool XappV2Runtime::Close(int slot)
{
    if (slot < 0 || slot >= (int)XappLoaderV2::Slots || !XappLoaderV2::IsHeld(slot)) return false;
    Instance &in = instances[slot];
    if (!in.onClose) return false;
    if (in.closing) return true;
    in.closing = true;
    ipc.Deactivate(endpoints[slot]);
    endpoints[slot] = {};
    in.onClose(in.ctx);
    return true;
}

void XappV2Runtime::Service()
{
    InitializeMemory();
    xdos_core0_service();
    {   /* 0116: pointer devices added later (USB mouse hotplug, UART test pointer) */
        static unsigned tick;
        if ((++tick & 63) == 0) HookPointers();
        OskService();
    }
    for (unsigned i = 0; i < XappLoaderV2::Slots; ++i) {
        if (!instances[i].exitPending) continue;
        xdos_net_release_slot((int)i);   /* R21: close its sockets */
        xdos_gpio_release_slot((int)i);  /* R23: detach its pins */
        xdos_pwm_release_slot((int)i);   /* R24: stop its PWM pins */
        DropWindow(i);
        instances[i] = Instance{};
        ipcNames[i][0] = 0;
        ReleaseMemory(i);
        ipc.Deactivate(endpoints[i]);
        endpoints[i] = {};
        XappLoaderV2::ReleaseSlot(i);
    }
}

void XappV2Runtime::Status(char *buffer, unsigned size)
{
    CString s;
    s.Format("slots");
    for (unsigned i = 0; i < XappLoaderV2::Slots; ++i) {
        CString part;
        const Instance &in = instances[i];
        part.Format(" %u=%s", i, !XappLoaderV2::IsHeld(i) ? "free" :
                    in.closing ? "closing" :
                    in.screen == XdosScreen::Full ? (in.throttled ? "full/throttled" : "full") :
                    in.screen == XdosScreen::None ? (in.throttled ? "none/throttled" : "none") :
                    (in.throttled ? "app/throttled" : "app"));
        s.Append(part);
    }
    CString lim;
    lim.Format(" lend %u/%u", xdos_core_lent_count(), xdos_core_lend_limit());
    s.Append(lim);
    s.Append(" cores");
    for (unsigned core = 1; core < 4; ++core) {
        int32_t result = 0;
        const int st = xdos_core_job_state(core, &result);
        CString part;
        if (st == -2) part.Format(" %u=lvgl", core);
        else if (st == 1) part.Format(" %u=running", core);
        else if (st == 0) part.Format(" %u=done(%d)", core, (int)result);
        else part.Format(" %u=?", core);
        s.Append(part);
    }
    strncpy(buffer, (const char *)s, size - 1);
    buffer[size - 1] = 0;
}

static int WindowAt(int x, int y)
{
    lv_point_t point{x,y};
    if (lv_indev_search_obj(lv_layer_top(),&point)) return -1;
    auto *screen=lv_screen_active();
    auto *hit=lv_indev_search_obj(screen,&point);
    while (hit && lv_obj_get_parent(hit)!=screen) hit=lv_obj_get_parent(hit);
    for (unsigned i=0;hit && i<XappLoaderV2::Slots;++i)
        if (Held(i) && instances[i].window==hit) return static_cast<int>(i);
    return -1;
}

bool XappV2Runtime::BlocksDesktopHover(int x, int y)
{
    return capture || WindowAt(x, y) >= 0;
}

bool XappV2Runtime::Pointer(int action, int x, int y)
{
    if (action == 1) {                       /* button down: pick the window under it */
        const int hit = WindowAt(x, y);
        if (hit<0 || (!instances[hit].closing && !instances[hit].exitPending)) Focus(hit);
        capture = hit >= 0;
        return capture;
    }
    if (action == 2) {                       /* button up */
        const bool was = capture;
        capture = false;
        return was;
    }
    if (capture) return true;                /* dragging inside a window */
    return false;                            /* hover over the desktop stays with the desktop */
}

unsigned XappV2Runtime::Windows(int *slots, char (*names)[24], unsigned max)
{
    unsigned n = 0;
    for (unsigned i = 0; i < XappLoaderV2::Slots && n < max; ++i) {
        const Instance &in = instances[i];
        if (!Held((int)i) || in.closing || in.exitPending || !Valid(in.window)) continue;
        slots[n] = (int)i;
        unsigned j = 0;
        for (; in.name[j] && j < 23; ++j) names[n][j] = in.name[j];
        names[n][j] = 0;
        ++n;
    }
    return n;
}

void XappV2Runtime::FocusWindow(int slot)
{
    if (slot >= 0 && (!Held(slot) || !Valid(instances[slot].window))) return;
    if (slot >= 0 && lv_obj_has_flag(instances[slot].window, LV_OBJ_FLAG_HIDDEN))
        lv_obj_remove_flag(instances[slot].window, LV_OBJ_FLAG_HIDDEN);
    Focus(slot);
}

bool XappV2Runtime::DeliverKey(unsigned key)
{
    if (!Held(focused)) { focused = -1; return false; }
    auto *window=instances[focused].window;
    if (!Valid(window) || lv_obj_get_screen(window)!=lv_screen_active()
        || lv_obj_has_flag(window,LV_OBJ_FLAG_HIDDEN)) return false;
    if (key == 264) return false;            /* XdosKeyWindows: desktop menu */
    if (key == 265) return Close(focused);   /* XdosKeyAltF4: close the focused V2 app */
    Instance &in = instances[focused];
    if (!in.onKey || in.closing || in.exitPending) return false;
    in.onKey(in.keyCtx, key);
    return true;
}
