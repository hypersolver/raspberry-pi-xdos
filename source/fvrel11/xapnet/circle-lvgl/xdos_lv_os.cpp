// LV_OS_CUSTOM implementation for XDOS on Circle (bare metal, Pi 3, ARM32).
//
// * lv_thread_init() pins each LVGL software draw unit to its own core (1..3)
//   via CMultiCoreSupport. Those cores never run the Circle scheduler, take no
//   interrupts and only execute LVGL's render_thread_cb loop.
// * Waiting on core 0 Yields to other Circle tasks (USB, network, UART);
//   waiting on cores 1..3 uses WFE and is woken by SEV.
// * Mutexes are recursive spin locks keyed by core number. Only the main LVGL
//   task touches LVGL on core 0, so per-core ownership is sufficient.

#include <circle/multicore.h>
#include <circle/memory.h>
#include <circle/sched/scheduler.h>
#include <circle/sched/task.h>
#include <circle/sched/synchronizationevent.h>
#include <circle/timer.h>
#include <circle/logger.h>
#include <circle/synchronize.h>
#include <circle/bcm2835.h>
#include <stdint.h>
#include <lvgl/lvgl.h>
#include <fatfs/ff.h>
#include <string.h>
#include "lvgl/src/osal/lv_os_private.h"
#include "lvgl/src/draw/lv_image_decoder_private.h"   // size guard decoder (dsc->file)

#ifndef ARM_ALLOW_MULTI_CORE
#error "XDOS multicore LVGL needs ARM_ALLOW_MULTI_CORE"
#endif

extern "C" volatile unsigned xdos_wfi_microseconds;   // Circle scheduler WFI patch
extern "C" volatile unsigned xdos_prof_irq_us, xdos_prof_irq_n, xdos_prof_fiq_us, xdos_prof_fiq_n, xdos_prof_idle_int_us;

namespace {

struct WorkerSlot {
    void (*volatile callback)(void *);
    void *volatile userData;
    volatile bool started;      // core entered Run()
    // One-shot boot job (XDOS_TUNE_PARBOOT): runs before the LVGL draw loop
    // on this core. LVGL skips a draw unit until its thread has started.
    void (*volatile bootJob)(void *);
    void *volatile bootArg;
};

WorkerSlot slots[CORES];
unsigned nextCore = 1;

// Each secondary core is the sole writer of its own idle counter.
struct alignas(64) CoreIdleSample {
    unsigned sequence;
    unsigned total;
    unsigned start;
    unsigned sleeping;
};
CoreIdleSample coreIdle[CORES]{};

// 0141 hang monitor: core 3 checks the core 0 main-loop heartbeat whenever it wakes from
// WFE. If it stops for 3 s, core 3 prints what core 0 was doing (in IRQ/FIQ, current task,
// last IRQ, counters) straight to the mini UART once a second. The core 0 main loop feeds
// the hardware watchdog (kernel.cpp), so a hang of core 0 reboots the Pi about 15 s later.
// 當機偵測：core 0 主迴圈 3 秒沒動由 core 3 印狀態；看門狗約 15 秒後自動重開。
extern "C" {
extern volatile unsigned xdos_hb_main, xdos_in_irq, xdos_in_fiq, xdos_irq_last;
extern const char *volatile xdos_hb_where;
extern volatile unsigned xdos_prof_irq_n, xdos_prof_fiq_n;
}
#ifndef XDOS_HANGMON
#define XDOS_HANGMON 0   // test builds: XDOS_HANGMON=1 bash build-filesv2.sh
#endif
static void HangPut(const char *p)
{
    volatile unsigned *io = (volatile unsigned *)(ARM_IO_BASE + 0x215040);
    volatile unsigned *lsr = (volatile unsigned *)(ARM_IO_BASE + 0x215054);
    for (; *p; ++p) {
        unsigned guard = 0;
        while (!(*lsr & 0x20) && ++guard < 100000) {}
        *io = (unsigned char)*p;
    }
}
static void HangNum(unsigned v)
{
    char buf[12]; int i = 11; buf[i] = 0;
    do { buf[--i] = char('0' + v % 10); v /= 10; } while (v && i > 0);
    HangPut(buf + i);
}
static void HangCheck()
{
#if XDOS_HANGMON
    static unsigned lastHb, lastChange, firstReport;
    const unsigned now = CTimer::GetClockTicks();
    const unsigned hb = xdos_hb_main;
    if (!hb) return;   // the main loop has not started yet (boot)
    if (hb != lastHb || !lastChange) { lastHb = hb; lastChange = now; firstReport = 0; return; }
    if (now - lastChange < 3000000) return;
    static unsigned lastReport;
    if (firstReport && now - lastReport < 1000000) return;
    lastReport = now;
    if (!firstReport) firstReport = now;
    // No heap here: core 0 may be stuck holding the allocator lock.
    CTask *task = CScheduler::IsActive() ? CScheduler::Get()->GetCurrentTask() : nullptr;
    const char *where = xdos_hb_where;
    HangPut("\r\n[HANG] core0 stuck ms="); HangNum((now - lastChange) / 1000);
    HangPut(" where="); HangPut(where ? where : "-");
    HangPut(" task="); HangPut(task && task->GetName() ? task->GetName() : "?");
    HangPut(" in_irq="); HangNum(xdos_in_irq);
    HangPut(" in_fiq="); HangNum(xdos_in_fiq);
    HangPut(" last_irq="); HangNum(xdos_irq_last);
    HangPut(" irq_n="); HangNum(xdos_prof_irq_n);
    HangPut(" fiq_n="); HangNum(xdos_prof_fiq_n);
    HangPut("\r\n");
#endif
}

// One WFE wait, counted as idle time for the taskbar / System Status CPU load.
// 一次 WFE 等待，計入該核心閒置時間（CPU 使用率顯示用）。
static void IdleWfe(unsigned core)
{
    // Single writer per core: plain stores + DMB. No LDREX/STREX here: a
    // store-exclusive is itself a WFE wake-up event and would make WFE spin.
    auto &idle = coreIdle[core];
    volatile unsigned *seq = &idle.sequence;
    const unsigned s = *seq;
    *seq = s + 1;                                   // odd: update in progress
    DataMemBarrier();
    *(volatile unsigned *)&idle.start = CTimer::GetClockTicks();
    *(volatile unsigned *)&idle.sleeping = 1;
    DataMemBarrier();
    *seq = s + 2;                                   // even: consistent, sleeping
    DataSyncBarrier();
    asm volatile("wfe" ::: "memory");
    *seq = s + 3;
    if (core == 3) HangCheck();
    DataMemBarrier();
    *(volatile unsigned *)&idle.total += CTimer::GetClockTicks() - idle.start;
    *(volatile unsigned *)&idle.sleeping = 0;
    DataMemBarrier();
    *seq = s + 4;
    DataMemBarrier();
}

void WaitForCoreWork(unsigned core)
{
    IdleWfe(core);
}

class CXdosCores : public CMultiCoreSupport
{
public:
    CXdosCores() : CMultiCoreSupport(CMemorySystem::Get()) {}

