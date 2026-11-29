# 0091 experiment (user 2026-11-25 09:14): LVGL DIRECT mode on two framebuffer pages.
# LVGL renders straight into the hidden page; at the last flush of a frame we wait for
# VSync and move the display start (SetVirtualOffset) to that page: no copy of the
# rendered pixels. LVGL 9 copies only the previous frame's dirty areas into the other
# page (refr_sync_areas). Landscape only (rotation 0): portrait uses the GPU to rotate.
# Mode 1: framebuffer sections remapped Normal non-cacheable at run time (0094).
# Mode 2: framebuffer sections remapped Normal write-back; dirty rows are cleaned before a flip.
import os, sys
p, mode = sys.argv[1], int(sys.argv[2])
# 0107 fault injection (test builds only): XDOS_FLIPFAULT=1 flip refused, 2 VSync failed,
# 3 flip refused and page 0 never confirmed (mirror), 4 (three pages) pending page never
# confirmed (counter stuck and both VSyncs fail). One shot at the 300th flip attempt.
fault = int(os.environ.get('XDOS_FLIPFAULT', '0'))
# 0109 probe build: XDOS_HVSPROBE=1 reads the HVS SCALER_DISPSTATx frame counters around each flip.
hvsprobe = int(os.environ.get('XDOS_HVSPROBE', '0'))
# 0110 (user 2026-11-25 18:03): XDOS_LV_PAGES=3 renders into three framebuffer pages in turn.
pages = int(os.environ.get('XDOS_LV_PAGES', '3'))
# 0115 comparison build (Codex 18:34): XDOS_LATCH2=1 confirms a page only after the HVS frame count moved twice.
latch2 = int(os.environ.get('XDOS_LATCH2', '0'))
s = open(p).read()

def sub(old, new):
    global s
    if s.count(old) != 1:
        sys.exit('lvgl.cpp (direct): pattern not found: ' + old[:60])
    s = s.replace(old, new, 1)