    void Run(unsigned nCore) override
    {
        if (nCore == 0) return;
        slots[nCore].started = true;
        DataSyncBarrier();
        for (;;) {
            void (*job)(void *) = slots[nCore].bootJob;
            if (job) {
                DataMemBarrier();
                job(slots[nCore].bootArg);
                slots[nCore].bootJob = nullptr;
                DataSyncBarrier();
                asm volatile("sev");
                continue;
            }
            void (*callback)(void *) = slots[nCore].callback;
            if (callback) {
                DataMemBarrier();
                callback(slots[nCore].userData);  // LVGL render loop; returns on delete
                slots[nCore].callback = nullptr;
                DataSyncBarrier();
            }
            WaitForCoreWork(nCore);
        }
    }
};

CXdosCores *cores;

inline unsigned ThisCore() { return CMultiCoreSupport::ThisCore(); }

inline void Wake()
{
    DataSyncBarrier();
    asm volatile("sev");
}

// Wait for a condition: core 0 lets other Circle tasks run, cores 1..3 sleep
// in WFE until the next SEV.
// Mutex owner: the core for cores 1..3; on core 0 the current Circle task, so
// the main LVGL task and the core-0 draw task (4-core mode) are distinct.
int OwnerId()
{
    const unsigned core = ThisCore();
    if (core != 0) return (int)core;
    if (!CScheduler::IsActive()) return 0;
    return (int)(uintptr_t)CScheduler::Get()->GetCurrentTask();
}

#if LV_DRAW_SW_DRAW_UNIT_CNT >= 4
// 4-core mode: the 4th LVGL draw unit is a Circle task on core 0. It renders
// while the main LVGL task waits (Yield) and keeps LVGL alive when apps have
// borrowed all of cores 1..3. It waits on a Circle event, never with WFE, so
// it does not stall the other core-0 tasks.
class CXdosCore0DrawTask : public CTask
{
public:
    CXdosCore0DrawTask(void (*callback)(void *), void *arg)
        : CTask(TASK_STACK_SIZE), callback_(callback), arg_(arg) {}
    void Run() override { callback_(arg_); }
private:
    void (*callback_)(void *);
    void *arg_;
};
CXdosCore0DrawTask *core0DrawTask;
CSynchronizationEvent core0DrawEvent;
lv_thread_sync_t *volatile core0DrawSync;
#endif

// C15-7: file requests from LVGL draw units (cores 1..3). LVGL 9 decodes images
// inside the draw units, but FatFs may only run on core 0. A draw unit posts the
// request here and sleeps; core 0 runs it while it waits for the draw units
// (WaitUntil) or from xdos_core0_service(). Only the file callbacks below are
// posted, never LVGL calls, so running them in the middle of a refresh is safe.
struct FsCall {
    void (*volatile fn)(void *);
    void *volatile arg;
    volatile int pending;
};
FsCall fsCall[CORES];

void ServiceFsCalls()
{
    for (unsigned core = 1; core < CORES; ++core) {
        FsCall &c = fsCall[core];
        if (!c.pending) continue;
        DataMemBarrier();
        if (c.fn) c.fn(c.arg);
        c.fn = nullptr;
        DataMemBarrier();
        c.pending = 0;
        Wake();
    }
}

template <typename Ready>
void WaitUntil(Ready ready)
{
    const bool main = ThisCore() == 0;
    while (!ready()) {
        if (main) {
            ServiceFsCalls();   // C15-7: a draw unit may be waiting for a file read
            if (ready()) break;
            // Let other Circle tasks run, then sleep until a draw unit SEVs.
            if (CScheduler::IsActive()) CScheduler::Get()->Yield();
            if (ready()) break;
            const unsigned start = CTimer::GetClockTicks();
            const unsigned i0 = xdos_prof_irq_us + xdos_prof_fiq_us;
            asm volatile("wfe");
            xdos_wfi_microseconds += CTimer::GetClockTicks() - start;
            xdos_prof_idle_int_us += xdos_prof_irq_us + xdos_prof_fiq_us - i0;
        } else {
            WaitForCoreWork(ThisCore());
        }
    }
    DataMemBarrier();
}

bool StartCores()
{
    if (cores) return true;
    cores = new CXdosCores;
    if (!cores || !cores->Initialize()) {
        CLogger::Get()->Write("CORES", LogError, "secondary cores failed to start");
        return false;
    }
    CLogger::Get()->Write("CORES", LogNotice, "LVGL draw units on cores 1..%u",
                          (unsigned)LV_DRAW_SW_DRAW_UNIT_CNT);
    return true;
}

// ---- Core lending (C2 step 3-5) ------------------------------------------
// A V2 app may borrow a draw-unit core (2 or 3; core 1 always stays with LVGL
// so rendering can never stall). LVGL's dispatcher skips a lent unit
// (lv_draw_sw.c patch: xdos_draw_unit_lent), and the unit's render thread runs
// the job from lv_thread_sync_wait, i.e. only at its idle point.
struct LendState {
    volatile int lent;                     // set/cleared by core 0
    int32_t (*volatile job)(void *);       // pending job, taken by the lent core
    void *volatile arg;
    volatile int running;
    volatile int done;
    volatile int32_t result;
    volatile int stop;                     // cooperative stop request
    const void *volatile owner;            // caller of xdos_core_lend*(): app code address
};
LendState lend[CORES];

// Requests from cores 1..3 executed on core 0 (LVGL, FatFs, network).
struct Call0 {
    void (*volatile fn)(void *);
    void *volatile arg;
    volatile int pending;
};
Call0 call0[CORES];

#if LV_DRAW_SW_DRAW_UNIT_CNT >= 4
constexpr unsigned kFirstLendable = 1;   // core 0 draw task keeps LVGL alive
#else
constexpr unsigned kFirstLendable = 2;   // core 1 always stays with LVGL
#endif

void RunLentJob(unsigned me)
{
    LendState &l = lend[me];
    int32_t (*job)(void *) = l.job;
    if (!l.lent || !job) return;
    DataMemBarrier();
    l.running = 1;
    l.job = nullptr;
    // App code was copied on core 0: drop this core's stale I-cache/predictor.
    asm volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0) : "memory");   // ICIALLU
    asm volatile("mcr p15, 0, %0, c7, c5, 6" :: "r"(0) : "memory");   // BPIALL
    asm volatile("dsb\n\tisb" ::: "memory");
    const int32_t r = job(l.arg);
    l.result = r;
    DataMemBarrier();
    l.running = 0;
    l.done = 1;
    Wake();
}

} // namespace

extern "C" {

int xdos_this_core(void)
{
    return (int)ThisCore();
}

int xdos_draw_unit_lent(int unit)
{
    const int core = unit + 1;   // unit 3 (4-core mode) is the core-0 task: never lent
    return core > 0 && core < (int)CORES ? lend[core].lent : 0;
}

// Lending policy (R16-B): core 0 sets how many cores may be lent at once. XDOS uses
// 3 (all of cores 1..3) when no full-screen app is running and 2 while one is, so a
// draw core stays with LVGL. Lowering the limit never takes a running job away: the
// first core returned afterwards simply is not lent again while over the limit.
static volatile unsigned s_lendLimit = CORES - 1;

unsigned xdos_core_lent_count(void)
{
    unsigned n = 0;
    for (unsigned core = 1; core < CORES; ++core) n += lend[core].lent ? 1 : 0;
    return n;
}

void xdos_core_set_lend_limit(unsigned limit)
{
    s_lendLimit = limit < CORES - 1 ? limit : CORES - 1;
}

unsigned xdos_core_lend_limit(void)
{
    return s_lendLimit;
}

// Time base for app code on any core (system timer, microseconds, wraps after ~71 min).
uint32_t xdos_core_time_us(void)
{
    return CTimer::GetClockTicks();
}

// Sleep on a lent core without the Circle scheduler (it only runs on core 0): WFE with
// this core's generic-timer event stream on (~0.43 ms wake granularity), and SEV from
// xdos_core_request_stop() ends the wait at once.
// Returns 0 after the full time, 1 when a stop was requested, -1 on core 0 (use the
// scheduler there, e.g. MsSleep).
int xdos_core_sleep_us(uint32_t us)
{
    const unsigned me = ThisCore();
    if (me == 0 || me >= CORES) return -1;
    unsigned saved;
    asm volatile("mrc p15, 0, %0, c14, c1, 0" : "=r"(saved));          // CNTKCTL
    const unsigned stream = (saved & ~0xF8U) | (12U << 4) | (1U << 2);  // EVNTI=12, EVNTEN
    asm volatile("mcr p15, 0, %0, c14, c1, 0\n\tisb" :: "r"(stream) : "memory");
    const unsigned start = CTimer::GetClockTicks();
    int r = 0;
    while ((unsigned)(CTimer::GetClockTicks() - start) < us) {
        if (lend[me].stop) { r = 1; break; }
        IdleWfe(me);   // 0177: a lent core's sleep counts as idle (was shown as 100 %)
    }
    asm volatile("mcr p15, 0, %0, c14, c1, 0\n\tisb" :: "r"(saved) : "memory");
    return r;
}

static int LendFrom(unsigned core, int32_t (*job)(void *), void *arg, const void *owner);

// Return address of the app that borrowed `core` (map it to a slot with
// xdos_v2_slot_of), or 0 when the core is not lent.
const void *xdos_core_lend_owner(unsigned core)
{
    return core < CORES && lend[core].lent ? lend[core].owner : nullptr;
}

int xdos_core_lend(unsigned core, int32_t (*job)(void *), void *arg)
{
    return LendFrom(core, job, arg, __builtin_return_address(0));
}

static int LendFrom(unsigned core, int32_t (*job)(void *), void *arg, const void *owner)
{
    if (ThisCore() != 0 || !job || core < kFirstLendable || core >= CORES ||
        core > (unsigned)LV_DRAW_SW_DRAW_UNIT_CNT || !cores || lend[core].lent) return 0;
    if (xdos_core_lent_count() >= s_lendLimit) return 0;   // keep a draw core (R16-B)
#if LV_DRAW_SW_DRAW_UNIT_CNT >= 4
    if (!core0DrawTask) return 0;            // never lend away the last renderer
#endif
    LendState &l = lend[core];
    l.done = 0;
    l.running = 0;
    l.stop = 0;
    l.result = 0;
    l.arg = arg;
    l.owner = owner;
    DataMemBarrier();
    l.lent = 1;               // dispatcher stops handing tasks to this unit
    DataMemBarrier();
    l.job = job;
    Wake();
    return 1;
}

int xdos_core_lend_any(int32_t (*job)(void *), void *arg)
{
    const void *owner = __builtin_return_address(0);
    for (unsigned core = CORES - 1; core >= kFirstLendable; --core)
        if (LendFrom(core, job, arg, owner)) return (int)core;
    return -1;
}

int xdos_core_job_state(unsigned core, int32_t *result)
{
    if (core >= CORES) return -1;
    const LendState &l = lend[core];
    if (!l.lent) return -2;                         // not lent
    if (l.job || l.running || !l.done) return 1;    // pending or running
    DataMemBarrier();
    if (result) *result = l.result;
    return 0;                                       // finished
}

void xdos_core_request_stop(unsigned core)
{
    if (core < CORES) {
        lend[core].stop = 1;
        Wake();
    }
}

int xdos_core_stop_requested(void)
{
    return lend[ThisCore()].stop;
}

int xdos_core_reclaim(unsigned core)
{
    if (ThisCore() != 0 || core >= CORES || !lend[core].lent) return 0;
    LendState &l = lend[core];
    if (l.job || l.running || !l.done) return 0;    // still busy
    DataMemBarrier();
    l.lent = 0;
    l.done = 0;
    DataSyncBarrier();
    lv_draw_dispatch_request();                     // let LVGL use the unit again
    return 1;
}

int xdos_call_core0(void (*fn)(void *), void *arg)
{
    if (!fn) return 0;
    const unsigned me = ThisCore();
    if (me == 0) {
        fn(arg);
        return 1;
    }
    Call0 &c = call0[me];
    c.arg = arg;
    DataMemBarrier();
    c.fn = fn;
    c.pending = 1;
    Wake();
    while (c.pending) WaitForCoreWork(me);
    DataMemBarrier();
    return 1;
}

// Core 0 main loop: run requests posted by lent cores (outside LVGL refresh).
void xdos_core0_service(void)
{
    if (ThisCore() != 0) return;
    ServiceFsCalls();
    for (unsigned core = 1; core < CORES; ++core) {
        Call0 &c = call0[core];
        if (!c.pending) continue;
        DataMemBarrier();
        void (*fn)(void *) = c.fn;
        if (fn) fn(c.arg);
        c.fn = nullptr;
        DataMemBarrier();
        c.pending = 0;
        Wake();
    }
}

// Run fn(arg) once on core 1..3 before that core enters its LVGL draw loop.
// Must be called on core 0 before lv_init() hands the core to LVGL. The job
// runs with IRQs routed to core 0 and must not use the Circle scheduler.
// Returns 0 when the core is unavailable; the caller then runs fn itself.
int xdos_core_boot_job(unsigned core, void (*fn)(void *), void *arg)
{
    if (core == 0 || core >= CORES || !fn || !StartCores()) return 0;
    if (slots[core].callback || slots[core].bootJob) return 0;
    slots[core].bootArg = arg;
    DataMemBarrier();
    slots[core].bootJob = fn;
    Wake();
    return 1;
}

lv_result_t lv_thread_init(lv_thread_t *thread, const char *const, lv_thread_prio_t,
                           void (*callback)(void *), size_t, void *user_data)
{
    if (!StartCores()) return LV_RESULT_INVALID;
#if LV_DRAW_SW_DRAW_UNIT_CNT >= 4
    if (nextCore >= CORES && !core0DrawTask && CScheduler::IsActive()) {
        thread->core = 0;
        core0DrawTask = new CXdosCore0DrawTask(callback, user_data);
        return core0DrawTask ? LV_RESULT_OK : LV_RESULT_INVALID;
    }
#endif
    if (nextCore >= CORES) return LV_RESULT_INVALID;
    const unsigned core = nextCore++;
    thread->core = (int)core;
    slots[core].userData = user_data;
    DataMemBarrier();
    slots[core].callback = callback;
    Wake();
    return LV_RESULT_OK;
}

lv_result_t lv_thread_delete(lv_thread_t *)
{
    // LVGL signals exit_status first; the core returns to its WFE loop.
    return LV_RESULT_OK;
}

lv_result_t lv_mutex_init(lv_mutex_t *mutex)
{
    mutex->owner = -1;
    mutex->depth = 0;
    DataMemBarrier();
    return LV_RESULT_OK;
}

lv_result_t lv_mutex_lock(lv_mutex_t *mutex)
{
    const int me = OwnerId();
    if (mutex->owner == me) {
        ++mutex->depth;
        return LV_RESULT_OK;
    }
    WaitUntil([mutex, me] { return __sync_bool_compare_and_swap(&mutex->owner, -1, me); });
    mutex->depth = 1;
    return LV_RESULT_OK;
}

lv_result_t lv_mutex_lock_isr(lv_mutex_t *mutex)
{
    const int me = OwnerId();
    if (mutex->owner == me) {
        ++mutex->depth;
        return LV_RESULT_OK;
    }
    if (!__sync_bool_compare_and_swap(&mutex->owner, -1, me)) return LV_RESULT_INVALID;
    DataMemBarrier();
    mutex->depth = 1;
    return LV_RESULT_OK;
}

lv_result_t lv_mutex_unlock(lv_mutex_t *mutex)
{
    if (mutex->owner != OwnerId() || mutex->depth == 0) return LV_RESULT_INVALID;
    if (--mutex->depth == 0) {
        DataMemBarrier();
        mutex->owner = -1;
        Wake();
    }
    return LV_RESULT_OK;
}

lv_result_t lv_mutex_delete(lv_mutex_t *mutex)
{
    mutex->owner = -1;
    mutex->depth = 0;
    return LV_RESULT_OK;
}

lv_result_t lv_thread_sync_init(lv_thread_sync_t *sync)
{
    sync->signaled = 0;
    DataMemBarrier();
    return LV_RESULT_OK;
}

lv_result_t lv_thread_sync_wait(lv_thread_sync_t *sync)
{
    const unsigned me = ThisCore();
#if LV_DRAW_SW_DRAW_UNIT_CNT >= 4
    if (me == 0 && core0DrawTask && CScheduler::Get()->GetCurrentTask() == core0DrawTask) {
        core0DrawSync = sync;
        while (!__sync_bool_compare_and_swap(&sync->signaled, 1, 0)) {
            core0DrawEvent.Clear();
            if (__sync_bool_compare_and_swap(&sync->signaled, 1, 0)) break;
            core0DrawEvent.Wait();
        }
        DataMemBarrier();
        return LV_RESULT_OK;
    }
#endif
    if (me == 0) {
        WaitUntil([sync] { return __sync_bool_compare_and_swap(&sync->signaled, 1, 0); });
        return LV_RESULT_OK;
    }
    // Draw-unit idle point: a lent core runs its borrowed job here.
    for (;;) {
        if (__sync_bool_compare_and_swap(&sync->signaled, 1, 0)) break;
        RunLentJob(me);
        if (__sync_bool_compare_and_swap(&sync->signaled, 1, 0)) break;
        WaitForCoreWork(me);
    }
    DataMemBarrier();
    return LV_RESULT_OK;
}

lv_result_t lv_thread_sync_signal(lv_thread_sync_t *sync)
{
    DataMemBarrier();
    sync->signaled = 1;
    Wake();
#if LV_DRAW_SW_DRAW_UNIT_CNT >= 4
    // Only core 0 (the dispatcher) signals the core-0 draw unit.
    if (sync == core0DrawSync && ThisCore() == 0) core0DrawEvent.Set();
#endif
    return LV_RESULT_OK;
}

lv_result_t lv_thread_sync_signal_isr(lv_thread_sync_t *sync)
{
    return lv_thread_sync_signal(sync);
}

lv_result_t lv_thread_sync_delete(lv_thread_sync_t *sync)
{
    sync->signaled = 0;
    return LV_RESULT_OK;
}

void lv_sleep_ms(uint32_t ms)
{
    if (ThisCore() == 0) {
        if (CScheduler::IsActive()) CScheduler::Get()->MsSleep(ms);
        else CTimer::SimpleMsDelay(ms);
        return;
    }
    // C15-4: cores 1..3 sleep in WFE (generic-timer event stream) instead of busy-waiting.
    xdos_core_sleep_us(ms * 1000U);
}

uint32_t lv_os_get_idle_percent(void)
{
    return lv_timer_get_idle();
}

uint32_t lv_os_get_proc_idle_percent(void)
{
    return lv_timer_get_idle();
}

} // extern "C"