helper = r'''
// ---- 0091 LVGL DIRECT page flip (test build) ----
#include <circle/synchronize.h>
#define XDOS_LV_DIRECT %d
#define XDOS_FLIPFAULT %d
#define XDOS_HVSPROBE %d
#define XDOS_LV_PAGES %d
#define XDOS_LATCH2 %d
#include "lvgl/src/display/lv_display_private.h"
#include <circle/memio.h>
#include <circle/bcm2835.h>
extern "C" unsigned xdos_display_rotation;   // kernel.cpp
extern "C" volatile int xdos_lv_direct_active = 0;
extern "C" volatile int xdos_lv_direct_redraw = 0;   // set after a video gave the screen back
extern "C" volatile unsigned xdos_lv_direct_flip_attempts = 0, xdos_lv_direct_flips = 0,
	xdos_lv_direct_vsync_fail = 0, xdos_lv_direct_flip_fail = 0;
extern "C" volatile int xdos_lv_direct_mirror = 0;   // 0105: reported in [LVDIR]
// 0106 (Codex 14:39): per-phase time of the last flush, cumulative microseconds.
// render = previous flush_ready -> this last flush; long = frames whose render+clean+offset
// exceeded one 60 Hz period (16667 us), i.e. the flip missed the next VSync.
extern "C" volatile unsigned xdos_lv_direct_render_us = 0, xdos_lv_direct_clean_us = 0,
	xdos_lv_direct_offset_us = 0, xdos_lv_direct_vsync_us = 0, xdos_lv_direct_long = 0,
	xdos_lv_direct_clean_rows = 0;
static unsigned s_dirReadyTick;
#if XDOS_HVSPROBE
// 0109: HVS display status (SCALER_DISPSTAT0/1/2 at HVS + 0x48/0x58/0x68): bits 17:12 frame
// count, 11:0 line. For each channel: how the frame count moved across the VSync wait
// (delta 0, 1, 2+), and the raw value after the flip. Reported in [HVS] by kernel.cpp.
extern "C" volatile unsigned xdos_hvs_raw[3] = {0, 0, 0}, xdos_hvs_d0[3] = {0, 0, 0},
	xdos_hvs_d1[3] = {0, 0, 0}, xdos_hvs_d2[3] = {0, 0, 0}, xdos_hvs_pre[3] = {0, 0, 0};
static inline unsigned XdosHvsStat (unsigned ch) { return read32 (ARM_IO_BASE + 0x400000 + 0x48 + 0x10 * ch); }
#endif
// 0103: partial buffers kept for the fallback; set when a flip or VSync fails
static void *s_dirPartial1, *s_dirPartial2;
static unsigned s_dirPartialBytes;
static volatile bool s_dirDegrade, s_dirMirror;   // 0104: mirror = keep both pages equal
static CBcmFrameBuffer *s_dirFb;
static u8 *s_dirPage[3];
static unsigned s_dirPitch, s_dirHeight;
static int s_dirCurTop = -1, s_dirCurBot = -1, s_dirPrevTop = -1, s_dirPrevBot = -1;
static int s_dirPrev2Top = -1, s_dirPrev2Bot = -1;   // 0110: the frame before the previous one
static unsigned s_dirPages = 2;                      // pages in use (3 only if the HVS counter works)
// 0110 page ownership (Codex 14:39: confirm the pending page, do not guess from time).
// scanned: page known to be on screen; pending: page flipped to but not yet confirmed;
// confirmed when the HVS frame count (SCALER_DISPSTATx bits 17:12, +1 at each frame
// start) has moved since the flip returned. LVGL may only write the third page.
static int s_dirScanned = 0, s_dirPending = -1;
static unsigned s_dirPendCount, s_dirHvsCh = 3;
extern "C" volatile unsigned xdos_lv_direct_fbsize = 0, xdos_lv_direct_hvsch = 3, xdos_lv_direct_hvs_moves = 0;   // 0110 diagnostics
extern "C" volatile unsigned xdos_lv_direct_pages = 2, xdos_lv_direct_waits = 0,
	xdos_lv_direct_wait_timeouts = 0, xdos_lv_direct_sync_extra = 0, xdos_lv_direct_wait_unconfirmed = 0;
static inline unsigned XdosFrameCount (void)
{
	return (read32 (ARM_IO_BASE + 0x400000 + 0x48 + 0x10 * s_dirHvsCh) >> 12) & 63;
}
static int XdosPageOf (const u8 *p)
{
	for (unsigned i = 0; i < s_dirPages; ++i)
		if (p >= s_dirPage[i] && p < s_dirPage[i] + s_dirPitch * s_dirHeight) return (int) i;
	return 0;
}
// 0110: LVGL syncs only the previous frame's areas into the page it draws next. With three
// pages that page is two frames old, so the areas of the frame before are added here,
// after LVGL saved this frame's areas (REFR_READY). / 補上前前一幀的區域。
#define XDOS_SYNC_KEEP 24
static lv_area_t s_dirSaved[XDOS_SYNC_KEEP];
static unsigned s_dirSavedN;
static bool s_dirFrameDone;
static void XdosDirectRefrReady (lv_event_t *e)
{
	lv_display_t *disp = (lv_display_t *) lv_event_get_target (e);
	if (!xdos_lv_direct_active || s_dirPages != 3 || !s_dirFrameDone) return;
	s_dirFrameDone = false;
	lv_area_t now[XDOS_SYNC_KEEP];
	unsigned n = 0;
	bool over = false;
	for (lv_area_t *a = (lv_area_t *) lv_ll_get_head (&disp->sync_areas); a;
	     a = (lv_area_t *) lv_ll_get_next (&disp->sync_areas, a)) {
		if (n < XDOS_SYNC_KEEP) now[n++] = *a;
		else { over = true; lv_area_join (&now[XDOS_SYNC_KEEP - 1], &now[XDOS_SYNC_KEEP - 1], a); }
	}
	(void) over;
	for (unsigned i = 0; i < s_dirSavedN; ++i) {
		lv_area_t *a = (lv_area_t *) lv_ll_ins_tail (&disp->sync_areas);
		if (!a) break;
		*a = s_dirSaved[i];
		++xdos_lv_direct_sync_extra;
	}
	for (unsigned i = 0; i < n; ++i) s_dirSaved[i] = now[i];
	s_dirSavedN = n;
}

// 0094 (Codex review): map only the 1 MiB sections that hold the framebuffer as Normal
// memory, at run time (the rest of the GPU carve-out stays Device). Short-descriptor L1
// table found through TTBR0; identity mapped. Mode 1 non-cacheable, mode 2 write-back.
static void XdosMapFramebuffer (uintptr base, size_t size)
{
	u32 ttbr0;
	asm volatile ("mrc p15, 0, %%0, c2, c0, 0" : "=r" (ttbr0));
	volatile u32 *table = (volatile u32 *) (uintptr) (ttbr0 & ~0x3FFFu);
	const u32 attr = XDOS_LV_DIRECT == 1 ? 0x11412u : 0x1141Eu;
	for (uintptr a = base & ~0xFFFFFu; a < base + size; a += 0x100000u) {
		volatile u32 *entry = &table[a >> 20];
		*entry = (u32) (a & 0xFFF00000u) | attr;
		asm volatile ("mcr p15, 0, %%0, c7, c10, 1" : : "r" (entry) : "memory");   // DCCMVAC
	}
	asm volatile ("dsb\n mcr p15, 0, %%0, c8, c3, 0\n dsb\n isb" : : "r" (0) : "memory");   // TLBIALLIS
	CLogger::Get ()->Write ("LVDIRECT", LogNotice, "framebuffer %%08x+%%u mapped %%s",
				(unsigned) base, (unsigned) size, XDOS_LV_DIRECT == 1 ? "NC" : "WB");
}

static bool XdosDirectSetup (lv_display_t *display, CBcmFrameBuffer *fb, unsigned w, unsigned h,
			     void *partial1, void *partial2, unsigned partialBytes)
{
	s_dirPartial1 = partial1; s_dirPartial2 = partial2; s_dirPartialBytes = partialBytes;
	if (xdos_display_rotation != 0) {
		CLogger::Get ()->Write ("LVDIRECT", LogWarning, "rotation %%u: direct mode off", xdos_display_rotation);
		return false;
	}
	if (!fb || fb->GetDepth () != 16 || fb->GetPitch () != w * 2
	    || fb->GetSize () < 2U * fb->GetPitch () * h) {
		CLogger::Get ()->Write ("LVDIRECT", LogWarning, "framebuffer not usable: direct mode off");
		return false;
	}
	s_dirFb = fb;
	s_dirPitch = fb->GetPitch ();
	s_dirHeight = h;
	s_dirPages = 2;
#if XDOS_LV_PAGES == 3
	// 0110: three pages need a framebuffer 3 screens high and a working HVS frame counter
	// (the channel whose count moves). Otherwise stay with two pages.
	if (fb->GetSize () >= 3U * s_dirPitch * h) {
		// The display's channel is enabled (bits 31:30 != 0) and its frame count moves once
		// per refresh: count the moves over 100 ms and take the channel with 4..8 of them.
		unsigned last[3], moves[3] = {0, 0, 0}, enabled[3];
		for (unsigned ch = 0; ch < 3; ++ch) {
			const unsigned v = read32 (ARM_IO_BASE + 0x400000 + 0x48 + 0x10 * ch);
			last[ch] = (v >> 12) & 63;
			enabled[ch] = v >> 30;
		}
		const unsigned t0 = CTimer::GetClockTicks ();
		while (CTimer::GetClockTicks () - t0 < 100000)
			for (unsigned ch = 0; ch < 3; ++ch) {
				const unsigned c = (read32 (ARM_IO_BASE + 0x400000 + 0x48 + 0x10 * ch) >> 12) & 63;
				if (c != last[ch]) { ++moves[ch]; last[ch] = c; }
			}
		for (unsigned ch = 0; ch < 3; ++ch)
			if (enabled[ch] && moves[ch] >= 4 && moves[ch] <= 8 && s_dirHvsCh == 3) s_dirHvsCh = ch;
		xdos_lv_direct_hvs_moves = moves[0] | moves[1] << 8 | moves[2] << 16 | (enabled[0] << 24) | (enabled[1] << 26) | (enabled[2] << 28);
		if (s_dirHvsCh != 3) s_dirPages = 3;
	}
	CLogger::Get ()->Write ("LVDIRECT", s_dirPages == 3 ? LogNotice : LogWarning, "%%u pages (HVS channel %%u, framebuffer %%u bytes)",
				s_dirPages, s_dirHvsCh, fb->GetSize ());
#endif
	XdosMapFramebuffer ((uintptr) fb->GetBuffer (), s_dirPages * s_dirPitch * h);
	for (unsigned i = 0; i < 3; ++i) s_dirPage[i] = (u8 *) (uintptr) fb->GetBuffer () + i * s_dirPitch * h;
	s_dirScanned = 0; s_dirPending = -1;
	if (s_dirPages == 3) {
		// page 0 is on screen (boot splash): LVGL starts in pages 1 and 2
		lv_display_set_buffers (display, s_dirPage[1], s_dirPage[2], s_dirPitch * h,
					LV_DISPLAY_RENDER_MODE_DIRECT);
		lv_display_add_event_cb (display, XdosDirectRefrReady, LV_EVENT_REFR_READY, nullptr);
	} else
		lv_display_set_buffers (display, s_dirPage[0], s_dirPage[1], s_dirPitch * h,
					LV_DISPLAY_RENDER_MODE_DIRECT);
	xdos_lv_direct_pages = s_dirPages;
	xdos_lv_direct_fbsize = fb->GetSize ();
	xdos_lv_direct_hvsch = s_dirHvsCh;
	xdos_lv_direct_active = XDOS_LV_DIRECT;
	CLogger::Get ()->Write ("LVDIRECT", LogNotice, "mode %%d: %%u pages from %%p pitch %%u",
				XDOS_LV_DIRECT, s_dirPages, s_dirPage[0], s_dirPitch);
	return true;
}

static bool XdosDirectFlush (lv_display_t *pDisplay, const lv_area_t *pArea, u8 *pBuffer)
{
	if (!xdos_lv_direct_active) return false;
	if (s_dirCurTop < 0 || pArea->y1 < s_dirCurTop) s_dirCurTop = pArea->y1;
	if (pArea->y2 > s_dirCurBot) s_dirCurBot = pArea->y2;
	xdos_p0_dirty_pixels += (unsigned) ((pArea->x2 - pArea->x1 + 1) * (pArea->y2 - pArea->y1 + 1));
	if (!lv_display_flush_is_last (pDisplay)) { lv_display_flush_ready (pDisplay); return true; }
	const unsigned page = (unsigned) XdosPageOf (pBuffer);
	const unsigned tStart = CTimer::GetClockTicks ();
	const unsigned tRender = s_dirReadyTick ? tStart - s_dirReadyTick : 0;
#if XDOS_LV_DIRECT == 2
	int top = s_dirCurTop, bot = s_dirCurBot;
	if (s_dirPrevTop >= 0 && s_dirPrevTop < top) top = s_dirPrevTop;
	if (s_dirPrevBot > bot) bot = s_dirPrevBot;
	if (s_dirPages == 3) {   // 0110: the page also got the sync copy of the frame before
		if (s_dirPrev2Top >= 0 && (top < 0 || s_dirPrev2Top < top)) top = s_dirPrev2Top;
		if (s_dirPrev2Bot > bot) bot = s_dirPrev2Bot;
	}
	if (top < 0) top = 0;
	if (bot >= (int) s_dirHeight) bot = (int) s_dirHeight - 1;
	if (top <= bot) {
		CleanAndInvalidateDataCacheRange ((u32) (uintptr) (s_dirPage[page] + top * s_dirPitch),
						  (u32) ((bot - top + 1) * s_dirPitch));
		xdos_lv_direct_clean_rows += (unsigned) (bot - top + 1);
	}
#endif
	DataSyncBarrier ();
	const unsigned tClean = CTimer::GetClockTicks ();
	// 0101 (user 2026-11-25 "上下捲動AP清單 畫面會有破碎殘影"): the new display start is
	// latched at the next VSync. Waiting *before* the flip let LVGL start the next frame
	// in the page still on screen (torn, broken rows). Flip first, then wait for the VSync
	// that shows it; only then is the old page free. / 先換頁再等 VSync，舊頁才可重畫。
	// 0102 (Codex review): if the flip is refused, LVGL would next draw into the page that
	// is still shown. Retry; if it still fails, copy this frame's rows into the shown page
	// so the screen is right (the next frame may tear) and log it once.
	bool confirmed = true;   // 0111: false = cannot tell which page is on screen
	if (s_dirPages == 3 && s_dirPending >= 0) {
		// 0110: the page flipped to last time must be on screen before this flip, or the
		// page LVGL draws next (the one shown before it) could still be scanned.
#if XDOS_LATCH2
		// 0115: stricter test: the count must have moved at least twice ((count - flip) & 63 >= 2)
		if (((XdosFrameCount () - s_dirPendCount) & 63) < 2) {
			++xdos_lv_direct_waits;
			const unsigned t0 = CTimer::GetClockTicks ();
			while (((XdosFrameCount () - s_dirPendCount) & 63) < 2)
#else
		if (XdosFrameCount () == s_dirPendCount) {
			++xdos_lv_direct_waits;
			const unsigned t0 = CTimer::GetClockTicks ();
			while (XdosFrameCount () == s_dirPendCount)
#endif
				if (CTimer::GetClockTicks () - t0 > 50000) {   // 3 frames: counter stuck
					// 0111 (Codex 18:59): two VSyncs after the flip prove the latch; if either
					// fails, nothing is released: the frame goes to every page and the
					// display falls back (0103/0104). / 兩次 VSync 都要成功才放行。
					++xdos_lv_direct_wait_timeouts;
					confirmed = s_dirFb->WaitForVerticalSync () && s_dirFb->WaitForVerticalSync ();
					if (!confirmed) ++xdos_lv_direct_wait_unconfirmed;
					break;
				}
		}
#if XDOS_FLIPFAULT == 4
		// 0111 test: at the 300th flip the counter "sticks" and both VSyncs "fail"
		if (xdos_lv_direct_flip_attempts + 1 == 300) {
			++xdos_lv_direct_wait_timeouts; ++xdos_lv_direct_wait_unconfirmed; confirmed = false;
			CLogger::Get ()->Write ("LVDIRECT", LogWarning, "fault injection 4");
		}
#endif
		if (confirmed) {
			s_dirScanned = s_dirPending;
			s_dirPending = -1;
		}
	}
	++xdos_lv_direct_flip_attempts;
#if XDOS_FLIPFAULT
	const bool inject = xdos_lv_direct_flip_attempts == 300;
	if (inject) CLogger::Get ()->Write ("LVDIRECT", LogWarning, "fault injection %%d", XDOS_FLIPFAULT);
#endif
	bool flipped = false;
	for (unsigned tries = 0; tries < 3 && !flipped && confirmed; ++tries) {
		flipped = s_dirFb->SetVirtualOffset (0, page * s_dirHeight);
#if XDOS_FLIPFAULT == 1 || XDOS_FLIPFAULT == 3
		if (inject) flipped = false;
#endif
	}
	if (s_dirPages == 3 && flipped) { s_dirPendCount = XdosFrameCount (); s_dirPending = (int) page; }
	const unsigned tOffset = CTimer::GetClockTicks ();
#if XDOS_HVSPROBE
	unsigned hvsBefore[3];
	for (unsigned ch = 0; ch < 3; ++ch) {
		hvsBefore[ch] = XdosHvsStat (ch);
		// frame count already moved between the end of the last VSync wait and this flip?
		if (((hvsBefore[ch] >> 12) & 63) != ((xdos_hvs_raw[ch] >> 12) & 63)) ++xdos_hvs_pre[ch];
	}
#endif
#if XDOS_FLIPFAULT == 2
	const bool synced = (s_dirPages == 3 ? confirmed : s_dirFb->WaitForVerticalSync ()) && !inject;
#else
	const bool synced = s_dirPages == 3 ? confirmed : s_dirFb->WaitForVerticalSync ();   // 0110: no wait with 3 pages
#endif
	const unsigned tSync = CTimer::GetClockTicks ();
#if XDOS_HVSPROBE
	for (unsigned ch = 0; ch < 3; ++ch) {
		const unsigned after = XdosHvsStat (ch);
		const unsigned d = (((after >> 12) & 63) - ((hvsBefore[ch] >> 12) & 63)) & 63;
		if (d == 0) ++xdos_hvs_d0[ch]; else if (d == 1) ++xdos_hvs_d1[ch]; else ++xdos_hvs_d2[ch];
		xdos_hvs_raw[ch] = after;
	}
#endif
	xdos_lv_direct_render_us += tRender;
	xdos_lv_direct_clean_us += tClean - tStart;
	xdos_lv_direct_offset_us += tOffset - tClean;
	xdos_lv_direct_vsync_us += tSync - tOffset;
	if (tRender + (tOffset - tStart) > 16667U) ++xdos_lv_direct_long;
	if (!synced) ++xdos_lv_direct_vsync_fail;
	if (flipped && synced && !s_dirMirror) ++xdos_lv_direct_flips;
	else {
		// 0103 (Codex review): a refused flip or a missing VSync means we cannot be sure
		// which page is on screen. Copy this frame into the other page too, so both pages
		// match, and go back to the partial (copying) path before the next frame.
		// 換頁或 VSync 失敗：兩頁都寫入這一幀，下一幀前退回 partial 路徑。
		if (!flipped) ++xdos_lv_direct_flip_fail;
		int top = s_dirCurTop < 0 ? 0 : s_dirCurTop, bot = s_dirCurBot < 0 ? (int) s_dirHeight - 1 : s_dirCurBot;
		if (bot >= (int) s_dirHeight) bot = (int) s_dirHeight - 1;
		for (unsigned other = 0; other < s_dirPages; ++other) {   // 0110: every other page
			if (other == page) continue;
			memcpy (s_dirPage[other] + top * s_dirPitch, s_dirPage[page] + top * s_dirPitch,
				(bot - top + 1) * s_dirPitch);
#if XDOS_LV_DIRECT == 2
			CleanAndInvalidateDataCacheRange ((u32) (uintptr) (s_dirPage[other] + top * s_dirPitch),
							  (u32) ((bot - top + 1) * s_dirPitch));
#endif
		}
		if (!s_dirMirror) s_dirDegrade = true;
	}
	if (s_dirPages == 3 && confirmed) {
		// 0110: LVGL draws the next frame into the page that is neither on screen nor
		// pending: point the other draw buffer at it. / 下一幀畫在第三頁。
		const int shown = s_dirPending >= 0 ? s_dirScanned : (int) page;
		const int busy = s_dirPending >= 0 ? s_dirPending : s_dirScanned;
		const int next = 3 - shown - busy;
		lv_draw_buf_t *other = pDisplay->buf_act == pDisplay->buf_1 ? pDisplay->buf_2 : pDisplay->buf_1;
		if (other && next >= 0 && next < 3 && next != shown && next != busy) {
			other->data = s_dirPage[next];
			other->unaligned_data = s_dirPage[next];
		}
		s_dirFrameDone = true;
	}
	s_dirPrev2Top = s_dirPrevTop; s_dirPrev2Bot = s_dirPrevBot;
	s_dirPrevTop = s_dirCurTop; s_dirPrevBot = s_dirCurBot;
	s_dirCurTop = s_dirCurBot = -1;
	s_dirReadyTick = CTimer::GetClockTicks ();
	lv_display_flush_ready (pDisplay);
	return true;
}
// ---- end 0091 ----
''' % (mode, fault, hvsprobe, pages, latch2)

sub('static volatile bool xdos_last_chunk = false;\n',
    'static volatile bool xdos_last_chunk = false;\n' + helper)
sub('\tlv_display_set_tile_cnt (display,',
    '\tif (m_pScreen && m_pDisplay->GetDepth () == 16)\n'
    '\t\tXdosDirectSetup (display, m_pScreen->GetFrameBuffer (), nWidth, nHeight,\n'
    '\t\t\t\t m_pBuffer1, m_pBuffer2, nBufSizePixels * sizeof (u16));\n'
    '\tlv_display_set_tile_cnt (display,')
sub('\tif (m_pScreen) InitPages(m_pScreen->GetFrameBuffer());',
    '\tif (m_pScreen && !xdos_lv_direct_active) InitPages(m_pScreen->GetFrameBuffer());')
sub('\tassert (pDisplay != 0);\n\t// LVGL\'s area is already dirty-clipped',
    '\tassert (pDisplay != 0);\n\tif (XdosDirectFlush (pDisplay, pArea, pBuffer)) return;\n'
    '\t// LVGL\'s area is already dirty-clipped')
sub('\t\tif (vc4_redraw_after_failure) {',
    '\t\tif (s_dirDegrade && xdos_lv_direct_active) {\t// 0103: back to the partial path\n'
    '\t\t\ts_dirDegrade = false;\n'
    '\t\t\t// 0104 (Codex review): only leave direct mode once page 0 is confirmed on screen\n'
    '\t\t\t// (offset accepted and a VSync seen). Otherwise stay in direct mode and keep both\n'
    '\t\t\t// pages equal every frame (mirror), so whichever page is scanned is right.\n'
    '\t\t\tbool home = false;\n'
    '\t\t\tfor (unsigned tries = 0; tries < 3 && !home; ++tries)\n'
    '\t\t\t\thome = s_dirFb->SetVirtualOffset (0, 0) && s_dirFb->WaitForVerticalSync ()\n'
    '#if XDOS_FLIPFAULT == 3\n'
    '\t\t\t\t\t&& false\n'
    '#endif\n'
    '\t\t\t\t\t;\n'
    '\t\t\tif (home) {\n'
    '\t\t\t\txdos_lv_direct_active = 0;\n'
    '\t\t\t\tlv_display_set_buffers (lv_display_get_default (), s_dirPartial1, s_dirPartial2,\n'
    '\t\t\t\t\t\t\ts_dirPartialBytes, LV_DISPLAY_RENDER_MODE_PARTIAL);\n'
    '\t\t\t\tCLogger::Get ()->Write ("LVDIRECT", LogWarning, "flip failed: partial path from now on");\n'
    '\t\t\t} else {\n'
    '\t\t\t\ts_dirMirror = true; xdos_lv_direct_mirror = 1;\n'
    '\t\t\t\tCLogger::Get ()->Write ("LVDIRECT", LogWarning, "display offset not confirmed: mirroring all pages");\n'
    '\t\t\t}\n'
    '\t\t\tlv_obj_invalidate (lv_screen_active ());\n'
    '\t\t}\n'
    '\t\tif (xdos_lv_direct_redraw) {\n\t\t\txdos_lv_direct_redraw = 0;\n\t\t\tlv_obj_invalidate(lv_screen_active());\n\t\t}\n\t\tif (vc4_redraw_after_failure) {')
sub('\t\t\t++xdos_p0_cpu_flushes;\n',
    '\t\t\t++xdos_p0_cpu_flushes;\n'
    '\t\t\t// 0092: the framebuffer is write-back cached; push the CPU rows out before DMA\n'
    '\t\t\t// (SetArea / MirrorRows) writes the same memory, or a later eviction overwrites it.\n'
    '\t\t\tCleanAndInvalidateDataCacheRange ((u32) fb->GetBuffer () + Area.y1 * fb->GetPitch (),\n'
    '\t\t\t\t(u32) ((Area.y2 - Area.y1 + 1) * fb->GetPitch ()));\n')
open(p, 'w').write(s)
print('lvgl direct mode %d applied' % mode)