// 0140: cumulative WFE wait of a secondary core in microseconds (UART [CORES] line);
// separate from xdos_secondary_load(), whose deltas belong to the taskbar.
extern "C" unsigned xdos_secondary_idle_total(unsigned core)
{
    if (!core || core>=CORES) return 0;
    const auto &idle=coreIdle[core];
    unsigned before, after, total;
    do {
        before=__atomic_load_n(&idle.sequence,__ATOMIC_ACQUIRE);
        if (before&1u) { after=before+1; continue; }
        total=__atomic_load_n(&idle.total,__ATOMIC_RELAXED);
        if (__atomic_load_n(&idle.sleeping,__ATOMIC_RELAXED))
            total+=CTimer::GetClockTicks()-__atomic_load_n(&idle.start,__ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        after=__atomic_load_n(&idle.sequence,__ATOMIC_RELAXED);
    } while (before!=after);
    return total;
}

extern "C" unsigned xdos_secondary_load(unsigned core)
{
    static unsigned lastTime[CORES]{};
    static unsigned lastIdle[CORES]{};
    if (!core || core>=CORES) return 0;
    const auto &idle=coreIdle[core];
    unsigned before, after, now, total;
    do {
        before=__atomic_load_n(&idle.sequence,__ATOMIC_ACQUIRE);
        if (before&1u) { after=before+1; continue; }
        total=__atomic_load_n(&idle.total,__ATOMIC_RELAXED);
        const bool sleeping=__atomic_load_n(&idle.sleeping,__ATOMIC_RELAXED);
        const unsigned start=__atomic_load_n(&idle.start,__ATOMIC_RELAXED);
        now=CTimer::GetClockTicks();
        if (sleeping) total+=now-start;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        after=__atomic_load_n(&idle.sequence,__ATOMIC_RELAXED);
    } while (before!=after);
    const unsigned elapsed=now-lastTime[core];
    const unsigned waiting=total-lastIdle[core];
    const bool initialized=lastTime[core]!=0;
    lastTime[core]=now;
    lastIdle[core]=total;
    if (!initialized || !elapsed || waiting>=elapsed) return 0;
    return unsigned((static_cast<uint64_t>(elapsed-waiting)*100)/elapsed);
}


// ---- C15-7/8: LVGL file system "S:" on the SD card, images and TC font --------
namespace {

void FsRun(void (*fn)(void *), void *arg)
{
    const unsigned me = ThisCore();
    if (me == 0) { fn(arg); return; }
    FsCall &c = fsCall[me];
    c.arg = arg;
    DataMemBarrier();
    c.fn = fn;
    c.pending = 1;
    Wake();
    while (c.pending) WaitForCoreWork(me);
    DataMemBarrier();
}

struct FsOp {
    FIL *file;
    const char *path;
    unsigned mode;
    void *buf;
    uint32_t count;
    uint32_t done;
    uint32_t pos;
    int whence;
    FRESULT res;
};

void OpOpen(void *p)
{
    FsOp &o = *static_cast<FsOp *>(p);
    char full[256];
    if (strlen(o.path) + 4 > sizeof full) { o.res = FR_INVALID_NAME; return; }
    strcpy(full, "SD:");
    strcat(full, o.path[0] == '/' ? o.path : "/");
    if (o.path[0] != '/') strcat(full, o.path);
    o.file = new FIL;
    if (!o.file) { o.res = FR_NOT_ENOUGH_CORE; return; }
    BYTE mode = 0;
    if (o.mode & LV_FS_MODE_RD) mode |= FA_READ;
    if (o.mode & LV_FS_MODE_WR) mode |= FA_WRITE | FA_OPEN_ALWAYS;
    o.res = f_open(o.file, full, mode);
    if (o.res != FR_OK) { delete o.file; o.file = nullptr; }
}
void OpClose(void *p) { FsOp &o = *static_cast<FsOp *>(p); o.res = f_close(o.file); delete o.file; }
void OpRead(void *p)
{
    FsOp &o = *static_cast<FsOp *>(p);
    UINT n = 0; o.res = f_read(o.file, o.buf, o.count, &n); o.done = n;
}
void OpWrite(void *p)
{
    FsOp &o = *static_cast<FsOp *>(p);
    UINT n = 0; o.res = f_write(o.file, o.buf, o.count, &n); o.done = n;
}
void OpSeek(void *p)
{
    FsOp &o = *static_cast<FsOp *>(p);
    FSIZE_t target = o.pos;
    if (o.whence == LV_FS_SEEK_CUR) target = f_tell(o.file) + (int32_t)o.pos;
    else if (o.whence == LV_FS_SEEK_END) target = f_size(o.file) + (int32_t)o.pos;
    o.res = f_lseek(o.file, target);
}
void OpTell(void *p) { FsOp &o = *static_cast<FsOp *>(p); o.done = (uint32_t)f_tell(o.file); o.res = FR_OK; }

lv_fs_res_t ToLv(FRESULT r)
{
    switch (r) {
    case FR_OK: return LV_FS_RES_OK;
    case FR_NO_FILE: case FR_NO_PATH: return LV_FS_RES_NOT_EX;
    case FR_DENIED: case FR_WRITE_PROTECTED: return LV_FS_RES_DENIED;
    case FR_NOT_ENOUGH_CORE: return LV_FS_RES_OUT_OF_MEM;
    case FR_TIMEOUT: return LV_FS_RES_TOUT;
    case FR_INVALID_NAME: case FR_INVALID_PARAMETER: return LV_FS_RES_INV_PARAM;
    default: return LV_FS_RES_HW_ERR;
    }
}

void *DrvOpen(lv_fs_drv_t *, const char *path, lv_fs_mode_t mode)
{
    FsOp o{}; o.path = path; o.mode = mode;
    FsRun(OpOpen, &o);
    return o.res == FR_OK ? o.file : nullptr;
}
lv_fs_res_t DrvClose(lv_fs_drv_t *, void *f) { FsOp o{}; o.file = (FIL *)f; FsRun(OpClose, &o); return ToLv(o.res); }
lv_fs_res_t DrvRead(lv_fs_drv_t *, void *f, void *buf, uint32_t btr, uint32_t *br)
{
    FsOp o{}; o.file = (FIL *)f; o.buf = buf; o.count = btr;
    FsRun(OpRead, &o); if (br) *br = o.done; return ToLv(o.res);
}
lv_fs_res_t DrvWrite(lv_fs_drv_t *, void *f, const void *buf, uint32_t btw, uint32_t *bw)
{
    FsOp o{}; o.file = (FIL *)f; o.buf = const_cast<void *>(buf); o.count = btw;
    FsRun(OpWrite, &o); if (bw) *bw = o.done; return ToLv(o.res);
}
lv_fs_res_t DrvSeek(lv_fs_drv_t *, void *f, uint32_t pos, lv_fs_whence_t whence)
{
    FsOp o{}; o.file = (FIL *)f; o.pos = pos; o.whence = whence;
    FsRun(OpSeek, &o); return ToLv(o.res);
}
lv_fs_res_t DrvTell(lv_fs_drv_t *, void *f, uint32_t *pos)
{
    FsOp o{}; o.file = (FIL *)f; FsRun(OpTell, &o); if (pos) *pos = o.done; return ToLv(o.res);
}

lv_fs_drv_t sdDriver;
lv_font_t *tcFont[2];          // 16 px, 20 px (loaded on first use)
bool tcTried[2];

} // namespace

// Image size guard (user 2026-11-24 "錯誤處理"): checked first for every S: image. It reads
// the PNG / BMP / JPEG header and claims only images whose decoded ARGB8888 size would be
// above 16 MB (e.g. 4096x4096); its open then fails, so no other decoder tries to allocate
// that much. Smaller images fall through to the normal LVGL decoders.
namespace {
constexpr uint64_t MaxDecodedBytes = 16ull * 1024 * 1024;
unsigned Be16(const uint8_t *p) { return unsigned(p[0]) << 8 | p[1]; }
unsigned Be32(const uint8_t *p) { return Be16(p) << 16 | Be16(p + 2); }
unsigned Le32(const uint8_t *p) { return unsigned(p[0]) | unsigned(p[1]) << 8 | unsigned(p[2]) << 16 | unsigned(p[3]) << 24; }

bool ImageSize(lv_fs_file_t *f, unsigned &w, unsigned &h)
{
    uint8_t b[32];
    uint32_t got = 0;
    if (lv_fs_read(f, b, sizeof b, &got) != LV_FS_RES_OK || got < 26) return false;
    if (b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G') { w = Be32(b + 16); h = Be32(b + 20); return true; }
    if (b[0] == 'B' && b[1] == 'M') {
        w = Le32(b + 18);
        const int32_t sh = int32_t(Le32(b + 22));
        h = unsigned(sh < 0 ? -sh : sh);
        return true;
    }
    if (b[0] == 0xFF && b[1] == 0xD8) {   // JPEG: walk the markers to SOF0/SOF2
        uint32_t pos = 2;
        for (int i = 0; i < 64; ++i) {
            uint8_t m[9];
            if (lv_fs_seek(f, pos, LV_FS_SEEK_SET) != LV_FS_RES_OK ||
                lv_fs_read(f, m, sizeof m, &got) != LV_FS_RES_OK || got < 9 || m[0] != 0xFF) return false;
            if (m[1] == 0xC0 || m[1] == 0xC1 || m[1] == 0xC2) { h = Be16(m + 5); w = Be16(m + 7); return true; }
            pos += 2 + Be16(m + 2);
        }
    }
    return false;
}

lv_result_t GuardInfo(lv_image_decoder_t *, lv_image_decoder_dsc_t *dsc, lv_image_header_t *header)
{
    if (dsc->src_type != LV_IMAGE_SRC_FILE) return LV_RESULT_INVALID;
    unsigned w = 0, h = 0;
    if (!ImageSize(&dsc->file, w, h)) return LV_RESULT_INVALID;
    if (uint64_t(w) * h * 4 <= MaxDecodedBytes && w <= 8192 && h <= 8192) return LV_RESULT_INVALID;
    header->w = 0;   // 0x0: lv_image skips drawing, so the refused open is never retried
    header->h = 0;
    header->cf = LV_COLOR_FORMAT_ARGB8888;
    CLogger::Get()->Write("LVGL", LogWarning, "image %s is %ux%u: too large to decode (limit 16 MB), not shown",
                          static_cast<const char *>(dsc->src), w, h);
    return LV_RESULT_OK;
}

lv_result_t GuardOpen(lv_image_decoder_t *, lv_image_decoder_dsc_t *) { return LV_RESULT_INVALID; }
}

extern "C" void xdos_lv_fs_init(void)
{
    static bool done;
    if (done) return;
    done = true;
    lv_fs_drv_init(&sdDriver);
    sdDriver.letter = 'S';
    sdDriver.cache_size = 4096;           // fewer cross-core requests for small reads
    sdDriver.open_cb = DrvOpen;
    sdDriver.close_cb = DrvClose;
    sdDriver.read_cb = DrvRead;
    sdDriver.write_cb = DrvWrite;
    sdDriver.seek_cb = DrvSeek;
    sdDriver.tell_cb = DrvTell;
    lv_fs_drv_register(&sdDriver);
    if (lv_image_decoder_t *guard = lv_image_decoder_create()) {   // first in the decoder list
        lv_image_decoder_set_info_cb(guard, GuardInfo);
        lv_image_decoder_set_open_cb(guard, GuardOpen);
    }
    CLogger::Get()->Write("LVGL", LogNotice, "S: = SD card (PNG, BMP, JPG; TC font in SD:/XDOS/FONTS)");
}

// Traditional Chinese font from SD:/XDOS/FONTS/XDOS-TC16.bin / XDOS-TC20.bin
// (Noto Sans TC subset, SIL OFL 1.1, see OFL.txt there). Core 0 only. Falls back
// to Montserrat of the same size when the file is missing; Montserrat is also the
// glyph fallback for LVGL symbols.
extern "C" const lv_font_t *xdos_lv_font_tc(int px)
{
    const int i = px >= 18 ? 1 : 0;
    const lv_font_t *latin = i ? &lv_font_montserrat_20 : &lv_font_montserrat_16;
    if (ThisCore() != 0) return tcFont[i] ? tcFont[i] : latin;
    if (!tcTried[i]) {
        tcTried[i] = true;
        xdos_lv_fs_init();
        // SD:/XDOS/FONTS is the installed place; INBOX is where UART/LAN uploads land.
        // 0146 boot speed: the font loader reads ~1 MB in small pieces; with the normal
        // 4 KB cache that is ~540 SD reads (387 ms for XDOS-TC20.bin). A 32 KB cache only
        // while the font loads cuts the SD calls 8x. Safe: core 0, no other S: read runs
        // in between (lv_fs uses drv->cache_size at read time, so restore it right after).
        // 開機加速：載入字型時暫時把 SD 讀取快取加大到 32 KB。
        sdDriver.cache_size = 32768;
        tcFont[i] = lv_binfont_create(i ? "S:/XDOS/FONTS/XDOS-TC20.bin" : "S:/XDOS/FONTS/XDOS-TC16.bin");
        if (!tcFont[i])
            tcFont[i] = lv_binfont_create(i ? "S:/XDOS/INBOX/XDOS-TC20.bin" : "S:/XDOS/INBOX/XDOS-TC16.bin");
        sdDriver.cache_size = 4096;
        if (tcFont[i]) tcFont[i]->fallback = latin;
        CLogger::Get()->Write("LVGL", tcFont[i] ? LogNotice : LogWarning, "TC font %u px %s",
                              i ? 20U : 16U, tcFont[i] ? "loaded" : "missing (using Montserrat)");
    }
    return tcFont[i] ? tcFont[i] : latin;
}

// C15-7/8 test (UART "@XDOS LVSHOW S:/path"): top-layer panel with the image and a
// Traditional Chinese label, removed after 8 s. Core 0, outside lv_timer_handler.
static void ShowcaseClose(lv_timer_t *t)
{
    lv_obj_delete(static_cast<lv_obj_t *>(lv_timer_get_user_data(t)));
    lv_timer_delete(t);
}

extern "C" int xdos_lv_showcase(const char *path, char *report, unsigned size)
{
    if (!report || size < 32) return 0;
    if (ThisCore() != 0 || !path || !*path) { lv_snprintf(report, size, "LVSHOW: usage LVSHOW S:/XDOS/x.png"); return 0; }
    xdos_lv_fs_init();
    lv_image_header_t header;
    const lv_result_t info = lv_image_decoder_get_info(path, &header);
    const lv_font_t *font = xdos_lv_font_tc(20);
    const bool tc = font != &lv_font_montserrat_20;
    lv_obj_t *panel = lv_obj_create(lv_layer_top());
    lv_obj_set_size(panel, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_center(panel);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(panel, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *label = lv_label_create(panel);
    lv_obj_set_style_text_font(label, font, 0);
    lv_label_set_text(label, "XDOS 繁體中文字型測試：從 SD 卡載入圖片");
    if (info == LV_RESULT_OK) {
        lv_obj_t *img = lv_image_create(panel);
        lv_image_set_src(img, path);
    }
    lv_timer_create(ShowcaseClose, 8000, panel);
    // 0064: the size guard claims oversized images with a 0x0 header: say so.
    const bool tooLarge = info == LV_RESULT_OK && (!header.w || !header.h);
    lv_snprintf(report, size, "LVSHOW %s: image %s %ux%u cf=%u, TC font %s", path,
                tooLarge ? "too large (not decoded)" : info == LV_RESULT_OK ? "ok" : "not found/unsupported",
                info == LV_RESULT_OK ? (unsigned)header.w : 0U, info == LV_RESULT_OK ? (unsigned)header.h : 0U,
                info == LV_RESULT_OK ? (unsigned)header.cf : 0U, tc ? "loaded" : "missing");
    return info == LV_RESULT_OK && !tooLarge && tc;
}

// 0108 tearing test (UART "@XDOS FLASH n"): a full-screen top-layer object that turns
// black/white after every display refresh (LV_EVENT_REFR_READY) for n seconds (1..30).
// A frame shown whole is one colour; a torn frame shows both. Measured on the HDMI
// capture (tools/mc4/flash_probe.py). Core 0. / 撕裂測試：每次重繪後黑白交替。
namespace {
lv_obj_t *flashObj;
lv_timer_t *flashTimer;
uint32_t flashEnd;
unsigned flashFlips;
void FlashRefrReady(lv_event_t *)
{
    if (!flashObj) return;
    ++flashFlips;
    lv_obj_set_style_bg_color(flashObj, (flashFlips & 1) ? lv_color_white() : lv_color_black(), 0);
}
void FlashEnd(lv_timer_t *)
{
    if (!flashObj || lv_tick_elaps(flashEnd) > 0x7FFFFFFF) return;
    lv_display_remove_event_cb_with_user_data(lv_display_get_default(), FlashRefrReady, nullptr);
    lv_obj_delete(flashObj); flashObj = nullptr;
    lv_timer_delete(flashTimer); flashTimer = nullptr;
    CLogger::Get()->Write("LVGL", LogNotice, "FLASH done: %u colour changes", flashFlips);
}
}
extern "C" int xdos_lv_flash(unsigned seconds, char *report, unsigned size)
{
    if (ThisCore() != 0 || !report || size < 32 || seconds < 1 || seconds > 30 || flashObj) {
        if (report && size >= 32) lv_snprintf(report, size, "FLASH: usage FLASH 1..30 (not while running)");
        return 0;
    }
    flashObj = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(flashObj);
    lv_obj_set_size(flashObj, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(flashObj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(flashObj, lv_color_black(), 0);
    flashFlips = 0;
    flashEnd = lv_tick_get() + seconds * 1000U;
    lv_display_add_event_cb(lv_display_get_default(), FlashRefrReady, LV_EVENT_REFR_READY, nullptr);
    flashTimer = lv_timer_create(FlashEnd, 100, nullptr);
    lv_snprintf(report, size, "FLASH %u s: colour changes after every refresh", seconds);
    return 1;
}

extern "C" bool xdos_files_wheel(int x, int y, int delta) __attribute__((weak));

// UART test pointer (user 2026-11-23: "@XDOS MOUSE x y CLICK|DOWN|UP|MOVE"). A second
// LVGL pointer input device; a CLICK is reported pressed for two reads, then released,
// so it is never lost between reads. Core 0 only.
namespace {
lv_indev_t *uartPointer;
int upX, upY;
bool upDown;
int upClickReads;
int upWheel;
void UartPointerRead(lv_indev_t *, lv_indev_data_t *data)
{
    data->point.x = upX;
    data->point.y = upY;
    data->enc_diff = upWheel; upWheel = 0;
    if (data->enc_diff && xdos_files_wheel && xdos_files_wheel(upX, upY, data->enc_diff))
        data->enc_diff = 0;
    if (upClickReads > 0) { --upClickReads; data->state = LV_INDEV_STATE_PRESSED; }
    else data->state = upDown ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
}
extern "C" int xdos_uart_mouse(int x, int y, int action)   // 0 move, 1 down, 2 up, 3 click
{
    if (ThisCore() != 0) return 0;
    if (!uartPointer) {
        uartPointer = lv_indev_create();
        if (!uartPointer) return 0;
        lv_indev_set_type(uartPointer, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(uartPointer, UartPointerRead);
    }
    upX = x; upY = y;
    if (action == 1) upDown = true;
    else if (action == 2) upDown = false;
    else if (action == 3) { upDown = false; upClickReads = 2; }
    return 1;
}

// "@XDOS MOUSE x y WHEEL n" (user 2026-11-23 23:07): n wheel notches, positive = up, like
// a USB mouse (one notch is 24 px, the same scale as CLVGL::MouseEventHandler).
extern "C" int xdos_uart_wheel(int x, int y, int notches)
{
    if (!xdos_uart_mouse(x, y, 0)) return 0;
    upWheel += notches * 24;
    return 1;
}
