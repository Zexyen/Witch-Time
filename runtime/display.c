/* Host display: a real window, 60 Hz pacing and the guest's vsync event.
 * The window's contents are drawn by nvn_gl.c, whose render thread owns the OpenGL context. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <math.h>
#ifdef __linux__
#include <time.h>
#include <errno.h>
#endif
#include "runtime.h"
#include "hostrt.h"
#include "gfx_options.h"

#define A0 (c->x[0])
#define A1 (c->x[1])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define WIDTH 1280
#define HEIGHT 720
#define FRAME_NS 16666667LL

void os_init_event(uint64_t key, int autoclear);      /* os_threads.c */
void os_signal_event(uint64_t key);

static HWND g_hwnd;
static volatile LONG g_ready;
static volatile LONG64 g_frames;
volatile LONG64 g_prof15_frame;                       /* presented frames, read by prof15.c (WT_PROF15, test only; included by boot.c) */
void nvn_gl_start(void *hwnd);                        /* nvn_gl.c */
void nvn_gl_report(FILE *out);
static uint64_t g_vsync_event;
static LARGE_INTEGER g_freq;

/* P3 round 3: ONE refresh clock. The game counts the signals of the vsync event on a thread of its own ("VSync Count
 * Thread": window object + 0x138) and, at every present, advances its frame counter by the number of refreshes counted
 * since the previous present. So the refresh count IS the game's
 * time. Before this, the event came from a Sleep() loop and presentation was held by a second, independent 60 Hz
 * clock that restarted its phase after every late frame: between two presents the game counted 0, 1 or 2 refreshes,
 * and "0" counts as one step while "2" counts as two, so the match clock gained (10.77 s per 600 frames).
 * Now: refresh n happens at t0 + n/60 s; at each one the vsync event is signalled and then the frames waiting to be
 * shown are released. A frame queued between refresh n and n+1 is shown at n+1, and no sooner than `interval`
 * refreshes after the frame before it (nvnWindowSetPresentInterval); the game is held in its wait for the window
 * texture (nvnSyncWait on the sync of nvnWindowAcquireTexture), which is AFTER it has read the refresh count, as on
 * the console. WT_OLD_PACING=1: the two clocks as before. WT_CLOCKSTAT=1: one line every 600 presented frames. */
static int g_old_pacing = -1, g_clockstat;
static volatile LONG64 g_vsync_n;            /* refreshes passed (published after the event was signalled) */
static volatile LONG64 g_vsync_signals, g_vsync_late;
static SRWLOCK g_vsync_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_vsync_cv = CONDITION_VARIABLE_INIT;
static LONG64 g_latch;                       /* refresh at which the last queued frame is shown */
static volatile LONG g_latch_pending;        /* a frame was queued and nobody has waited for its refresh yet */
static volatile LONG64 g_tick_at[16];        /* L1: QPC time at which tick n was published (index n & 15) */
static int old_pacing(void) {
    if (g_old_pacing < 0) { const char *e = getenv("WT_OLD_PACING"); g_old_pacing = e && atoi(e) != 0; g_clockstat = getenv("WT_CLOCKSTAT") && atoi(getenv("WT_CLOCKSTAT")) != 0; }
    return g_old_pacing;
}
static void vsync_test_key(int hz);

/* ---- Track V session 14: frame pacing against the DISPLAY.
 * (1) The display's vertical blanks are timed on a thread of their own (D3DKMTWaitForVerticalBlankEvent on the output of
 *     the monitor the window is on: the kernel's own vblank interrupt, no swapchain involved): refresh period, a count.
 * (2) PRESENT AT THE TICK: the frame the game finished is handed to the window at the next tick of the refresh clock
 *     (display_present_plan on the game's thread decides the tick, display_hold_present on the render thread waits for
 *     it just before vkQueuePresentKHR), not "tick + the time the frame took". A frame that is LATE (queued after the
 *     tick it was due at) is presented at once, as before. The game is released at the same tick as before: its own
 *     timing does not change. WT_PACE_HOLD=0: presents as before (when ready).
 * (3) DISPLAY LOCK (vsync = display | auto in graphics.ini, WT_PACE=display|clock): when the measured refresh rate is
 *     within 1.1 % of k x 60 Hz (60, 119.88, 120, 240 ...), the tick is every k-th vblank + half a refresh (the present
 *     then lands in the middle between two vblanks: as far from the compositor's latch as it can be), so every game
 *     frame is on screen for exactly k refreshes. The game then runs at refresh / k frames per second (59.94 on a
 *     119.88 Hz panel: 0.1 % slow). Any other panel (75, 100, 144, 165 Hz): our own 60.000 Hz clock, presents at the tick.
 * (4) What the screen got: for every present, the vblank that follows it; a frame's time on screen = the vblanks between
 *     its present and the next frame's (0 = replaced before it was shown). Histogram in the report and per 600 frames
 *     with WT_PACESTAT=1. This is the compositor model "the last picture presented before a vblank is what the next
 *     refresh shows" on MEASURED vblank times; it is not a camera. */
typedef struct { HDC hDc; UINT hAdapter; LUID AdapterLuid; UINT VidPnSourceId; } KmtOpenAdapterFromHdc;
typedef struct { UINT hAdapter; UINT hDevice; UINT VidPnSourceId; } KmtWaitVblank;
static SRWLOCK g_vb_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_vb_cv = CONDITION_VARIABLE_INIT;
static volatile LONG64 g_vb_count, g_vb_qpc;           /* vblanks seen, time of the last one (under g_vb_lock for a consistent pair) */
static double g_vb_period;                             /* QPC ticks per refresh, smoothed; 0 = not measured yet */
static volatile LONG g_vb_state;                       /* 0 not started, 1 measuring, 2 measured, -1 no vblank source */
static int g_pace_want = -1;                           /* 0 clock, 1 display lock when the refresh rate allows */
static int g_hold_on = -1;                             /* present at the tick */
static int g_hold_forced;                              /* WT_PACE_HOLD explicitly set by the user */
static volatile LONG g_hold_ext_off;                   /* auto-disabled while vkQueuePresentKHR itself blocks (external cap / vsync / FIFO) */
static int g_hold_slow_streak, g_hold_fast_streak;
static volatile LONG g_lock_k;                         /* display lock: refreshes per game frame, 0 = our own clock */
static int g_pace_hz = 60;                             /* [Recomps#1] the ticks per second: 60, or frame_rate (30 .. 960; gfx_options.c gfx_pace_rate); the guest's vsync event stays at 60 */
static int g_pace_base = 60;                           /* gfx_pace_rate(); g_pace_hz is it, or frame generation's cap below it */
static volatile LONG g_pace_cap;                       /* frame generation (nvn_vk_fg.c display_fg_cap): at most this many ticks a second, 0 = none; never under 60 */
__declspec(dllimport) extern volatile int game_pace_hz;      /* game_shim_eh.c h_frame_clock: g_pace_hz, so a fixed-step scene's even step follows the cap */
static volatile LONG64 g_lock_drops, g_lock_relocks;   /* [Recomps#1] finding 122: lock lost after a vblank gap / taken again */
static volatile LONG64 g_drift_drops, g_drift_relocks; /* [Recomps#1] finding 125 (vsync = auto): lock dropped because the game's speed under it left 60 +-1.1 % / taken again */
static int g_pace_auto;                                /* vsync = auto: the drift check may drop the lock (display: it only says so) */
static double g_lock_phase = 0.5;                      /* the tick's place between two vblanks */
static volatile LONG64 g_hold_target;                  /* tick the planned present waits for, 0 = present at once */
static volatile LONG64 g_defer_target;                 /* a finished frame is kept on the render thread for this tick (display_present_defer) */
void nvn_front_post_present_flush(void);               /* nvn_gl.c: the kept present, as a job of the render thread */
static volatile LONG g_planned;
volatile LONG g_display_close;                         /* the window was closed (WM_CLOSE): nvn_vk_m4.c ends its first-run hold */
volatile LONG g_display_holding;                      /* hitch.c: the render thread is holding a finished frame for its tick = pacing */
static volatile LONG64 g_hold_ticks, g_hold_n, g_hold_late;
/* what the screen got */
#define PS_HIST 6
static struct { LONG64 n, hist[PS_HIST]; double sum, sum2, mn, mx; } g_ps[2], g_ps_last[2];      /* [0] all frames, [1] fight frames */
static LONG64 g_ps_prev_vb, g_ps_prev_qpc;
static LONG64 g_ps_phase[10];                          /* where in the refresh the presents landed (tenths of a period after a vblank) */

/* ---- Session 14: PERFORMANCE CORES. Found with the four-player timing runs on this PC (Core i9-13950HX: 8 performance
 * + 16 efficiency cores, power plan "balanced"): the same fight cost 8 ms of the main thread per frame in one run and
 * 11-12 ms in the next four (every game thread 40 % slower, 57.5-59.3 fps instead of 60.0): the scheduler had the game's
 * threads on efficiency cores. Now: the process says it is not to be throttled (ProcessPowerThrottling: execution speed
 * off = high quality of service) and the threads that make a frame (the game's main thread, the render thread, the
 * refresh clock) are restricted to the CPU sets of the highest efficiency class. WT_PCORES=0: as before.
 * The report says on which class of core the game's thread was seen at each present. */
static int g_pc_n = -1, g_pc_on = 1;
static uint8_t g_cpu_class[256], g_class_max;
static volatile LONG64 g_pc_frames, g_pc_frames_slow;
#ifndef __ANDROID__
static ULONG g_pc_ids[128];
static void pcore_init(void) {
    ULONG len = 0;
    const char *e = getenv("WT_PCORES");
    g_pc_n = 0;
    if (e && !atoi(e)) g_pc_on = 0;
    GetSystemCpuSetInformation(NULL, 0, &len, GetCurrentProcess(), 0);
    uint8_t *buf = len ? malloc(len) : NULL;
    if (!buf || !GetSystemCpuSetInformation((PSYSTEM_CPU_SET_INFORMATION)buf, len, &len, GetCurrentProcess(), 0)) { free(buf); return; }
    int ncpu = 0, nslow = 0;
    for (int pass = 0; pass < 2; pass++)
        for (ULONG at = 0; at + sizeof(SYSTEM_CPU_SET_INFORMATION) <= len; ) {
            PSYSTEM_CPU_SET_INFORMATION s = (PSYSTEM_CPU_SET_INFORMATION)(buf + at);
            if (!s->Size) break;
            if (s->Type == CpuSetInformation) {
                if (!pass) { if (s->CpuSet.EfficiencyClass > g_class_max) g_class_max = s->CpuSet.EfficiencyClass; g_cpu_class[s->CpuSet.LogicalProcessorIndex] = s->CpuSet.EfficiencyClass; ncpu++; }
                else if (s->CpuSet.EfficiencyClass == g_class_max) { if (g_pc_n < 128) g_pc_ids[g_pc_n++] = s->CpuSet.Id; }
                else nslow++;
            }
            at += s->Size;
        }
    free(buf);
    if (!nslow) { g_pc_n = 0; printf("display: CPU: %d logical processors of one class: nothing to choose%c", ncpu, 10); return; }
    printf("display: CPU: %d logical processors, %d of the performance class, %d of an efficiency class: %s%c", ncpu, g_pc_n, nslow,
           g_pc_on ? "the game's main thread, the render thread and the refresh clock run on the performance class only; the process asks not to be throttled (WT_PCORES=0: left to the system)" : "left to the system (WT_PCORES=0)", 10);
    if (g_pc_on) {
        PROCESS_POWER_THROTTLING_STATE st;
        memset(&st, 0, sizeof st);
        st.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION; st.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED; st.StateMask = 0;
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof st);
    }
}
/* the calling thread: performance cores only (once per thread is enough; cheap to repeat) */
void display_perf_thread(void) {
    if (g_pc_n < 0) pcore_init();
    if (g_pc_on && g_pc_n > 0) SetThreadSelectedCpuSets(GetCurrentThread(), g_pc_ids, (ULONG)g_pc_n);
}
#else
/* Android: the same for a phone's big and little cores. A core's class is its cpu_capacity (the scheduler's own measure,
 * 1024 for the fastest), else its highest clock; the threads that make a frame keep every core but the slowest class (on a
 * Snapdragon 8 Gen 2 the three Cortex-A510), which the scheduler gave them now and then: a frame there is late. */
#include <sched.h>
static cpu_set_t g_pc_set;
static void pcore_init_android(void) {
    long v[CPU_SETSIZE] = {0}, lo = -1;
    int ncpu = 0, nfast = 0;
    const char *e = getenv("WT_PCORES");
    g_pc_n = 0;
    if (e && !atoi(e)) g_pc_on = 0;
    for (int i = 0; i < CPU_SETSIZE; i++) {
        char path[96]; FILE *f;
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", i);
        if (!(f = fopen(path, "r"))) { snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i); f = fopen(path, "r"); }
        if (!f) { if (i >= 8) break; continue; }      /* cpus may be offline between online ones */
        if (fscanf(f, "%ld", &v[i]) != 1) v[i] = 0;
        fclose(f);
        if (v[i] > 0) { ncpu++; if (lo < 0 || v[i] < lo) lo = v[i]; }
    }
    CPU_ZERO(&g_pc_set);
    for (int i = 0; i < CPU_SETSIZE; i++) if (v[i] > lo) { CPU_SET(i, &g_pc_set); nfast++; if (i < 256) g_cpu_class[i] = 1; }
    g_class_max = 1;      /* the report at exit: presents made on a slowest-class core */
    if (!nfast) { printf("display: CPU: %d cores of one class: nothing to choose%c", ncpu, 10); return; }
    g_pc_n = nfast;
    printf("display: CPU: %d cores, %d above the slowest class: %s%c", ncpu, nfast, g_pc_on ? "the game's threads, the render thread and the refresh clock run on those (WT_PCORES=0: left to the system)" : "left to the system (WT_PCORES=0)", 10);
}
void display_perf_thread(void) {
    if (g_pc_n < 0) pcore_init_android();
    if (g_pc_on && g_pc_n > 0) sched_setaffinity(0, sizeof g_pc_set, &g_pc_set);
}
#endif
static void precise_wait_until(LONGLONG target, HANDLE timer) {
#ifdef __linux__
    /* On Linux QueryPerformanceCounter is CLOCK_MONOTONIC in nanoseconds (plat.h). Sleeping to an absolute
     * deadline via clock_nanosleep wakes within ~20-50 us without the 0.5 ms YieldProcessor() spin that keeps
     * Steam Deck / mobile APU clocks elevated and fans spinning. */
    (void)timer;
    struct timespec ts = { (time_t)(target / 1000000000LL), (long)(target % 1000000000LL) };
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
#else
    LARGE_INTEGER now, due;
    QueryPerformanceCounter(&now);
    LONGLONG left = target - now.QuadPart;
    if (left <= 0) return;
    due.QuadPart = -((left - g_freq.QuadPart / 2000) * 10000000 / g_freq.QuadPart);
    if (due.QuadPart < 0) { if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, 100); else Sleep((DWORD)(left * 1000 / g_freq.QuadPart)); }
    for (QueryPerformanceCounter(&now); now.QuadPart < target; QueryPerformanceCounter(&now)) YieldProcessor();
#endif
}
static DWORD WINAPI vblank_thread(LPVOID arg) {
    (void)arg;
    HMODULE gdi = LoadLibraryA("gdi32.dll");
    LONG (WINAPI *open_adapter)(KmtOpenAdapterFromHdc *) = gdi ? (void *)GetProcAddress(gdi, "D3DKMTOpenAdapterFromHdc") : NULL;
    LONG (WINAPI *wait_vblank)(const KmtWaitVblank *) = gdi ? (void *)GetProcAddress(gdi, "D3DKMTWaitForVerticalBlankEvent") : NULL;
    MONITORINFOEXA mi;
    KmtOpenAdapterFromHdc oa;
    KmtWaitVblank wv;
    HDC dc = NULL;
    memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
    memset(&oa, 0, sizeof oa);
    if (open_adapter && wait_vblank && GetMonitorInfoA(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), (MONITORINFO *)&mi)) dc = CreateDCA(NULL, mi.szDevice, NULL, NULL);
    oa.hDc = dc;
    if (!dc || open_adapter(&oa) != 0) { printf("display: no vblank source (D3DKMT): the refresh clock stays our own 60 Hz clock, on-screen times are not measured%c", 10); InterlockedExchange(&g_vb_state, -1); return 0; }
    wv.hAdapter = oa.hAdapter; wv.hDevice = 0; wv.VidPnSourceId = oa.VidPnSourceId;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    InterlockedExchange(&g_vb_state, 1);
    LARGE_INTEGER now;
    LONGLONG prev = 0, first[24];
    int nfirst = 0, fails = 0;
    LONGLONG gap_at = 0;                                                   /* TEST (finding 122): WT_VBLANK_GAP=<s>,<ms> = no vblank seen for <ms> once, <s> after start */
    int gap_ms = 0;
    { const char *e = getenv("WT_VBLANK_GAP"); if (e) { double s = atof(e); const char *c = strchr(e, ','); gap_ms = c ? atoi(c + 1) : 0; QueryPerformanceCounter(&now); if (s > 0 && gap_ms > 0) gap_at = now.QuadPart + (LONGLONG)(s * (double)g_freq.QuadPart); } }
    LONGLONG drift_at = 0, drift_end = 0;                                  /* TEST (finding 125): WT_VBLANK_DRIFT=<s>,<percent>[,<s long>] = from <s> after start, */
    LONG64 drift_every = 0, drift_i = 0;                                   /* one vblank in 100/<percent> is not counted, as a variable refresh rate stretches refreshes */
    { const char *e = getenv("WT_VBLANK_DRIFT"); if (e) { double s = atof(e), pc = 0, len = 0; const char *c = strchr(e, ','); if (c) { pc = atof(c + 1); c = strchr(c + 1, ','); if (c) len = atof(c + 1); }
        QueryPerformanceCounter(&now); if (s > 0 && pc > 0) { drift_every = (LONG64)(100.0 / pc + 0.5); drift_at = now.QuadPart + (LONGLONG)(s * (double)g_freq.QuadPart); if (len > 0) drift_end = drift_at + (LONGLONG)(len * (double)g_freq.QuadPart); } } }
    for (;;) {
        LONG st = wait_vblank(&wv);
        QueryPerformanceCounter(&now);
        if (gap_at && now.QuadPart >= gap_at) { gap_at = 0; printf("display: WT_VBLANK_GAP: the vblank thread stops for %d ms (a test)%c", gap_ms, 10); Sleep((DWORD)gap_ms); QueryPerformanceCounter(&now); }
        if (st != 0) { if (++fails == 20) { printf("display: the vblank wait fails (status 0x%lx): display lock off%c", (unsigned long)st, 10); InterlockedExchange(&g_vb_state, -1); return 0; } Sleep(50); prev = 0; continue; }
        fails = 0;
        LONGLONG dt = prev ? now.QuadPart - prev : 0;
        prev = now.QuadPart;
        if (drift_every && g_vb_state == 2 && now.QuadPart >= drift_at) {
            if (drift_end && now.QuadPart >= drift_end) { drift_every = 0; printf("display: WT_VBLANK_DRIFT: every vblank counted again (a test)%c", 10); }
            else { if (!drift_i) printf("display: WT_VBLANK_DRIFT: one vblank in %lld is not counted from now (a test)%c", (long long)drift_every, 10); if (++drift_i % drift_every == 0) continue; }
        }
        LONG64 steps = 1;
        if (g_vb_state == 1) {                                         /* the first 24 intervals: their median is the refresh period */
            if (dt > 0 && dt < g_freq.QuadPart / 20) first[nfirst++] = dt;
            if (nfirst == 24) {
                for (int i = 1; i < 24; i++) { LONGLONG v = first[i]; int k = i; while (k > 0 && first[k - 1] > v) { first[k] = first[k - 1]; k--; } first[k] = v; }
                AcquireSRWLockExclusive(&g_vb_lock);
                g_vb_period = (double)(first[11] + first[12]) / 2.0;
                ReleaseSRWLockExclusive(&g_vb_lock);
                printf("display: monitor %s: refresh measured %.3f Hz (median of 24 vblank intervals: %.3f ms, shortest %.3f, longest %.3f)%c", mi.szDevice, (double)g_freq.QuadPart / g_vb_period,
                       g_vb_period * 1000.0 / (double)g_freq.QuadPart, (double)first[0] * 1000.0 / (double)g_freq.QuadPart, (double)first[23] * 1000.0 / (double)g_freq.QuadPart, 10);
                InterlockedExchange(&g_vb_state, 2);
            }
        } else if (dt > 0) {
            double r = (double)dt / g_vb_period;
            steps = (LONG64)(r + 0.5);
            if (steps < 1) steps = 1;
            if (steps <= 4 && r / (double)steps > 0.9 && r / (double)steps < 1.1) g_vb_period += ((double)dt / (double)steps - g_vb_period) * 0.01;      /* slow average: the long-run period */
        }
        AcquireSRWLockExclusive(&g_vb_lock);
        g_vb_count += steps;
        g_vb_qpc = now.QuadPart;
        ReleaseSRWLockExclusive(&g_vb_lock);
        WakeAllConditionVariable(&g_vb_cv);
    }
}
static void pace_options(void) {
    if (g_pace_want >= 0) return;
    const char *e = getenv("WT_PACE"), *h = getenv("WT_PACE_HOLD"), *p = getenv("WT_PACE_PHASE");
    int opt = gfx_options()->present;                                  /* 0 clock, 1 on (fifo), 2 off, 3 mailbox, 4 display, 5 auto */
    g_pace_want = e ? !_stricmp(e, "display") || !_stricmp(e, "auto") : opt == 4 || opt == 5;
    g_pace_auto = e ? !_stricmp(e, "auto") : opt == 5;
    g_hold_forced = h != NULL;
    g_hold_on = h ? atoi(h) != 0 : opt != 1 && opt != 2;               /* fifo: the swapchain holds the presents itself; off: at once, by request */
    InterlockedExchange(&g_hold_ext_off, 0);
    g_hold_slow_streak = g_hold_fast_streak = 0;
    { int latency_mode(void); if (!h && latency_mode() >= 2) g_hold_on = 0; }      /* L1: latency = lowest: the frame goes to the window as soon as it is ready */
    if (p && atof(p) > 0.02 && atof(p) < 0.98) g_lock_phase = atof(p);
    g_pace_base = gfx_pace_rate();
    { LONG cap = g_pace_cap; g_pace_hz = cap > 0 && cap < g_pace_base ? (int)cap : g_pace_base; }
    game_pace_hz = g_pace_hz;
    printf("display: pacing: %s %d Hz%s; a finished frame is presented %s%s%c", g_pace_want ? "locked to the display when its refresh rate is k x" : "our own clock at",
           g_pace_hz, g_pace_want ? " within 1.1 % (vsync = display / auto), else our own clock" : " (vsync = clock)", g_hold_on ? "at the next tick (steady cadence)" : "as soon as it is ready",
           g_pace_hz > 60 ? "; frame_rate above 60: the game is released on these ticks and its interval 0 is one tick, the guest's vsync event stays at 60 Hz"
                          : g_pace_hz < 60 ? "; frame_rate below 60: the game is paced on these ticks, keeping real time" : "", 10);
}
/* [witchtime] vsync changed in the PC menu (pcmenu.c): the pacing is chosen again (nvn_vk makes the swapchain again for the present
 * mode). A display lock is let go when it is no longer wanted; one is taken while the game runs only if none was tried yet. */
void display_vsync_apply(void) { g_pace_want = -1; pace_options(); if (!g_pace_want) InterlockedExchange(&g_lock_k, 0); }
/* vsync thread, once the refresh is measured: lock or not */
static int pace_try_lock(void) {
    double hz = (double)g_freq.QuadPart / g_vb_period, r = (double)g_pace_base;    /* [Recomps#1] r: 60, or frame_rate above 60 (not frame generation's cap: the lock outlives it, the cap only raises k in the vsync thread) */
    int k = (int)(hz / r + 0.5);
    double per = k ? hz / k : 0, off = k ? (per - r) / r : 1;
    if (k >= 1 && k <= 8 && off > -0.011 && off < 0.011) {
        printf("display: DISPLAY LOCK: %.3f Hz = %d refresh%s per game frame: the game runs at %.3f frames per second (%+.2f %% against %d), tick %.0f %% of a refresh after every %s vblank%c", hz, k, k > 1 ? "es" : "", per, off * 100.0,
               g_pace_base, g_lock_phase * 100.0, k == 1 ? "" : k == 2 ? "second" : "k-th", 10);
        return k;
    }
    printf("display: %.3f Hz is not k x %d Hz within 1.1 %%: our own %d.000 Hz clock paces the game (a frame is on screen %.2f refreshes on average: they cannot all be equal)%c", hz, g_pace_base, g_pace_hz, hz / r, 10);
    return 0;
}

/* TEST ONLY, WT_SPEED=<n> (debug_mode.c, tests\DEBUG_MODE.md): 2, 4 (any number > 0) = the refresh clock runs n times
 * faster; 0 = uncapped. Not set or 1 = nothing changes. In this mode there is no free-running vsync thread: the refresh is
 * given when the frame the game queued is due, ONE refresh per queued frame (interval 1), the event is signalled and the
 * wait goes on until the game's VSync Count Thread has counted it (window object + 0x138), so the game steps one frame per
 * presented frame whatever the host speed; the wall-clock gap between refreshes is 1/60/n s (none when uncapped). */
static double g_speed = 1.0;
static int g_lockstep;
static volatile uint64_t g_wnd_count_addr;           /* guest address of the window object's refresh count, once known */
static void speed_init(void) {
    const char *e = getenv("WT_SPEED");
    if (!e || !e[0]) return;
    g_speed = atof(e);
    if (g_speed < 0) g_speed = 0;
    g_lockstep = g_speed != 1.0;
    if (g_lockstep) printf("display: WT_SPEED=%s: %s, one refresh per presented frame\n", e, g_speed > 0 ? "paced at n x 60 Hz" : "uncapped");
}

int oe_exit_request(void);                            /* nnmisc.c */
/* [Recomps#1] The mouse camera (nnhid.c mouse_stick, controllers.ini [keyboard] mouse_camera): raw mouse movement is gathered
 * here (WM_INPUT) and taken by the pad poll, only while the mouse is captured. Captured = the cursor hidden over the picture
 * and held inside the window (ClipCursor). A window that fills its monitor (borderless / fullscreen) captures it as soon as
 * it is in front; a smaller window only after a click into the picture, so the title bar stays reachable for moving the
 * window (the user could not drag it: the clip pulled the cursor back). Esc (pause), losing the foreground (Alt+Tab, a click
 * elsewhere) and the end of the game let it go. The click that captures is not passed to the game (display_mouse_hold). */
static volatile LONG g_mdx, g_mdy, g_mwheel, g_mouse_want, g_mouse_hold;
static int g_mouse_clipped, g_mouse_grab;
void display_mouse_want(int on) {
    InterlockedExchange(&g_mouse_want, on);
    if (g_hwnd) PostMessageA(g_hwnd, WM_APP + 7, 0, 0);       /* the window thread applies it */
}
void display_mouse_take(int *dx, int *dy) { *dx = InterlockedExchange(&g_mdx, 0); *dy = InterlockedExchange(&g_mdy, 0); }
int display_mouse_wheel_take(void) {
    LONG v = InterlockedExchange(&g_mwheel, 0);
    if (!v) return 0;
    int steps = (int)(v / 120);
    return steps ? steps : (v > 0 ? 1 : -1);
}
int display_mouse_hold(void) {                              /* 1 while the buttons of the capturing click are still down */
    if (!g_mouse_hold) return 0;
    static const int b[5] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
    for (int i = 0; i < 5; i++) if (GetAsyncKeyState(b[i]) & 0x8000) return 1;
    InterlockedExchange(&g_mouse_hold, 0);
    return 0;
}
static void mouse_clip(HWND h, int on) {
    if (on) { RECT r; GetClientRect(h, &r); MapWindowPoints(h, NULL, (POINT *)&r, 2); ClipCursor(&r); }
    else if (g_mouse_clipped) ClipCursor(NULL);
    g_mouse_clipped = on;
}
static void mouse_release(void) { if (g_mouse_clipped) ClipCursor(NULL); }
static int fills_monitor(HWND h) {
    MONITORINFO mi = { sizeof mi };
    RECT r;
    if (!GetWindowRect(h, &r) || !GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) return 0;
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}
static void mouse_update(HWND h) {
    int front = g_mouse_want && GetForegroundWindow() == h && !IsIconic(h);
    if (!front) g_mouse_grab = 0;
    else if (fills_monitor(h)) g_mouse_grab = 1;
    if (!g_mouse_grab) { InterlockedExchange(&g_mdx, 0); InterlockedExchange(&g_mdy, 0); }
    mouse_clip(h, front && g_mouse_grab);
}
/* [Recomps#1] finding 131: DPI awareness. Without it Windows gives a program on a scaled screen (125 %, 150 %, 300 % ...)
 * a virtual screen of fewer pixels and enlarges its picture: a player's 4K screen at 300 % gave the borderless window and
 * the swapchain 1280 x 720, stretched 3x (blurring whatever resolution_scale drew; with Windows HDR on, Vulkan's picture was
 * also dim there, not explained yet). Now the process is DPI aware (per monitor v2, else per monitor, else system) before
 * its first window: borderless / fullscreen get the monitor's real pixels, and a windowed size from graphics.ini is scaled
 * by the monitor's scaling, so the window keeps the size it had. WT_DPI_AWARE=0: as before (Windows scales the picture).
 * TEST: WT_DPI=<dpi> sizes the window as on a monitor of that DPI (96 = 100 %). */
static int g_dpi_aware;
static void dpi_aware_init(void) {
    const char *e = getenv("WT_DPI_AWARE"), *how = "no";
    if (e && !atoi(e)) { printf("display: DPI awareness off (WT_DPI_AWARE=0): on a scaled screen Windows enlarges the picture\n"); return; }
    HMODULE u = GetModuleHandleA("user32.dll"), s;
    BOOL (WINAPI *ctx)(HANDLE) = u ? (BOOL (WINAPI *)(HANDLE))(void *)GetProcAddress(u, "SetProcessDpiAwarenessContext") : NULL;
    HRESULT (WINAPI *pa)(int) = NULL;
    if (ctx && ctx((HANDLE)(LONG_PTR)-4)) how = "per monitor (v2)";      /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
    else if ((s = LoadLibraryA("shcore.dll")) != NULL && (pa = (HRESULT (WINAPI *)(int))(void *)GetProcAddress(s, "SetProcessDpiAwareness")) != NULL && pa(2) == S_OK) how = "per monitor";
    else if (SetProcessDPIAware()) how = "system";
    g_dpi_aware = IsProcessDPIAware();               /* also when compatibility settings or a manifest had set it already */
    printf("display: DPI aware: %s%s\n", g_dpi_aware ? how : "no", g_dpi_aware && !strcmp(how, "no") ? " (set before us: compatibility settings)" : "");
}
static UINT dpi_of(HMONITOR m, int test) {           /* the monitor's scaling as a DPI (96 = 100 %); test: WT_DPI wins */
    const char *t = test ? getenv("WT_DPI") : NULL;
    UINT x = 96, y = 96;
    if (t && atoi(t) >= 48) return (UINT)atoi(t);
    if (!g_dpi_aware) return 96;
    HMODULE s = LoadLibraryA("shcore.dll");
    HRESULT (WINAPI *gd)(HMONITOR, int, UINT *, UINT *) = s ? (HRESULT (WINAPI *)(HMONITOR, int, UINT *, UINT *))(void *)GetProcAddress(s, "GetDpiForMonitor") : NULL;
    if (gd && gd(m, 0, &x, &y) == S_OK && x >= 48) return x;      /* MDT_EFFECTIVE_DPI */
    HDC dc = GetDC(NULL);
    int v = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(NULL, dc);
    return v >= 48 ? (UINT)v : 96;
}
static void adjust_rect(RECT *r, DWORD style, UINT dpi) {   /* the frame around a client rect, at the window's DPI */
    HMODULE u = GetModuleHandleA("user32.dll");
    BOOL (WINAPI *af)(RECT *, DWORD, BOOL, DWORD, UINT) = u && g_dpi_aware ? (BOOL (WINAPI *)(RECT *, DWORD, BOOL, DWORD, UINT))(void *)GetProcAddress(u, "AdjustWindowRectExForDpi") : NULL;
    if (!af || !af(r, style, FALSE, 0, dpi)) AdjustWindowRect(r, style, FALSE);
}
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == 0x02E0) {                               /* WM_DPICHANGED (finding 131): a window moved to a monitor of another scaling */
        if (!gfx_options()->window_mode) { const RECT *s = (const RECT *)l; SetWindowPos(h, NULL, s->left, s->top, s->right - s->left, s->bottom - s->top, SWP_NOZORDER | SWP_NOACTIVATE); }
        return 0;                                    /* borderless / fullscreen: the monitor's pixels did not change */
    }
    if (m == WM_INPUT) {
        if (g_mouse_want && g_mouse_grab) {
            RAWINPUT ri;
            UINT n = sizeof ri;
            if (GetRawInputData((HRAWINPUT)l, RID_INPUT, &ri, &n, sizeof(RAWINPUTHEADER)) != (UINT)-1 && ri.header.dwType == RIM_TYPEMOUSE
                && !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                InterlockedAdd(&g_mdx, ri.data.mouse.lLastX); InterlockedAdd(&g_mdy, ri.data.mouse.lLastY);
                if (!g_mouse_clipped) mouse_update(h);
            }
        }
        return DefWindowProcA(h, m, w, l);
    }
    if ((m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN || m == WM_MBUTTONDOWN || m == WM_XBUTTONDOWN) && g_mouse_want && !g_mouse_grab
        && GetForegroundWindow() == h) {
        g_mouse_grab = 1;
        InterlockedExchange(&g_mouse_hold, 1);
        mouse_update(h);
    }
    if (m == WM_MOUSEWHEEL) { InterlockedAdd(&g_mwheel, (LONG)(short)HIWORD(w)); return 0; }
    if (m == WM_KEYDOWN && w == VK_ESCAPE && g_mouse_grab && !fills_monitor(h)) { g_mouse_grab = 0; mouse_update(h); }
    if (m == WM_APP + 7 || m == WM_ACTIVATE || m == WM_SIZE || m == WM_MOVE) { mouse_update(h); if (m == WM_APP + 7) return 0; }
    if (m == WM_SETCURSOR && g_mouse_want && g_mouse_grab && LOWORD(l) == HTCLIENT && GetForegroundWindow() == h) { SetCursor(NULL); return TRUE; }
    if (m == WM_CLOSE) {                             /* the exit request: nn::oe decides (nnmisc.c oe_exit_request) whether the game ends now or after its exit-request handling section */
        mouse_release();
        printf("\nwindow closed by the user after %lld frames\n", (long long)g_frames);
        { extern volatile LONG g_display_close; InterlockedExchange(&g_display_close, 1); }      /* session 14: a hold of ours (the first-run shader preparation) ends at once */
        if (!oe_exit_request()) report_and_exit(0);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1;
    return DefWindowProcA(h, m, w, l);
}

static char g_title[96];

#ifdef _WIN32
static DWORD WINAPI window_thread(LPVOID arg) {
    (void)arg;
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "witchtime_window";   /* [witchtime] */
    wc.style = CS_OWNDC;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = (HICON)LoadImageA(wc.hInstance, MAKEINTRESOURCEA(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);   /* [Recomps#1] the game's icon (scripts/make_icon.py), NULL without it */
    RegisterClassA(&wc);
    /* Track O: window mode and size from config\graphics.ini (gfx_options.c). borderless / fullscreen: a frameless window
     * over the primary monitor (fullscreen: also topmost). */
    const GfxOptions *go = gfx_options();
    DWORD style = go->window_mode ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    int cw = go->width, ch = go->height, px = CW_USEDEFAULT, py = CW_USEDEFAULT;
    POINT origin = {0, 0};
    UINT dpi = dpi_of(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), 1);
    if (go->window_mode) {
        MONITORINFO mi;
        memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
        if (GetMonitorInfoA(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi)) { cw = mi.rcMonitor.right - mi.rcMonitor.left; ch = mi.rcMonitor.bottom - mi.rcMonitor.top; px = mi.rcMonitor.left; py = mi.rcMonitor.top; }
    } else { cw = MulDiv(cw, (int)dpi, 96); ch = MulDiv(ch, (int)dpi, 96); }      /* finding 131: the size it had when Windows scaled it */
    RECT r = {0, 0, cw, ch};
    adjust_rect(&r, style, dpi_of(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), 0));      /* the frame at the monitor's real scaling */
    printf("display: window %s, client %dx%d (graphics.ini; the screen's scaling %u %%%s)\n", go->window_mode == 2 ? "fullscreen (borderless, topmost)" : go->window_mode ? "borderless" : "windowed", cw, ch,
           dpi * 100 / 96, go->window_mode ? ": the monitor's real pixels" : dpi != 96 ? ": graphics.ini's size scaled by it" : "");
    /* Only the copy a person plays (witch-time-game.exe, or WT_SHOW=1) gets a window on screen;
     * test copies started under any other name keep theirs off-screen and out of the taskbar, so automated
     * runs do not cover the desktop. WT_TITLE names the window. */
    char exe[MAX_PATH] = "";
    GetModuleFileNameA(NULL, exe, sizeof exe);
    const char *base = strrchr(exe, '\\') ? strrchr(exe, '\\') + 1 : exe, *show = getenv("WT_SHOW");
    int visible = show ? atoi(show) != 0 : !_stricmp(base, "witch-time-game.exe");   /* [Recomps#1] our exe: on screen (WT_SHOW=0 hides) */
    snprintf(g_title, sizeof g_title, "%s", getenv("WT_TITLE") ? getenv("WT_TITLE") : "Witch Time");   /* [witchtime] window title */
    if (visible)
        g_hwnd = CreateWindowExA(go->window_mode == 2 ? WS_EX_TOPMOST : 0, wc.lpszClassName, g_title, style | WS_VISIBLE, px, py, r.right - r.left,
                                 r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    else {
        g_hwnd = CreateWindowExA(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, g_title, style, -32000, -32000,
                                 r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
        ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    }
    if (wc.hIcon) SendMessageA(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)LoadImageA(wc.hInstance, MAKEINTRESOURCEA(1), IMAGE_ICON,   /* [Recomps#1] title bar size */
                                                                                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    if (visible) {                                   /* [Recomps#1] raw mouse movement for the mouse camera (WM_INPUT, foreground only) */
        RAWINPUTDEVICE rid = {1, 2, 0, g_hwnd};       /* generic desktop, mouse */
        RegisterRawInputDevices(&rid, 1, sizeof rid);
        { HMODULE imm = LoadLibraryA("imm32.dll"); void *(WINAPI *iac)(HWND, void *) = imm ? (void *(WINAPI *)(HWND, void *))(void *)GetProcAddress(imm, "ImmAssociateContext") : NULL; if (iac) iac(g_hwnd, NULL); }      /* disable IME on the gameplay window so East Asian IMEs do not intercept Shift/keys or steal focus */
        atexit(mouse_release);
    }
    gfx_aspect_window(cw, ch);                       /* [witchtime] aspect_ratio = auto: the client size (borderless / fullscreen: the monitor) */
    InterlockedExchange(&g_ready, 1);
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    return 0;
}

int display_window_apply(void) { return 0; }      /* [witchtime] Windows: the PC menu's window changes apply at the next start (pcmenu.c says so) */
void display_quit(void) { if (g_hwnd) PostMessageA(g_hwnd, WM_CLOSE, 0, 0); }      /* [witchtime] issues 212, 277, the PC menu's Quit row: the window's own close, on its thread */
#else
/* Linux: an SDL3 window with Vulkan (X11 or Wayland), its handle where the HWND goes (nvn_gl.c, nvn_vk.c), and the window
 * calls those files make on it (posix/win32_absent.h). Borderless and fullscreen are SDL's desktop fullscreen. Keys and
 * mouse buttons are kept as the window's events leave them (GetAsyncKeyState below); WT_KBM_SCRIPT feeds synthetic
 * events into the same queue (test aid, kbm_script_thread). */
#include <SDL3/SDL.h>
#include "nnpad.h"
static int g_kbm_test;                       /* WT_KBM_SCRIPT set: the window counts as focused (a hidden test window never gets the focus) */
static int has_focus(SDL_Window *w) { return g_kbm_test || (SDL_GetWindowFlags(w) & SDL_WINDOW_INPUT_FOCUS); }
/* [witchtime] the game window's size in pixels, kept by its thread (window_open, window_apply, window_event): the render thread
 * asks at every present (nvn_vk.c swapchain_resized), and SDL's window calls are not for other threads (macOS) */
static volatile LONG g_client_w, g_client_h;
static void client_size_update(SDL_Window *w) {
    int pw = 0, ph = 0;
    if (w && SDL_GetWindowSizeInPixels(w, &pw, &ph) && pw > 0 && ph > 0) { InterlockedExchange(&g_client_w, (LONG)pw); InterlockedExchange(&g_client_h, (LONG)ph); }
}
BOOL GetClientRect(HWND h, RECT *r) {
    int w = 0, hh = 0;
    memset(r, 0, sizeof *r);
    if (h && h == g_hwnd && g_client_w > 0 && g_client_h > 0) { r->right = g_client_w; r->bottom = g_client_h; return TRUE; }
    if (!h || !SDL_GetWindowSizeInPixels((SDL_Window *)h, &w, &hh)) return FALSE;   /* pixels: what the swapchain needs */
    r->right = w; r->bottom = hh;
    return TRUE;
}
BOOL IsIconic(HWND h) { return h && (SDL_GetWindowFlags((SDL_Window *)h) & SDL_WINDOW_MINIMIZED) != 0; }
int GetWindowTextA(HWND h, LPSTR out, int n) { const char *t = h ? SDL_GetWindowTitle((SDL_Window *)h) : ""; snprintf(out, (size_t)n, "%s", t ? t : ""); return (int)strlen(out); }
#ifdef __APPLE__
/* macOS: AppKit's window calls are for the main thread only (display_main_wait runs what is handed over here) */
static void SDLCALL title_on_main(void *t) { if (g_hwnd) SDL_SetWindowTitle((SDL_Window *)g_hwnd, t); free(t); }
BOOL SetWindowTextA(HWND h, LPCSTR t) { return h && SDL_RunOnMainThread(title_on_main, strdup(t), false); }
#else
BOOL SetWindowTextA(HWND h, LPCSTR t) { return h && SDL_SetWindowTitle((SDL_Window *)h, t); }
#endif
/* focus: the game window is "the foreground window" while it has the keyboard focus (nnhid.c, nnmisc.c focus rules) */
HWND GetForegroundWindow(void) { return g_hwnd && has_focus((SDL_Window *)g_hwnd) ? g_hwnd : NULL; }
DWORD GetWindowThreadProcessId(HWND h, DWORD *pid) { if (!h || h != g_hwnd) return 0; if (pid) *pid = GetCurrentProcessId(); return 1; }
/* GetAsyncKeyState on the keys and mouse buttons the window's events left down (window thread; cleared when the focus goes):
 * the Windows key codes nnhid.c and controllers.ini use. Not SDL_GetKeyboardState: synthetic events do not reach it. */
static volatile unsigned char g_keys[SDL_SCANCODE_COUNT];
static volatile Uint32 g_mbtn;
static SDL_Scancode vk_scancode(int vk) {
    if (vk >= 'A' && vk <= 'Z') return (SDL_Scancode)(SDL_SCANCODE_A + (vk - 'A'));
    if (vk >= '1' && vk <= '9') return (SDL_Scancode)(SDL_SCANCODE_1 + (vk - '1'));
    if (vk == '0') return SDL_SCANCODE_0;
    if (vk >= 0x70 && vk <= 0x7B) return (SDL_Scancode)(SDL_SCANCODE_F1 + (vk - 0x70));
    if (vk >= 0x61 && vk <= 0x69) return (SDL_Scancode)(SDL_SCANCODE_KP_1 + (vk - 0x61));
    switch (vk) {
    case 0x60: return SDL_SCANCODE_KP_0;          case 0x6A: return SDL_SCANCODE_KP_MULTIPLY; case 0x6B: return SDL_SCANCODE_KP_PLUS;
    case 0x6D: return SDL_SCANCODE_KP_MINUS;      case 0x6E: return SDL_SCANCODE_KP_PERIOD;   case 0x6F: return SDL_SCANCODE_KP_DIVIDE;
    case VK_BACK: return SDL_SCANCODE_BACKSPACE;  case VK_TAB: return SDL_SCANCODE_TAB;        case VK_RETURN: return SDL_SCANCODE_RETURN;
    case VK_ESCAPE: return SDL_SCANCODE_ESCAPE;   case VK_SPACE: return SDL_SCANCODE_SPACE;
    case 0x21: return SDL_SCANCODE_PAGEUP;        case 0x22: return SDL_SCANCODE_PAGEDOWN;    case 0x23: return SDL_SCANCODE_END;
    case 0x24: return SDL_SCANCODE_HOME;          case VK_LEFT: return SDL_SCANCODE_LEFT;     case VK_UP: return SDL_SCANCODE_UP;
    case VK_RIGHT: return SDL_SCANCODE_RIGHT;     case VK_DOWN: return SDL_SCANCODE_DOWN;     case 0x2D: return SDL_SCANCODE_INSERT;
    case 0x2E: return SDL_SCANCODE_DELETE;        case VK_SHIFT: return SDL_SCANCODE_LSHIFT;  case VK_LSHIFT: return SDL_SCANCODE_LSHIFT; case VK_RSHIFT: return SDL_SCANCODE_RSHIFT;
    case VK_CONTROL: return SDL_SCANCODE_LCTRL;   case VK_LCONTROL: return SDL_SCANCODE_LCTRL; case VK_RCONTROL: return SDL_SCANCODE_RCTRL;
    case VK_MENU: return SDL_SCANCODE_LALT;       case VK_LMENU: return SDL_SCANCODE_LALT;    case VK_RMENU: return SDL_SCANCODE_RALT;
    case 0x14: return SDL_SCANCODE_CAPSLOCK;      case 0xBA: return SDL_SCANCODE_SEMICOLON;   case 0xBB: return SDL_SCANCODE_EQUALS;
    case 0xBC: return SDL_SCANCODE_COMMA;         case 0xBD: return SDL_SCANCODE_MINUS;       case 0xBE: return SDL_SCANCODE_PERIOD;
    case 0xBF: return SDL_SCANCODE_SLASH;         case 0xC0: return SDL_SCANCODE_GRAVE;       case 0xDB: return SDL_SCANCODE_LEFTBRACKET;
    case 0xDC: return SDL_SCANCODE_BACKSLASH;     case 0xDD: return SDL_SCANCODE_RIGHTBRACKET; case 0xDE: return SDL_SCANCODE_APOSTROPHE;
    default: return SDL_SCANCODE_UNKNOWN;
    }
}
SHORT GetAsyncKeyState(int vk) {
    Uint32 mb = g_mbtn;
    const volatile unsigned char *k = g_keys;
    int down;
    switch (vk) {
    case VK_LBUTTON: down = (mb & SDL_BUTTON_LMASK) != 0; break;
    case VK_RBUTTON: down = (mb & SDL_BUTTON_RMASK) != 0; break;
    case VK_MBUTTON: down = (mb & SDL_BUTTON_MMASK) != 0; break;
    case VK_XBUTTON1: down = (mb & SDL_BUTTON_X1MASK) != 0; break;
    case VK_XBUTTON2: down = (mb & SDL_BUTTON_X2MASK) != 0; break;
    case VK_SHIFT: down = k[SDL_SCANCODE_LSHIFT] || k[SDL_SCANCODE_RSHIFT]; break;
    case VK_CONTROL: down = k[SDL_SCANCODE_LCTRL] || k[SDL_SCANCODE_RCTRL]; break;
    case VK_MENU: down = k[SDL_SCANCODE_LALT] || k[SDL_SCANCODE_RALT]; break;
    default: { SDL_Scancode sc = vk_scancode(vk); down = sc != SDL_SCANCODE_UNKNOWN && k[sc]; }
    }
    return down ? (SHORT)0x8000 : 0;
}
/* the mouse camera's capture rule (see g_mouse_want above): SDL's relative mode hides the cursor and gives raw motion */
static void sdl_mouse_update(SDL_Window *w) {
    SDL_WindowFlags f = SDL_GetWindowFlags(w);
    int front = g_mouse_want && has_focus(w) && !(f & SDL_WINDOW_MINIMIZED);
    if (!front) g_mouse_grab = 0;
    else if (f & SDL_WINDOW_FULLSCREEN) g_mouse_grab = 1;
    if (!g_mouse_grab) { InterlockedExchange(&g_mdx, 0); InterlockedExchange(&g_mdy, 0); }
    if (g_mouse_clipped != g_mouse_grab) {
        if (!(f & SDL_WINDOW_HIDDEN)) SDL_SetWindowRelativeMouseMode(w, g_mouse_grab != 0);     /* a hidden test window has no pointer to take */
        g_mouse_clipped = g_mouse_grab;
        printf("display: mouse %s%c", g_mouse_grab ? "captured for the camera" : "released", 10);
    }
}
/* Test aid (Linux): WT_KBM_SCRIPT="<second>[+<duration>]:<input> ..." pushes synthetic SDL events into the window's queue,
 * so they take the path of real ones (key state, mouse capture, the mouse camera). <input> is a key name of controllers.ini
 * (W, SPACE, LSHIFT, ENTER, MOUSE1..MOUSE5: down at <second>, up after <duration>, default 0.15 s) or M<dx>,<dy> (mouse
 * movement of dx, dy counts every 10 ms for <duration>) or P<x>,<y> (the pointer moved to x, y of the window, in its units,
 * once). Seconds count from the window's creation; while it is set the window counts as focused.
 * Example: "60:MOUSE1 62+2:W 62+2:D 70+1:M20,0 75:ESC 80:P640,300". */
static void kbm_point(int x, int y) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = SDL_GetWindowID((SDL_Window *)g_hwnd); e.motion.x = (float)x; e.motion.y = (float)y;
    SDL_PushEvent(&e);
}
static void kbm_push(int vk, int down, int dx, int dy) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    SDL_WindowID wid = SDL_GetWindowID((SDL_Window *)g_hwnd);
    static const int mvk[5] = {VK_LBUTTON, VK_MBUTTON, VK_RBUTTON, VK_XBUTTON1, VK_XBUTTON2};     /* SDL_BUTTON_LEFT .. X2 = 1 .. 5 */
    int b = 0;
    for (int i = 0; i < 5; i++) if (vk == mvk[i]) b = i + 1;
    if (dx || dy) { e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = wid; e.motion.xrel = (float)dx; e.motion.yrel = (float)dy; }
    else if (b) { e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP; e.button.windowID = wid; e.button.button = (Uint8)b; e.button.down = down != 0; e.button.clicks = 1; }
    else { e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP; e.key.windowID = wid; e.key.scancode = vk_scancode(vk); e.key.down = down != 0; }
    SDL_PushEvent(&e);
}
static DWORD WINAPI kbm_script_thread(LPVOID arg) {
    static struct { double at, len; int vk, dx, dy, state, point; char name[16]; } st[512];
    const char *s = arg;
    int n = 0, used;
    while (n < 512) {
        char tok[40];
        if (sscanf(s, " %39s%n", tok, &used) < 1) break;
        s += used;
        double at = 0, len = 0.15;
        char what[16] = "";
        if (sscanf(tok, "%lf+%lf:%15s", &at, &len, what) < 3 && (len = 0.15, sscanf(tok, "%lf:%15s", &at, what) < 2)) { printf("kbm script: bad step %s%c", tok, 10); continue; }
        memset(&st[n], 0, sizeof st[n]);
        st[n].at = at; st[n].len = len; snprintf(st[n].name, sizeof st[n].name, "%s", what);
        if ((what[0] == 'P' || what[0] == 'p') && sscanf(what + 1, "%d,%d", &st[n].dx, &st[n].dy) == 2) st[n].point = 1;
        else if ((what[0] == 'M' || what[0] == 'm') && sscanf(what + 1, "%d,%d", &st[n].dx, &st[n].dy) == 2) { if (!st[n].dx && !st[n].dy) continue; }
        else if (!(st[n].vk = nnpad_key_vk(what)) || (st[n].vk > 6 && vk_scancode(st[n].vk) == SDL_SCANCODE_UNKNOWN)) { printf("kbm script: unknown input %s%c", what, 10); continue; }
        n++;
    }
    printf("kbm script: %d steps%c", n, 10);
    ULONGLONG t0 = GetTickCount64();
    for (int left = n; left; ) {
        double t = (double)(GetTickCount64() - t0) / 1000.0;
        left = 0;
        for (int i = 0; i < n; i++) {
            if (st[i].state == 2) continue;
            left++;
            if (!st[i].state && t >= st[i].at) { st[i].state = 1; printf("kbm script: t=%.2f s %s%c", t, st[i].name, 10); if (st[i].vk) kbm_push(st[i].vk, 1, 0, 0); }
            if (st[i].state == 1 && st[i].point) { kbm_point(st[i].dx, st[i].dy); st[i].state = 2; continue; }
            if (st[i].state == 1 && !st[i].vk) kbm_push(0, 0, st[i].dx, st[i].dy);
            if (st[i].state == 1 && t >= st[i].at + st[i].len) { st[i].state = 2; if (st[i].vk) kbm_push(st[i].vk, 0, 0, 0); }
        }
        fflush(stdout);
        Sleep(10);
    }
    return 0;
}
/* [witchtime] window / width / height changed in the PC menu (pcmenu.c): SDL's window calls are made on the window's thread, at
 * the event pushed here (borderless and fullscreen are both SDL's desktop fullscreen, as at the start). 1 = it will be done. */
static Uint32 g_apply_ev;
int display_window_apply(void) {
    SDL_Event e;
    if (!g_hwnd || (!g_apply_ev && !(g_apply_ev = SDL_RegisterEvents(1)))) return 0;
    memset(&e, 0, sizeof e); e.type = g_apply_ev;
    return SDL_PushEvent(&e);
}
void display_quit(void) { SDL_Event e; memset(&e, 0, sizeof e); e.type = SDL_EVENT_QUIT; SDL_PushEvent(&e); }      /* [witchtime] issues 212, 277, the PC menu's Quit row: as the window's close, on its thread */
/* the PC menu: the pointer in the window's pixels, as the window's motion events left it (synthetic ones too, as the key
 * state above); 0 = not known or not over the window */
static volatile LONG g_ptr_x = -1, g_ptr_y = -1;
int display_mouse_pixels(int *x, int *y) {
    SDL_Window *w = (SDL_Window *)g_hwnd;
    if (!w || !has_focus(w) || g_ptr_x < 0) return 0;
    float d = SDL_GetWindowPixelDensity(w);
    *x = (int)(g_ptr_x * d); *y = (int)(g_ptr_y * d);
    return 1;
}
static void window_apply(SDL_Window *w) {
    const GfxOptions *go = gfx_options();
    SDL_SetWindowFullscreen(w, go->window_mode != 0);
    if (!go->window_mode) SDL_SetWindowSize(w, go->width, go->height);
    int pw = 0, ph = 0;
    SDL_SyncWindow(w);                                   /* (waits for the compositor, at most about a second) */
    SDL_GetWindowSizeInPixels(w, &pw, &ph);
    client_size_update(w);
    printf("display: window %s, client %dx%d pixels now%c", go->window_mode ? "desktop fullscreen" : "windowed", pw, ph, 10);
}
#ifdef __APPLE__
/* [witchtime] macOS: App Nap. A program whose window is hidden or covered and that plays no sound gets its timers held
 * back by the system: the refresh clock's thread (vsync_thread) then woke up to 100 ms late, 24 fps in a Shibuya fight
 * that runs at 60 (a test run with WT_SHOW=0 and WT_AUDIO_MUTE=1; with the audio device open it did not happen). An
 * activity of the "user initiated, latency critical" kind, held for the whole run, tells the system not to. Through the
 * Objective-C runtime's C functions, declared here: its headers have a BOOL of their own. */
extern void *objc_getClass(const char *name);
extern void *sel_registerName(const char *name);
extern void objc_msgSend(void);
static void no_app_nap(void) {
    void *pi_class = objc_getClass("NSProcessInfo"), *str_class = objc_getClass("NSString");
    if (!pi_class || !str_class) return;
    void *pi = ((void *(*)(void *, void *))objc_msgSend)(pi_class, sel_registerName("processInfo"));
    void *reason = ((void *(*)(void *, void *, const char *))objc_msgSend)(str_class, sel_registerName("stringWithUTF8String:"), "the game is running");
    const uint64_t user_initiated = 0x00FFFFFFull, latency_critical = 0xFF00000000ull;      /* NSActivityUserInitiated | NSActivityLatencyCritical */
    void *activity = pi ? ((void *(*)(void *, void *, uint64_t, void *))objc_msgSend)(pi, sel_registerName("beginActivityWithOptions:reason:"), user_initiated | latency_critical, reason) : NULL;
    if (activity) ((void *(*)(void *, void *))objc_msgSend)(activity, sel_registerName("retain"));      /* never ended */
}
#endif
/* the window, made or taken over; then its events, one at a time (window_event). On Linux both on a thread of their own
 * (window_thread); on macOS on the program's first thread, the only one AppKit works on (display_init, display_main_wait) */
static SDL_Window *window_open(void) {
#ifdef __APPLE__
    no_app_nap();
    /* MoltenVK turns a Vulkan command buffer into Metal calls when it is submitted, on the submitting thread: 1.9 ms of the
     * render thread's 7 ms in a Shibuya fight frame. With this it does that on a thread of its own and vkQueueSubmit returns
     * at once (frame_rate = 120 on an M5 Pro: 118.7 -> 119.8 fps, the replay 4.1 -> 2.6 ms). Set to 1 by hand: as before. */
    if (!getenv("MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS")) _putenv_s("MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS", "0");
    {   /* macOS: SDL looks for the Vulkan loader in the system's folders only; Homebrew's is where plat_posix.c finds it too */
        const char *brew = getenv("HOMEBREW_PREFIX");
        const char *const dirs[] = { brew && *brew ? brew : "/opt/homebrew", "/usr/local" };
        for (int i = 0; i < 2 && !SDL_GetHint(SDL_HINT_VULKAN_LIBRARY); i++) {
            char path[MAX_PATH];
            snprintf(path, sizeof path, "%s/lib/libvulkan.1.dylib", dirs[i]);
            if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, path);
        }
    }
#endif
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) { printf("display: SDL video cannot start: %s%c", SDL_GetError(), 10); fflush(stdout); ExitProcess(5); }
    const GfxOptions *go = gfx_options();
    const char *show = getenv("WT_SHOW");
    int visible = show ? atoi(show) != 0 : 1;
    snprintf(g_title, sizeof g_title, "%s", getenv("WT_TITLE") ? getenv("WT_TITLE") : "Witch Time");
    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (go->window_mode ? SDL_WINDOW_FULLSCREEN : 0) | (visible ? 0 : SDL_WINDOW_HIDDEN);
    /* [witchtime] started by the Witch Time launcher (launcher/, through libwitchtime.so): the game takes over the launcher's
     * window, so building and playing happen in one window. The launcher has let go of it (no renderer of its own left). */
    SDL_Window *w = (SDL_Window *)SDL_GetPointerProperty(SDL_GetGlobalProperties(), "witchtime.window", NULL);
    if (w) {
        SDL_SetWindowTitle(w, g_title);
        window_apply(w);
        if (visible) SDL_ShowWindow(w);
    } else {
        w = SDL_CreateWindow(g_title, go->width, go->height, flags);
        if (w && visible && go->window_mode) SDL_SyncWindow(w);      /* Wayland: the compositor's fullscreen size before the first swapchain */
    }
    if (!w) { printf("display: the window cannot be made: %s%c", SDL_GetError(), 10); fflush(stdout); ExitProcess(5); }
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(w, &pw, &ph);
    client_size_update(w);
    printf("display: window %s, client %dx%d pixels (SDL %s video%s)%c", go->window_mode ? "desktop fullscreen" : "windowed", pw, ph,
           SDL_GetCurrentVideoDriver(), visible ? "" : ", hidden (WT_SHOW=0)", 10);
    {   /* [witchtime] aspect_ratio = auto: the window's shape; borderless / fullscreen: the monitor's (the window may not have its size yet) */
        const SDL_DisplayMode *dm = go->window_mode ? SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(w)) : NULL;
        gfx_aspect_window(dm ? dm->w : pw, dm ? dm->h : ph);
    }
    g_hwnd = (HWND)w;
    InterlockedExchange(&g_ready, 1);
    { const char *ks = getenv("WT_KBM_SCRIPT"); if (ks && ks[0]) { g_kbm_test = 1; CreateThread(NULL, 0, kbm_script_thread, (LPVOID)ks, 0, NULL); } }
    return w;
}
#ifdef __ANDROID__
/* [witchtime] A foldable folded or unfolded: the window's new shape goes to the game (game_shim_eh.c game_aspect_want), which
 * crops to it and makes its scene targets again. Once the size has held for 400 ms (a fold sends several; the system bars hide
 * after the window is made), when it differs from the shape asked for last by 1 % or more and fits the window textures made at
 * the start (RECOMPS_ASPECT_MAX, the app's for a phone with a hinge; wider stays letterboxed). */
__declspec(dllimport) extern volatile float game_aspect, game_aspect_want;
static volatile int g_shape_w, g_shape_h;
static ULONGLONG g_shape_t;
static void shape_poll(void) {
    static float amax = -1.0f;
    const char *e = getenv("RECOMPS_ASPECT");
    float start = e && atof(e) > 0.0 ? (float)atof(e) : 16.0f / 9.0f;
    if (amax < 0.0f) { const char *m = getenv("RECOMPS_ASPECT_MAX"); amax = m && atof(m) > 0.0 ? (atof(m) > start ? (float)atof(m) : start) : 0.0f; }
    if (amax == 0.0f || !g_shape_w || !g_shape_h || GetTickCount64() - g_shape_t < 400) return;
    float a = (float)g_shape_w / (float)g_shape_h, cur = game_aspect_want > 0.0f ? game_aspect_want : game_aspect > 0.0f ? game_aspect : start;
    int w = g_shape_w, h = g_shape_h;
    g_shape_w = 0;
    if (fabsf(a / cur - 1.0f) < 0.01f) return;
    if (a > amax * 1.001f) { printf("display: the window is %dx%d, wider than the game's window was made for (%.3f): letterboxed\n", w, h, amax); return; }
    if (fabsf(a / (16.0f / 9.0f) - 1.0f) < 0.01f) a = 16.0f / 9.0f;
    game_aspect_want = a;
    printf("display: the window is %dx%d: the game's screen becomes %.4f (width / height)\n", w, h, a);
}
#endif
static void window_event(SDL_Window *w, const SDL_Event *ev) {
    static float fx, fy;
    SDL_Event e = *ev;
    {
#ifdef __ANDROID__
        if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED && e.window.data1 > 0 && e.window.data2 > 0) { g_shape_w = e.window.data1; g_shape_h = e.window.data2; g_shape_t = GetTickCount64(); }
#endif
        if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || e.type == SDL_EVENT_WINDOW_RESIZED || e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED ||
            e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN || e.type == SDL_EVENT_WINDOW_MAXIMIZED ||
            e.type == SDL_EVENT_WINDOW_RESTORED) client_size_update(w);
        if ((e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) && e.key.scancode < SDL_SCANCODE_COUNT) g_keys[e.key.scancode] = e.key.down;
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) __atomic_fetch_or(&g_mbtn, SDL_BUTTON_MASK(e.button.button), __ATOMIC_SEQ_CST);
        if (e.type == SDL_EVENT_MOUSE_BUTTON_UP) __atomic_fetch_and(&g_mbtn, ~SDL_BUTTON_MASK(e.button.button), __ATOMIC_SEQ_CST);
        if (e.type == SDL_EVENT_MOUSE_WHEEL && e.wheel.y != 0.0f) InterlockedAdd(&g_mwheel, (LONG)(e.wheel.y * 120.0f));
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) { memset((void *)g_keys, 0, sizeof g_keys); g_mbtn = 0; }      /* nothing stays held */
        if (e.type == SDL_EVENT_MOUSE_MOTION && !g_mouse_grab) { g_ptr_x = (LONG)e.motion.x; g_ptr_y = (LONG)e.motion.y; }      /* (a captured pointer has no place) */
        if (e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) g_ptr_x = g_ptr_y = -1;
        if (e.type == SDL_EVENT_MOUSE_MOTION && g_mouse_grab) {
            fx += e.motion.xrel; fy += e.motion.yrel;         /* whole pixels to the camera, the rest kept */
            int dx = (int)fx, dy = (int)fy;
            fx -= (float)dx; fy -= (float)dy;
            InterlockedAdd(&g_mdx, dx); InterlockedAdd(&g_mdy, dy);
        }
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && g_mouse_want && !g_mouse_grab && has_focus(w)) {
            g_mouse_grab = 1;                        /* the capturing click is not the game's (display_mouse_hold) */
            InterlockedExchange(&g_mouse_hold, 1);
            sdl_mouse_update(w);
        }
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE && g_mouse_grab && !(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN)) {
            g_mouse_grab = 0;
            sdl_mouse_update(w);
        }
        if (g_apply_ev && e.type == g_apply_ev) { window_apply(w); return; }
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {   /* as WM_CLOSE: nn::oe decides */
            printf("\nwindow closed by the user after %lld frames (SDL event 0x%x)\n", (long long)g_frames, (unsigned)e.type);
            { extern volatile LONG g_display_close; InterlockedExchange(&g_display_close, 1); }
            if (!oe_exit_request()) report_and_exit(0);
        }
    }
}
#ifdef __APPLE__
/* macOS: the window's events while the program's first thread waits for the thread `t` (boot.c, in place of
 * WaitForSingleObject): WAIT_OBJECT_0 when it has ended, WAIT_TIMEOUT after `ms` */
DWORD display_main_wait(HANDLE t, DWORD ms) {
    SDL_Window *w = (SDL_Window *)g_hwnd;
    ULONGLONG end = GetTickCount64() + ms;
    while (WaitForSingleObject(t, 0) != WAIT_OBJECT_0) {
        if (ms != INFINITE && GetTickCount64() >= end) return WAIT_TIMEOUT;
        SDL_Event e;
        int got = SDL_WaitEventTimeout(&e, 20);
        sdl_mouse_update(w);
        if (got) window_event(w, &e);
    }
    return WAIT_OBJECT_0;
}
#else
static DWORD WINAPI window_thread(LPVOID arg) {
    (void)arg;
    SDL_Window *w = window_open();
    for (;;) {
        SDL_Event e;
        int got = SDL_WaitEventTimeout(&e, 20);
        sdl_mouse_update(w);                         /* also when display_mouse_want changed (nnhid.c, any thread) */
        if (got) window_event(w, &e);
#ifdef __ANDROID__
        shape_poll();
#endif
    }
    return 0;
}
#endif
#endif

/* Signals the guest's vsync event 60 times per second. */
static DWORD WINAPI vsync_thread(LPVOID arg) {
    (void)arg;
    LARGE_INTEGER next;
    QueryPerformanceCounter(&next);
    if (!old_pacing()) {
        LARGE_INTEGER t0 = next, now;
        LONG64 n = 0;
        HANDLE timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        int lock_tried = 0;
        LONG64 vb_last = 0;
        LONG relock_k = 0;                                                     /* finding 122: the lock a vblank gap took away, to be taken again */
        LONG64 relock_vb = 0;
        LARGE_INTEGER relock_t = {0};
        /* Finding 125. An RX 9070 player's 240 Hz panel measured 240.32 Hz at start and 236.01 at exit (variable refresh
         * suspected): under the lock the game ran ~1.7 % slow while the sound plays in real time, and the cinematics' lip
         * sync drifted. The lock's speed (ticks per second of real time) is checked over every 5 s; with vsync = auto,
         * outside 60 +-1.1 % our own clock takes over, and the lock is taken again once the vblanks come at the rate it was
         * taken at (+-0.3 %), at most 3 drops per run. vsync = display keeps the lock and says so once. */
        LONG64 dr_n = 0, dr_vb = 0;
        LARGE_INTEGER dr_t = {0}, dr_vt = {0};
        double lock_hz = 0;
        LONG drift_k = 0;                                                      /* the lock drift took away, to be taken again */
        int drift_said = 0;
        pace_options();
        display_perf_thread();
        for (;;) {
            {   /* frame generation's cap (display_fg_cap) came or went: the clock goes on from now at the new rate */
                LONG cap = g_pace_cap;
                int want = cap > 0 && cap < g_pace_base ? (int)cap : g_pace_base;
                if (want != g_pace_hz) {
                    printf("display: frame generation: the game is released %d times a second (frame_rate %d)%s%c", want, g_pace_base,
                           want < g_pace_base ? ": two presents a game frame through a present mode that waits for the display, which shows at most twice this" : ": the cap is off", 10);
                    g_pace_hz = game_pace_hz = want; t0.QuadPart = 0; dr_t.QuadPart = 0;      /* (dr_t: the drift check's 5 s would mix the two rates) */
                }
            }
            if (g_pace_want && !lock_tried && g_vb_state == 2) {                  /* session 14: the refresh is measured: lock to it or not */
                lock_tried = 1;
                int k = pace_try_lock();
                if (k) { vb_last = g_vb_count; lock_hz = (double)g_freq.QuadPart / g_vb_period; InterlockedExchange(&g_lock_k, k); }
            }
            if (g_pace_want && !lock_tried && g_vb_state == -1) { lock_tried = 1; printf("display: no vblank source: our own %d Hz clock%c", g_pace_hz, 10); }
            if (g_lock_k) {
                LONG64 k0 = g_lock_k, k = k0, vb_target, vc, vq;      /* k0: the lock's own (against frame_rate), k: with frame generation's cap */
                if (g_pace_hz < g_pace_base && g_vb_period > 0) {      /* frame generation's cap: as many refreshes a game frame as the cap allows */
                    LONG64 kc = (LONG64)((double)g_freq.QuadPart / g_vb_period / (double)g_pace_hz + 0.5);
                    if (kc > k) k = kc;
                }
                vb_target = vb_last + k;
                int timeouts = 0;
                double period;
                AcquireSRWLockExclusive(&g_vb_lock);
                while (g_vb_count < vb_target && timeouts < 5) if (!SleepConditionVariableSRW(&g_vb_cv, &g_vb_lock, 20, 0)) timeouts++;
                vc = g_vb_count; vq = g_vb_qpc; period = g_vb_period;
                ReleaseSRWLockExclusive(&g_vb_lock);
                if (vc < vb_target) {                                              /* no vblank for 100 ms (display off, mode change, a stall): our clock goes on */
                    InterlockedExchange(&g_lock_k, 0);
                    QueryPerformanceCounter(&now);
                    t0.QuadPart = now.QuadPart - n * g_freq.QuadPart / g_pace_hz;
                    /* finding 122: not for the rest of the run (a player's RX 560 lost it once, 1,200 frames in, and ran 59.79 Hz
                     * against our 60.000 Hz clock from there): it is taken again after a second of regular vblanks */
                    relock_k = (LONG)k0; relock_vb = vc; relock_t = now;
                    dr_t.QuadPart = 0;                                             /* finding 125: a new 5 s window once locked again */
                    if (InterlockedIncrement64(&g_lock_drops) <= 20)
                        printf("display: no vblank for 100 ms: display lock off, our own %d Hz clock goes on until the vblanks are regular again%c", g_pace_hz, 10);
                    continue;
                }
                LONG64 extra = (vc - vb_target) / k;                               /* whole game frames this thread slept through */
                vb_last = vb_target + extra * k;
                precise_wait_until(vq - (LONGLONG)((double)(vc - vb_last) * period) + (LONGLONG)(period * g_lock_phase), timer);
                if (extra) InterlockedExchangeAdd64(&g_vsync_late, extra);
                n += 1 + extra;
                t0.QuadPart = 0;
                QueryPerformanceCounter(&now);                                     /* finding 125: the lock's speed against real time */
                if (!dr_t.QuadPart) { dr_t = now; dr_n = n; }
                else if (now.QuadPart - dr_t.QuadPart >= 5 * g_freq.QuadPart) {
                    double fps = (double)(n - dr_n) * (double)g_freq.QuadPart / (double)(now.QuadPart - dr_t.QuadPart), off = fps / (double)g_pace_hz - 1.0;
                    dr_t = now; dr_n = n;
                    int out = off < -0.011 || off > 0.011;
                    if (out && !g_pace_auto) {
                        if (!drift_said) printf("display: vsync = display: the game ran at %.3f frames per second under the display lock over the last 5 s (%+.2f %% against %d; refresh %.3f Hz at the lock, %.3f now): the lock stays; vsync = auto would change to our own %d.000 Hz clock%c",
                                                fps, off * 100.0, g_pace_hz, lock_hz, (double)g_freq.QuadPart / g_vb_period, g_pace_hz, 10);
                        drift_said = 1;
                    } else if (out) {
                        LONG64 d = InterlockedIncrement64(&g_drift_drops);
                        InterlockedExchange(&g_lock_k, 0);
                        drift_k = d < 3 ? (LONG)k0 : 0;
                        dr_vb = g_vb_count; dr_vt = now; dr_t.QuadPart = 0;
                        printf("display: the game ran at %.3f frames per second under the display lock over the last 5 s (%+.2f %% against %d; refresh %.3f Hz at the lock, %.3f now): not within 1.1 %% (a variable refresh rate?): our own %d.000 Hz clock paces the game %s%c",
                               fps, off * 100.0, g_pace_hz, lock_hz, (double)g_freq.QuadPart / g_vb_period, g_pace_hz, drift_k ? "until the vblanks come at the lock's rate again" : "for the rest of the run (3 drops)", 10);
                    }
                }
            } else {
            if (!t0.QuadPart) { QueryPerformanceCounter(&now); t0.QuadPart = now.QuadPart - n * g_freq.QuadPart / g_pace_hz; }
            LONGLONG target = t0.QuadPart + (n + 1) * g_freq.QuadPart / g_pace_hz;       /* no accumulated rounding */
            precise_wait_until(target, timer);
            QueryPerformanceCounter(&now);
            LONG64 passed = (now.QuadPart - t0.QuadPart) * g_pace_hz / g_freq.QuadPart;   /* >= n + 1; more when this thread was kept off the CPU */
            if (passed < n + 1) passed = n + 1;
            if (passed > n + 1) InterlockedExchangeAdd64(&g_vsync_late, passed - (n + 1));
            n = passed;
            if (relock_k && now.QuadPart - relock_t.QuadPart >= g_freq.QuadPart) {      /* finding 122: a second since the gap or the last look */
                LONG64 vcount;
                double per;
                AcquireSRWLockExclusive(&g_vb_lock);
                vcount = g_vb_count; per = g_vb_period;
                ReleaseSRWLockExclusive(&g_vb_lock);
                double expect = per > 0 ? (double)(now.QuadPart - relock_t.QuadPart) / per : 0;
                if (expect > 0 && (double)(vcount - relock_vb) >= expect * 0.9) {      /* the vblanks came at the rate measured at start: lock again */
                    vb_last = vcount;
                    InterlockedExchange(&g_lock_k, relock_k);
                    if (InterlockedIncrement64(&g_lock_relocks) <= 20)
                        printf("display: the vblanks are regular again: display lock on (%ld refreshes per game frame)%c", (long)relock_k, 10);
                    relock_k = 0;
                } else { relock_vb = vcount; relock_t = now; }
            }
            if (drift_k && now.QuadPart - dr_vt.QuadPart >= 5 * g_freq.QuadPart) {      /* finding 125: 5 s since the drop or the last look */
                LONG64 vcount;
                AcquireSRWLockExclusive(&g_vb_lock);
                vcount = g_vb_count;
                ReleaseSRWLockExclusive(&g_vb_lock);
                double hz = (double)(vcount - dr_vb) * (double)g_freq.QuadPart / (double)(now.QuadPart - dr_vt.QuadPart), off = hz / drift_k / (double)g_pace_base - 1.0;      /* (drift_k is against frame_rate, as pace_try_lock took it) */
                if (hz > lock_hz * 0.997 && hz < lock_hz * 1.003 && off > -0.011 && off < 0.011) {      /* the vblanks come at the lock's rate again */
                    vb_last = vcount;
                    InterlockedExchange(&g_lock_k, drift_k);
                    InterlockedIncrement64(&g_drift_relocks);
                    printf("display: the vblanks came at %.3f Hz over the last 5 s (%.3f at the lock): display lock on again (%ld refreshes per game frame)%c", hz, lock_hz, (long)drift_k, 10);
                    drift_k = 0;
                } else { dr_vb = vcount; dr_vt = now; }
            }
            }
            {   /* [Recomps#1] the guest's vsync event at 60 per second whatever the tick rate (its VSync Count Thread counts them) */
                static LONG64 sig60 = -1;
                LONG64 c60 = g_pace_hz > 60 ? n * 60 / g_pace_hz : n;
                if (g_vsync_event && c60 != sig60) { os_signal_event(g_vsync_event); InterlockedIncrement64(&g_vsync_signals); }
                sig60 = c60;
            }
            AcquireSRWLockExclusive(&g_vsync_lock);
            { LARGE_INTEGER tq; QueryPerformanceCounter(&tq); g_tick_at[n & 15] = tq.QuadPart; }      /* L1: when this tick was given */
            InterlockedExchange64(&g_vsync_n, n);
            ReleaseSRWLockExclusive(&g_vsync_lock);
            { LONG64 dt = g_defer_target; if (dt && n >= dt) nvn_front_post_present_flush(); }      /* session 14: the frame kept for this tick goes to the window now */
            WakeAllConditionVariable(&g_vsync_cv);
            vsync_test_key(g_pace_hz);
        }
    }
    for (;;) {
        next.QuadPart += g_freq.QuadPart / 60;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        LONGLONG ms = (next.QuadPart - now.QuadPart) * 1000 / g_freq.QuadPart;
        if (ms > 0) Sleep((DWORD)ms); else next = now;
        if (g_vsync_event) { os_signal_event(g_vsync_event); InterlockedIncrement64(&g_vsync_signals); }
        vsync_test_key(60);
    }
}
/* hz: the calls a second (the paced loop's frame_rate, the old loop's 60), so the seconds stay seconds */
static void vsync_test_key(int hz) {
    {
        /* Test aid: WT_AUTOKEY=<letter>,<first second>,<every n seconds> presses a key now and then, so a run without a person can get
         * past "press any button". Only while this window is the foreground window, so the key never reaches another program. */
        static int key = -1, first, every, tick, down;
        if (key == -1) {
            const char *e = getenv("WT_AUTOKEY");
            key = 0;
            if (e && e[0]) { key = e[0]; first = 30; every = 5; sscanf(e + 1, ",%d,%d", &first, &every); if (every < 1) every = 1; }
        }
        int hold = (hz + 7) / 8;                     /* about 133 ms, 8 ticks at 60 */
        tick++;
        if (key && down && tick - down >= hold) { keybd_event((BYTE)key, 0, KEYEVENTF_KEYUP, 0); down = 0; }
        else if (key && !down && tick >= first * hz && (tick - first * hz) % (every * hz) == 0 && ((tick % (10 * hz) == 0 ? (void)printf("display: test key wanted, window foreground: %d%c", GetForegroundWindow() == g_hwnd, 10) : (void)0), 1) && (GetForegroundWindow() == g_hwnd || (SetForegroundWindow(g_hwnd), GetForegroundWindow() == g_hwnd))) { keybd_event((BYTE)key, 0, 0, 0); down = tick; printf("display: test key %c pressed at frame tick %d%c", key, tick, 10); }
    }
}

void hitch_init(void); void hitch_pacing(int on);      /* hitch.c: WT_HITCH */
void display_init(void) {
#ifdef _WIN32
    dpi_aware_init();                                /* [Recomps#1] finding 131: before the first window */
#endif
    QueryPerformanceFrequency(&g_freq);
    /* P3 round 3: the console's waits with a time-out (nn::os::TimedWaitEvent, TimedReceiveMessageQueue, timed condition
     * variables: os_threads.c, SleepConditionVariableCS with whole milliseconds) end at the time asked for. At the
     * default Windows timer period they ended at the next 15.6 ms tick, so a thread that polls with a 1 ms time-out ran
     * 64 times per second: the movie player's two feed threads delivered one sample per tick and its pre-roll loop
     * (125 x 10 ms, holding the player's mutex) ran out every time (1.3 s, main thread blocked).
     * WT_TIMER_PERIOD=<ms> (default 1; 0 = leave the system default). */
    { const char *e = getenv("WT_TIMER_PERIOD"); int ms = e ? atoi(e) : 1; if (ms > 0) { MMRESULT r = timeBeginPeriod((UINT)ms); printf("display: system timer period %d ms requested (%s)%c", ms, r == TIMERR_NOERROR ? "ok" : "refused", 10); } }
    hitch_init();
#ifdef __APPLE__
    window_open();                                   /* macOS: on this thread, the program's first (window_open) */
#else
    CreateThread(NULL, 0, window_thread, NULL, 0, NULL);
#endif
    while (!g_ready) Sleep(1);
    nvn_gl_start(g_hwnd);
    speed_init();
    if (!g_lockstep && !old_pacing()) CreateThread(NULL, 0, vblank_thread, NULL, 0, NULL);      /* session 14: the display's vblanks, timed */
    if (!g_lockstep) CreateThread(NULL, 0, vsync_thread, NULL, 0, NULL);
    { void nvn_vk_selftest_hook(void); nvn_vk_selftest_hook(); }      /* nvn_vk.c: WT_RENDERER=vk WT_VK_SELFTEST=<frames>, then exit (plan\phases\V1_vulkan.md, M1) */
}

/* Called after every presented frame (nvn_gl.c has already put it in the window): holds the caller to 60 Hz. */
static volatile LONG g_interval = 1;         /* nvnWindowSetPresentInterval: display refreshes per presented frame (0 = do not wait) */
void display_set_interval(int n) { InterlockedExchange(&g_interval, n < 0 ? 0 : n > 5 ? 5 : n); }
int display_interval(void) { return (int)g_interval; }
/* [Recomps#1] the interval the pacing uses: above 60 fps the lifted frame-rate patch asks for 0 (do not wait) at every
 * present; when display.c paces at frame_rate (g_pace_base > 60) that is one of its ticks */
static LONG64 eff_interval(void) { LONG iv = g_interval; return iv ? iv : g_pace_base > 60 ? 1 : 0; }      /* (g_pace_base: frame generation's cap to 60 keeps the game's above-60 mode) */
/* The next tick due after `prev` for present interval `iv`. At g_pace_hz == 60, `iv` is in 60 Hz ticks (1 = 60, 2 = 30,
 * 4 = 15 fps). At other rates: iv == 1 is one tick of g_pace_hz (frame_rate); iv == 2 is 60 Hz above 60 (the spider
 * ride's exact-step scene eva142: 60 single steps/s at any frame_rate, game_shim_eh.c h_fps_mode_set) or 30 Hz below 60
 * (the console's 30 fps 2-pass mode); iv >= 3 keeps the console's 60 / iv Hz cadence (e.g. mode 2 = 15 fps). Above 60 vs
 * below is frame_rate's (g_pace_base): frame generation's cap (60 .. frame_rate) changes only the tick rate. */
static LONG64 next_due_tick(LONG64 prev, LONG64 iv) {
    if ((g_pace_hz == 60 && g_pace_base == 60) || iv <= 1) return prev + iv;
    LONG64 hz = iv == 2 ? (g_pace_base > 60 ? 60 : 30) : 60 / iv;
    if (hz < 1) hz = 1;
    if (hz >= g_pace_hz) return prev + 1;
    LONG64 c = prev * hz / g_pace_hz + 1;
    return (c * g_pace_hz + hz - 1) / hz;
}
void nvn_pf_pace(LONG64 ticks);            /* nvn_gl.c: timing scopes */
/* WT_CLOCKSTAT=1: per 600 presented frames, the real time, the vsync signals sent, the refreshes the game counted
 * (600 = one step per presented frame) and the refreshes this thread slept through. */
static LONG64 g_cs_steps, g_cs_hist[4];      /* game steps (1 + refreshes skipped) and the histogram of "refreshes counted since the last present" 0, 1, 2, 3+ */
/* nvn_gl.c, at nvnWindowAcquireTexture: the game's window object is the index pointer - 0x30; + 0x138 = refreshes its
 * VSync Count Thread has counted, + 0x140 = the count at its previous present. Right after this call the game computes
 * steps = max(count - last, 1) and then stores last = count. */
void display_clock_sample(uint64_t index_ptr) {
    if (index_ptr) g_wnd_count_addr = index_ptr - 0x30 + 0x138;      /* session 13 (track V): known at normal speed too, for the wait below */
    if (!g_clockstat || !index_ptr) return;
    uint64_t count = rd64(index_ptr - 0x30 + 0x138), last = rd64(index_ptr - 0x30 + 0x140);
    LONG64 d = (LONG64)(count - last);
    g_cs_steps += d > 1 ? d : 1;
    g_cs_hist[d <= 0 ? 0 : d >= 3 ? 3 : d]++;
}
static void clock_stat(LONG64 n, LARGE_INTEGER now) {
    static LARGE_INTEGER t_last; static LONG64 sig_last, late_last, steps_last, h_last[4];
    if (!g_clockstat || n % 600) return;
    LONG64 sig = g_vsync_signals, late = g_vsync_late;
    if (t_last.QuadPart) printf("clock: frames %lld-%lld real %.3f s, vsync signals %lld (%.2f Hz), game steps %lld = %.2f s of match time, refreshes counted between presents 0:%lld 1:%lld 2:%lld 3+:%lld, slept through by the vsync thread %lld%c", (long long)(n - 600), (long long)n,
        (double)(now.QuadPart - t_last.QuadPart) / (double)g_freq.QuadPart, (long long)(sig - sig_last), (double)(sig - sig_last) * (double)g_freq.QuadPart / (double)(now.QuadPart - t_last.QuadPart), (long long)(g_cs_steps - steps_last), (double)(g_cs_steps - steps_last) / 60.0,
        (long long)(g_cs_hist[0] - h_last[0]), (long long)(g_cs_hist[1] - h_last[1]), (long long)(g_cs_hist[2] - h_last[2]), (long long)(g_cs_hist[3] - h_last[3]), (long long)(late - late_last), 10);
    t_last = now; sig_last = sig; late_last = late; steps_last = g_cs_steps; memcpy(h_last, g_cs_hist, sizeof h_last);
}
void pcmenu_perf(int fps, double ms, int fg);              /* pcmenu.c: the performance overlay's numbers */
/* Frame generation's pictures (nvn_vk_fg.c, render thread, one per generated picture sent to the window). The game's
 * frames count its own presents only, so with frame generation on the overlay showed the same number as with it off;
 * it now also shows what reaches the screen. */
static volatile LONG g_fg_pics;
void display_fg_picture(void) { InterlockedIncrement(&g_fg_pics); }
static void perf_second(LONG64 frames, double ms) {        /* once a second: the overlay, its log line (frame_time_overlay = on) */
    int fg = (int)InterlockedExchange(&g_fg_pics, 0);      /* (counted off every second, so turning the overlay on shows one second's) */
    if (!gfx_options()->overlay || !frames) return;
    if (fg) printf("frame-time: %.2f ms per frame over the last second (%lld frames; on screen with frame generation %lld)\n", ms, (long long)frames, (long long)frames + fg);
    else printf("frame-time: %.2f ms per frame over the last second (%lld frames)\n", ms, (long long)frames);
    pcmenu_perf((int)frames, ms, fg);
}
/* New pacing, part 1 (nvnQueuePresentTexture, after the frame is in the window): decides the refresh that shows it. */
static void frame_queued(void) {
    static LARGE_INTEGER second_start;
    static LONG64 second_frames;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!second_start.QuadPart) second_start = now;
    LONG64 n = InterlockedIncrement64(&g_frames);
    second_frames++;
    {   /* session 14: the game's thread on the performance cores (set once), and where it is seen at each present */
        static DWORD tid;
        if (tid != GetCurrentThreadId()) { tid = GetCurrentThreadId(); display_perf_thread(); }
        if (g_pc_n > 0) { g_pc_frames++; if (g_cpu_class[GetCurrentProcessorNumber() & 255] < g_class_max) g_pc_frames_slow++; }
    }
    if (InterlockedExchange(&g_planned, 0)) {                      /* session 14: decided before the present (display_present_plan) */
        LONG64 held = InterlockedExchange64(&g_hold_ticks, 0);
        if (held) nvn_pf_pace(held);                               /* the hold of the finished frame is pacing time (it replaces the wait after the present) */
    } else {
    LONG64 at = g_vsync_n + 1, iv = eff_interval(), due = iv ? next_due_tick(g_latch, iv) : g_vsync_n;
    if (!iv) at = g_vsync_n;                                       /* interval 0: shown at once, nobody waits */
    else if (at < due) at = due;
    g_latch = at;
    InterlockedExchange(&g_latch_pending, iv != 0);
    }
    clock_stat(n, now);
    {   /* TEST ONLY, WT_FRAMELOG=<k>: a line "frame-mark: <n>" every k presented frames, to place log events in game frames */
        static int every = -1;
        if (every < 0) { const char *e = getenv("WT_FRAMELOG"); every = e ? atoi(e) : 0; }
        if (every > 0 && n % every == 0) printf("frame-mark: %lld%c", (long long)n, 10);
        g_prof15_frame = n;                                                              /* prof15.c (WT_PROF15, test only): presented frames, to turn CPU time into ms per frame */
    }
    if ((now.QuadPart - second_start.QuadPart) >= g_freq.QuadPart) {
        char title[160];
        if (g_lockstep) printf("speed: frame %lld, %lld frames presented in the last %.2f s (%.1f per second)%c", (long long)n, (long long)second_frames,
                               (double)(now.QuadPart - second_start.QuadPart) / (double)g_freq.QuadPart, (double)second_frames * (double)g_freq.QuadPart / (double)(now.QuadPart - second_start.QuadPart), 10);
        perf_second(second_frames, second_frames ? (double)(now.QuadPart - second_start.QuadPart) * 1000.0 / (double)g_freq.QuadPart / (double)second_frames : 0.0);
        if (gfx_options()->overlay && second_frames) {       /* track O: frame_time_overlay = on */
            double ms = (double)(now.QuadPart - second_start.QuadPart) * 1000.0 / (double)g_freq.QuadPart / (double)second_frames;
            snprintf(title, sizeof title, "%s - frame %lld - %lld fps - %.2f ms per frame", g_title, (long long)n, (long long)second_frames, ms);
        } else
        snprintf(title, sizeof title, "%s - frame %lld - %lld fps", g_title, (long long)n, (long long)second_frames);
        SetWindowTextA(g_hwnd, title);
        second_frames = 0;
        second_start = now;
    }
}
/* ---- Track L1 (input latency), 2026-10-14.
 * (1) WT_L1=1, TEST ONLY: per presented game frame, on the host's clock: the game's release from its wait for the window
 *     texture (display_wait_refresh), player 1's pad poll (nnhid.c), the present call (display_present_plan), the frame
 *     READY on the render thread (recorded and submitted: display_present_defer), vkQueuePresentKHR (display_present_done)
 *     and the display's vblank that follows it (the "shown" model of session 14: the first refresh that can show it).
 *     Percentiles over fight frames at exit (`l1-stage:` lines); `l1-press:` / `l1-after:` lines for every new press of
 *     player 1 in a fight (the injected press of the sequence) with the next presents.
 * (2) latency = normal | low | lowest (graphics.ini; WT_LATENCY=0|1|2 or the names wins):
 *     low: the game is released from its wait LATER than the tick, by D = tick period - (largest release-to-ready time of
 *          the last 64 frames + margin), so that it reads the pad as late as the frame can still be ready for the next
 *          tick; the present stays at the tick (display lock and cadence unchanged). The refresh count the game reads is
 *          the same (the tick was given; only the moment the game goes on moves), so its logic steps do not change.
 *          A late frame that had been delayed sets D to 0 for 60 frames (one late without a delay is not ours). WT_LATENCY_MARGIN=<ms> (default 2.0).
 *     lowest: low + the frame is presented as soon as it is ready (no hold for the tick, as vsync = off does). */
static int g_lat_mode = -1, g_l1 = -1;
static double g_lat_margin = 3.0;
static volatile LONG g_lat_backoff;
static LONG64 g_lat_r[256];                  /* release -> ready of the last 256 frames (QPC ticks) */
static LONG64 g_lat_near;                    /* round 2: frames ready less than 2 ms before their tick while delayed */
static volatile LONG g_lat_ri;
static volatile LONG64 g_lat_release, g_lat_d_sum, g_lat_d_n, g_lat_waits, g_lat_last_d, g_lat_backoffs;
int gfx_latency(void);                       /* gfx_options.c: graphics.ini latency = normal 0 | low 1 | lowest 2 */
int latency_mode(void) {
    if (g_lat_mode < 0) {
        const char *e = getenv("WT_LATENCY"), *m = getenv("WT_LATENCY_MARGIN");
        g_lat_mode = e ? (!_stricmp(e, "lowest") ? 2 : !_stricmp(e, "low") ? 1 : !_stricmp(e, "normal") ? 0 : atoi(e)) : gfx_latency();
        if (g_lat_mode < 0 || g_lat_mode > 2) g_lat_mode = 0;
        if (m && atof(m) >= 0.0) g_lat_margin = atof(m);
        g_l1 = getenv("WT_L1") && atoi(getenv("WT_L1"));
        printf("display: latency = %s%s (margin %.1f ms)%c", g_lat_mode == 2 ? "lowest" : g_lat_mode == 1 ? "low" : "normal",
               g_lat_mode ? ": the game is released late in the frame so that it reads the pad just in time for the next tick" : "", g_lat_margin, 10);
    }
    return g_lat_mode;
}
typedef struct { LONG64 release, poll, call, ready, qp, shown, n, fight_ticks; int polls, press; } L1Frame;
static L1Frame g_l1_ring[64], g_l1_cur;
static volatile LONG64 g_l1_wr, g_l1_rd;
static volatile LONG64 g_l1_poll_qpc, g_l1_polls, g_l1_ticks;
static volatile LONG g_l1_press;             /* a new press was seen at a poll since the last present call */
static LONG64 g_l1_press_qpc, g_l1_press_left, g_l1_press_n;
#define L1_BINS 1000                         /* 0.1 ms bins up to 100 ms */
#define L1_ST 7
static LONG64 g_l1_hist[L1_ST][L1_BINS + 1], g_l1_cnt[L1_ST];
static double g_l1_sum[L1_ST], g_l1_max[L1_ST];
static const char *const k_l1_name[L1_ST] = {"release -> poll", "poll -> present call", "present call -> ready (render thread)", "ready -> vkQueuePresentKHR (hold)",
                                             "vkQueuePresentKHR -> next vblank", "poll -> next vblank after the present (TOTAL of our pipeline)", "tick -> release (latency mode delay)"};
static void l1_add(int k, LONG64 a, LONG64 b) {
    if (!a || !b) return;
    double ms = (double)(b - a) * 1000.0 / (double)g_freq.QuadPart;
    if (ms < 0) return;
    int bin = (int)(ms * 10.0); if (bin > L1_BINS) bin = L1_BINS;
    g_l1_hist[k][bin]++; g_l1_cnt[k]++; g_l1_sum[k] += ms; if (ms > g_l1_max[k]) g_l1_max[k] = ms;
}
static volatile LONG g_l1_trace_left, g_l1_trace_done;
static LONG64 g_l1_trace_t0;
int display_l1_trace(void) { return g_l1_trace_left > 0; }
double display_l1_ms(void) { LARGE_INTEGER n; QueryPerformanceCounter(&n); return (double)(n.QuadPart - g_l1_trace_t0) * 1000.0 / (double)g_freq.QuadPart; }
void display_l1_poll(uint64_t buttons, long long fight_ticks, long long poll) {
    static uint64_t prev;
    LARGE_INTEGER now;
    latency_mode();
    QueryPerformanceCounter(&now);
    g_l1_poll_qpc = now.QuadPart; g_l1_polls++; g_l1_ticks = fight_ticks;
    if (g_l1_trace_left > 0) printf("l1-trace: %+8.2f %-26s POLL player 1 buttons %llx, fight ticks %lld%c", display_l1_ms(), "(poll)", (unsigned long long)buttons, fight_ticks, 10);
    if (g_l1 && fight_ticks > 0 && buttons && !(prev & buttons)) {
        unsigned long nvn_front_present_tid(void);
        printf("l1-press: window refresh count %llu; player 1 poll %lld (fight-frame ticks %lld, presented frames %lld, poll thread %lu, presenting thread %lu): buttons %llx, %.2f ms after the game's release%c", (unsigned long long)(g_wnd_count_addr ? rd64(g_wnd_count_addr) : 0), poll, fight_ticks, (long long)g_frames, GetCurrentThreadId(), nvn_front_present_tid(),
               (unsigned long long)buttons, g_lat_release ? (double)(now.QuadPart - g_lat_release) * 1000.0 / (double)g_freq.QuadPart : -1.0, 10);
        g_l1_press_qpc = now.QuadPart; g_l1_press_left = 6; g_l1_press_n = 0;
        if (!g_l1_trace_done && getenv("WT_L1_TRACE")) { g_l1_trace_done = 1; g_l1_trace_t0 = now.QuadPart; InterlockedExchange(&g_l1_trace_left, 7); }
        InterlockedExchange(&g_l1_press, 1);
    }
    prev = buttons;
}
/* L1 early present (nvn_gl.c l1_early_present): called at the start of the game's wait for the window texture. Also counts
 * the game's submissions between that wait and its present (must be 0 for the early present to show the whole picture). */
static volatile LONG g_l1_waited, g_l1_subs_now;
static LONG64 g_l1_chk_frames, g_l1_chk_bad, g_l1_chk_subs, g_l1_early_skips;
static int g_l1_early = -1;
int display_l1_early(void) {
    if (g_l1_early < 0) { const char *e = getenv("WT_L1_EARLY"); latency_mode(); g_l1_early = e && atoi(e) != 0;      /* TEST ONLY: 1 game submission comes after the wait in every frame (l1-submit), so the picture is NOT complete there */ printf("display: early present %s%c", g_l1_early ? "ON: the picture the game finished before its wait goes to the window at the tick it waits for" : "off", 10); }
    g_l1_subs_now = 0;
    InterlockedExchange(&g_l1_waited, 1);
    return g_l1_early;
}
int display_l1_pipe_default(void) { return 1; }      /* L1 round 4: pipe ON by default (coordinator 2026-10-14); WT_L1_PIPE=0 = the old path */
void display_l1_submit(void) { if (g_l1_waited) InterlockedIncrement(&g_l1_subs_now); }
void display_l1_early_skip(void) { g_l1_early_skips++; }
/* game thread, display_present_plan */
static void l1_plan(int late) {
    if (g_l1_trace_left > 0) { printf("l1-trace: %+8.2f present call planned (frames left %ld)%c", display_l1_ms(), (long)g_l1_trace_left, 10); InterlockedDecrement(&g_l1_trace_left); }
    if (InterlockedExchange(&g_l1_waited, 0)) { g_l1_chk_frames++; if (g_l1_subs_now) { g_l1_chk_bad++; g_l1_chk_subs += g_l1_subs_now; } }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (late && g_lat_mode > 0) { InterlockedExchange(&g_lat_backoff, 300); g_lat_backoffs++; }      /* round 2: ANY late frame: no delay for 300 frames (a spike tends to come with others) */
    L1Frame f;
    memset(&f, 0, sizeof f);
    f.release = g_lat_release; f.poll = g_l1_poll_qpc; f.call = now.QuadPart; f.n = g_frames + 1; f.polls = (int)InterlockedExchange64(&g_l1_polls, 0); f.fight_ticks = g_l1_ticks;
    f.press = InterlockedExchange(&g_l1_press, 0);
    if (f.poll && f.poll < f.release) f.poll = 0;                  /* no poll since the release: the frame did not read the pad after it */
    g_l1_ring[g_l1_wr & 63] = f;
    InterlockedIncrement64(&g_l1_wr);
}
/* render thread, display_present_defer: the frame is recorded and submitted */
static void l1_ready(LONG64 tgt) {
    int late = 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_l1_wr - g_l1_rd > 4) g_l1_rd = g_l1_wr - 1;               /* lost step (first-run screen, a movie): resynchronise */
    if (g_l1_rd >= g_l1_wr) { memset(&g_l1_cur, 0, sizeof g_l1_cur); return; }
    g_l1_cur = g_l1_ring[g_l1_rd & 63];
    InterlockedIncrement64(&g_l1_rd);
    g_l1_cur.ready = now.QuadPart;
    (void)late;
    if (g_lat_mode > 0 && tgt && g_lat_last_d > 0) {      /* round 2: a NEAR miss of a delayed frame (ready < 2 ms before its tick): no delay for 120 frames */
        LONG64 n = g_vsync_n, t = g_tick_at[n & 15];
        double per = g_lock_k ? (double)g_lock_k * g_vb_period : (double)g_freq.QuadPart / (double)g_pace_hz;
        if (t && (double)t + (double)(tgt - n) * per - (double)now.QuadPart < 2.0 * (double)g_freq.QuadPart / 1000.0) { if (g_lat_backoff < 120) InterlockedExchange(&g_lat_backoff, 120); g_lat_near++; }
    }
    if (g_l1_cur.release && now.QuadPart > g_l1_cur.release && now.QuadPart - g_l1_cur.release < g_freq.QuadPart / 10) {
        LONG i = InterlockedIncrement(&g_lat_ri);
        g_lat_r[i & 255] = now.QuadPart - g_l1_cur.release;
    }
}
/* render thread, display_present_done: vkQueuePresentKHR returned; shown = QPC of the vblank after it */
static void l1_done(int fight, LONG64 shown) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    L1Frame *f = &g_l1_cur;
    if (!f->call) return;
    f->qp = now.QuadPart; f->shown = shown;
    if (fight && g_l1) {
        l1_add(0, f->release, f->poll); l1_add(1, f->poll, f->call); l1_add(2, f->call, f->ready); l1_add(3, f->ready, f->qp); l1_add(4, f->qp, f->shown); l1_add(5, f->poll, f->shown);
    }
    if (g_l1 && g_l1_press_left > 0) {
        double fq = (double)g_freq.QuadPart / 1000.0, p = (double)g_l1_press_qpc;
        printf("l1-after: present %lld after the press poll (game frame %lld, fight ticks %lld, polls %d%s): release %+.2f, poll %+.2f, present call %+.2f, ready %+.2f, vkQueuePresentKHR %+.2f, next vblank %+.2f ms%c",
               (long long)g_l1_press_n, (long long)f->n, (long long)f->fight_ticks, f->polls, f->press ? ", THE PRESS POLL" : "", ((double)f->release - p) / fq, f->poll ? ((double)f->poll - p) / fq : -999.0,
               ((double)f->call - p) / fq, ((double)f->ready - p) / fq, ((double)f->qp - p) / fq, ((double)f->shown - p) / fq, 10);
        if (f->press || g_l1_press_n) { g_l1_press_n++; g_l1_press_left--; }
    }
    f->call = 0;
}
/* game thread, end of display_wait_refresh (normal speed): latency = low / lowest delays the release */
static void lat_release(void) {
    static HANDLE timer;
    LARGE_INTEGER now;
    latency_mode();
    if (g_lat_mode > 0 && !g_lockstep) {
        LONG64 n = g_vsync_n, t = g_tick_at[n & 15];
        double per = g_lock_k ? (double)g_lock_k * g_vb_period : (double)g_freq.QuadPart / (double)g_pace_hz;
        g_lat_last_d = 0;
        if (g_lat_backoff > 0) InterlockedDecrement(&g_lat_backoff);
        else if (t && n == g_latch && g_lat_ri >= 256) {
            LONG64 mx = 0;
            for (int i = 0; i < 256; i++) if (g_lat_r[i] > mx) mx = g_lat_r[i];
            double d = per - (double)mx - g_lat_margin * (double)g_freq.QuadPart / 1000.0, dmax = per - 4.0 * (double)g_freq.QuadPart / 1000.0;
            if (d > dmax) d = dmax;
            if (d > (double)g_freq.QuadPart / 2000.0) {
                if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002, TIMER_ALL_ACCESS);
                precise_wait_until(t + (LONG64)d, timer);
                g_lat_d_sum += (LONG64)d; g_lat_d_n++; g_lat_last_d = (LONG64)d;
            }
        }
        g_lat_waits++;
    }
    QueryPerformanceCounter(&now);
    g_lat_release = now.QuadPart;
    if (g_l1 && g_tick_at[g_vsync_n & 15]) l1_add(6, g_tick_at[g_vsync_n & 15], now.QuadPart);
}
static void l1_report(FILE *out) {
    latency_mode();
    fprintf(out, "l1-submit: frames whose present followed a wait for the window texture: %lld; of them with submissions of the game BETWEEN the wait and the present: %lld (%lld submissions)%s; early presents used by the game's present: %lld\n", (long long)g_l1_chk_frames, (long long)g_l1_chk_bad, (long long)g_l1_chk_subs,
            g_l1_chk_bad ? " (an early present would miss them)" : " (the picture is complete when the wait begins)", (long long)g_l1_early_skips);
    { void nvn_l1_report(FILE *out); nvn_l1_report(out); }
    if (g_lat_mode) fprintf(out, "l1: latency = %s: release delayed in %lld of %lld waits, mean delay %.2f ms, late frames (then 300 frames without) %lld, near misses (then 120 without) %lld\n", g_lat_mode == 2 ? "lowest" : "low", (long long)g_lat_d_n, (long long)g_lat_waits,
                            g_lat_d_n ? (double)g_lat_d_sum / (double)g_lat_d_n * 1000.0 / (double)g_freq.QuadPart : 0.0, (long long)g_lat_backoffs, (long long)g_lat_near);
    if (!g_l1) return;
    for (int k = 0; k < L1_ST; k++) {
        if (!g_l1_cnt[k]) continue;
        double q[4] = {0.5, 0.95, 0.99, 0}; double v[3] = {0, 0, 0};
        for (int j = 0; j < 3; j++) { LONG64 want = (LONG64)(q[j] * (double)g_l1_cnt[k]), acc = 0; for (int b = 0; b <= L1_BINS; b++) { acc += g_l1_hist[k][b]; if (acc > want) { v[j] = (b + 0.5) / 10.0; break; } } }
        fprintf(out, "l1-stage: %-62s fight frames %6lld: mean %6.2f ms, median %6.2f, 95 %% %6.2f, 99 %% %6.2f, max %6.2f\n", k_l1_name[k], (long long)g_l1_cnt[k], g_l1_sum[k] / (double)g_l1_cnt[k], v[0], v[1], v[2], g_l1_max[k]);
    }
}

/* Session 14, game thread, BEFORE the present job goes to the render thread (Vulkan only; OpenGL keeps the path above):
 * the refresh that shows this frame, by the same rule as frame_queued, and whether the present is held for it. A frame
 * queued before the tick it is due at (on time) is held until that tick; a late one is presented at once.
 * Issue 257: and the game goes on at once after a late frame. It used to wait for the tick after its present, as behind
 * a display with vsync and two buffers, so a game thread that needs a little more than n ticks per frame got n + 1: the
 * ride of Chapter 1 at 60 with a game thread made 14 ms slower (20 ms a frame) ran at 30.0 fps, 15.5 ms of every frame
 * asleep here, and runs at 50 now; a 13 ms frame at frame_rate 120 took two ticks, 60 fps. The next frame is due one
 * interval after the tick this one missed, so a game that is fast again is back on the ticks at once. B3 steps by real
 * time, not by ticks: the ride moved the player 1185 / 1196 / 1190 units in 15 s at 30 (before), 50 (now) and a steady
 * 60 fps. WT_PACE_LATE=0: as before. */
void display_present_plan(int vulkan) {
    if (!vulkan || old_pacing()) return;
    pace_options();
    LONG64 now_n = g_vsync_n, iv = eff_interval(), prev = g_latch, due = iv ? next_due_tick(prev, iv) : now_n, at = now_n + 1;
    LONG64 span = due - prev;
    int on_time = iv && now_n < due && due - now_n <= (span > 6 ? span + 2 : 6);
    static int late_go = -1;
    if (late_go < 0) late_go = !(getenv("WT_PACE_LATE") && !atoi(getenv("WT_PACE_LATE")));
    if (!iv) at = now_n;
    else if (at < due) at = due;
    else if (late_go && now_n >= due) at = now_n;      /* issue 257: a late frame does not wait for one more tick (see the comment above) */
    g_latch = at;
    InterlockedExchange(&g_latch_pending, iv != 0);
    if (iv && !on_time) g_hold_late++;
    l1_plan(iv && !on_time && now_n > due);      /* L1 (a frame queued after the tick it was due at = late) */
    InterlockedExchange64(&g_hold_target, on_time && g_hold_on && !g_hold_ext_off && !g_lockstep ? at : 0);
    InterlockedExchange(&g_planned, 1);
}
/* Render thread, at the place of vkQueuePresentKHR. Returns 1 when the finished frame is to be KEPT for the tick decided
 * above: the render thread then does not call vkQueuePresentKHR and does not wait either (it goes on serving the game's
 * other threads); the vsync thread posts the job that presents it at the tick (nvn_front_post_present_flush).
 * First form of this session (runs s14pB / s14pC): the render thread SLEPT here until the tick, with the game's thread
 * standing inside its present call: measured WORSE than before (2.2-4.8 % of the fight frames on screen for 3-4 refreshes
 * against 1.8 %, CPU time of every game thread up by 40 %): the game was held where it does not expect to wait.
 * Now the game's thread returns from its present at once and waits where it always did (the window texture's sync). */
static volatile LONG64 g_defer_target;                 /* a finished frame is kept on the render thread for this tick */
void nvn_front_post_present_flush(void);               /* nvn_gl.c: the kept present, as a job of the render thread */
int display_present_defer(void) {
    { static DWORD tid; if (tid != GetCurrentThreadId()) { tid = GetCurrentThreadId(); display_perf_thread(); } }      /* the render thread: performance cores */
    LONG64 tgt = InterlockedExchange64(&g_hold_target, 0);
    l1_ready(tgt);
    if (!tgt || g_vsync_n >= tgt) return 0;
    InterlockedExchange64(&g_defer_target, tgt);
    g_hold_n++;
    return 1;
}
/* Render thread, after it has stored the kept present: 1 = the tick came meanwhile, present now. (The vsync thread looks
 * at g_defer_target AFTER it has published the tick, this looks at the tick AFTER the target is set: one of the two sees it.) */
double display_refresh_hz(void) { return g_vb_state == 2 && g_vb_period > 0 ? (double)g_freq.QuadPart / g_vb_period : 0.0; }      /* [witchtime] nvn_vk_fg.c: the display's measured rate, 0 = not known */
/* nvn_vk_fg.c, render thread, every frame: frame generation's cap on the game's rate (0: none). With a present mode that waits
 * for the display (fifo) every game frame is two presents, so above half the refresh the generator stood aside. The cap is
 * never under 60 (nvn_vk_fg.c gives 0 below a 120 Hz display): 60 exact steps a second (eva142) and the 2-pass cadence stay.
 * The vsync thread takes the new rate at its next tick. Returns the rate the game is released at now. */
int display_fg_cap(int hz) { if (hz && hz < 60) hz = 0; if (g_pace_cap != hz) InterlockedExchange(&g_pace_cap, hz); return g_pace_hz; }
int display_present_due(void) { LONG64 t = g_defer_target; return t && g_vsync_n >= t; }
void display_present_flushed(void) { InterlockedExchange64(&g_defer_target, 0); }
/* Render thread, right after vkQueuePresentKHR (wall-clock duration of that call in ms).
 * When an external limiter (RTSS), driver VSync override, or FIFO swapchain makes vkQueuePresentKHR block for a refresh
 * despite MAILBOX being requested, deferring presents into g_pend[0] causes the next frame to flush the kept present and
 * then present itself back-to-back (~28-33 ms followed by ~2-4 ms). Detect sustained blocking and pause the kept-present
 * hold until vkQueuePresentKHR becomes non-blocking again. */
void display_present_time_ms(double ms) {
    if (g_hold_forced || !g_hold_on || g_lockstep) return;
    if (ms >= 4.0) {
        g_hold_fast_streak = 0;
        if (!g_hold_ext_off && ++g_hold_slow_streak >= 16) {
            InterlockedExchange(&g_hold_ext_off, 1);
            printf("display: vkQueuePresentKHR blocked %.1f ms on 16 consecutive frames (external limiter, driver vsync, or FIFO): disabling kept-present hold to prevent double-blocking%c", ms, 10);
            fflush(stdout);
        }
    } else if (ms < 2.0) {
        g_hold_slow_streak = 0;
        if (g_hold_ext_off && ++g_hold_fast_streak >= 60) {
            InterlockedExchange(&g_hold_ext_off, 0);
            printf("display: vkQueuePresentKHR is non-blocking again: re-enabling kept-present hold%c", 10);
            fflush(stdout);
        }
    } else {
        g_hold_slow_streak = 0;
        g_hold_fast_streak = 0;
    }
}
/* Render thread, right after vkQueuePresentKHR returned: what the screen gets (see the comment at the top). */
static void pace_stat_line(FILE *out, const char *what, int i, int since) {
    LONG64 n = g_ps[i].n - (since ? g_ps_last[i].n : 0), h[PS_HIST];
    double sum = g_ps[i].sum - (since ? g_ps_last[i].sum : 0), sum2 = g_ps[i].sum2 - (since ? g_ps_last[i].sum2 : 0);
    if (n < 2) return;
    for (int k = 0; k < PS_HIST; k++) h[k] = g_ps[i].hist[k] - (since ? g_ps_last[i].hist[k] : 0);
    double mean = sum / (double)n, var = sum2 / (double)n - mean * mean, per = g_vb_period * 1000.0 / (double)g_freq.QuadPart;
    LONG64 mode = 0;
    for (int k = 1; k < PS_HIST; k++) if (h[k] > h[mode]) mode = k;
    fprintf(out, "display-timing: %s: %lld frames; on screen for 0 / 1 / 2 / 3 / 4 / 5+ refreshes (%.2f ms each): %lld / %lld / %lld / %lld / %lld / %lld = %.2f %% of the frames NOT on screen for the usual %lld; time between presents: mean %.3f ms, standard deviation %.3f ms%s",
            what, (long long)n, per, (long long)h[0], (long long)h[1], (long long)h[2], (long long)h[3], (long long)h[4], (long long)h[5], 100.0 * (double)(n - h[mode]) / (double)n, (long long)mode, mean, var > 0 ? sqrt(var) : 0.0, since ? "" : "");
    if (!since) fprintf(out, ", shortest %.2f, longest %.2f ms", g_ps[i].mn, g_ps[i].mx);
    fputc(10, out);
}
void display_present_done(int fight) {
    static int stat = -1;
    LARGE_INTEGER now;
    if (g_vb_state != 2 || g_lockstep) return;
    if (stat < 0) stat = getenv("WT_PACESTAT") && atoi(getenv("WT_PACESTAT"));
    QueryPerformanceCounter(&now);
    AcquireSRWLockShared(&g_vb_lock);
    LONG64 vc = g_vb_count, vq = g_vb_qpc;
    double period = g_vb_period;
    ReleaseSRWLockShared(&g_vb_lock);
    double since = (double)(now.QuadPart - vq) / period;          /* refreshes since the last vblank seen (more than 1: the vblank thread is behind) */
    LONG64 whole = since > 0 ? (LONG64)since : 0, shown = vc + whole + 1;      /* the vblank after this present */
    int ph = (int)((since - (double)whole) * 10.0);
    g_ps_phase[ph < 0 ? 0 : ph > 9 ? 9 : ph]++;
    if (g_ps_prev_qpc) {
        LONG64 refs = shown - g_ps_prev_vb;                         /* the PREVIOUS frame was on screen from its vblank to this one's */
        double ms = (double)(now.QuadPart - g_ps_prev_qpc) * 1000.0 / (double)g_freq.QuadPart;
        {   /* Round 16 (P3 section 15), WT_LATELOG=1 (test): one line per fight frame that was not on screen for exactly
             * 2 refreshes, with the presented-frame number the hitch lines use ("hitch: frame N"), so that every late frame
             * can be given its cause. Frames 100 ms or more apart are NOT in the display-timing counts (the test above):
             * they are printed here as well, marked. */
            static int ll = -1;
            static LONG64 n_long;
            if (ll < 0) ll = getenv("WT_LATELOG") && atoi(getenv("WT_LATELOG"));
            if (fight && ms >= 100.0) n_long++;
            if (ll && fight && (refs != 2 || ms >= 100.0))
                printf("display-late: the frame shown before presented frame %lld was on screen for %lld refreshes; %.1f ms between the two presents%s\n", (long long)g_prof15_frame, (long long)refs, ms,
                       ms >= 100.0 ? " (100 ms or more: NOT counted in the display-timing lines)" : "");
        }
        if (ms < 100.0) for (int i = 0; i <= (fight ? 1 : 0); i++) {
            g_ps[i].n++; g_ps[i].hist[refs < 0 ? 0 : refs >= PS_HIST ? PS_HIST - 1 : refs]++; g_ps[i].sum += ms; g_ps[i].sum2 += ms * ms;
            if (g_ps[i].n == 1 || ms < g_ps[i].mn) g_ps[i].mn = ms;
            if (ms > g_ps[i].mx) g_ps[i].mx = ms;
        }
    }
    g_ps_prev_vb = shown; g_ps_prev_qpc = now.QuadPart;
    l1_done(fight, vq + (LONG64)((double)(whole + 1) * period));      /* L1: the vblank after this present */
    if (stat && g_ps[0].n && g_ps[0].n % 600 == 0 && g_ps[0].n != g_ps_last[0].n) {
        pace_stat_line(stdout, "last 600 frames", 0, 1);
        if (g_ps[1].n - g_ps_last[1].n > 300) pace_stat_line(stdout, "fight frames among them", 1, 1);
        memcpy(g_ps_last, g_ps, sizeof g_ps);
    }
}
/* New pacing, part 2: holds the caller until the refresh that shows the last queued frame. Returns 1 if it waited. */
int display_wait_refresh(void) {
    if (old_pacing() || !InterlockedExchange(&g_latch_pending, 0)) return 0;
    if (g_vsync_n >= g_latch) return 0;
    if (g_lockstep) {                                              /* WT_SPEED: see the comment at g_speed */
        static LONG64 due;                                         /* wall-clock time of the next refresh (QPC ticks) */
        LARGE_INTEGER a, now;
        QueryPerformanceCounter(&a);
        while (g_vsync_n < g_latch) {
            if (g_speed > 0) {
                LONGLONG step = (LONGLONG)((double)g_freq.QuadPart / (60.0 * g_speed));
                if (!due) due = a.QuadPart;
                due += step;
                QueryPerformanceCounter(&now);
                if (now.QuadPart - due > 4 * step) due = now.QuadPart;      /* far behind (a load): do not run to catch up */
                while (now.QuadPart < due) {
                    LONGLONG left = due - now.QuadPart;
                    if (left * 1000 > 2 * g_freq.QuadPart) Sleep(1); else YieldProcessor();
                    QueryPerformanceCounter(&now);
                }
            }
            uint64_t ca = g_wnd_count_addr, c0 = ca ? rd64(ca) : 0;
            AcquireSRWLockExclusive(&g_vsync_lock);
            g_vsync_n++;
            ReleaseSRWLockExclusive(&g_vsync_lock);
            if (g_vsync_event) { os_signal_event(g_vsync_event); InterlockedIncrement64(&g_vsync_signals); }
            if (ca) {                                              /* wait until the game's VSync Count Thread has counted it */
                LARGE_INTEGER t0, t1;
                QueryPerformanceCounter(&t0);
                while (rd64(ca) == c0) {
                    QueryPerformanceCounter(&t1);
                    if ((t1.QuadPart - t0.QuadPart) * 1000 > 100 * g_freq.QuadPart) { printf("display: speed mode: the game did not count a refresh within 100 ms%c", 10); break; }
                    Sleep(0);
                }
            }
        }
        return 1;
    }
    LARGE_INTEGER a, b;
    QueryPerformanceCounter(&a);
    hitch_pacing(1);
    /* Track V session 13 (the owner's microstutter at a steady 60 fps): the game steps its logic by the refreshes its own
     * VSync Count Thread has COUNTED when the window texture is acquired right after this wait (steps = max(count - last, 1)). That thread is woken by the same signal as this wait, so the main thread could read the count
     * before the refresh was counted: 0 this frame, 2 the next = one frame with a doubled step at a perfect 60 fps
     * (R0_determinism.md measured 104 / 559 / 20 polls with 0 / 1 / 2 steps at normal speed). Here: after the refresh, wait
     * (at most 3 ms, yielding) until the count has advanced by the refreshes that passed during this wait.
     * OFF by default (WT_PACE_COUNTWAIT=1 turns it on): measured in two quiet runs of three fights each (tp0 / tp1) it
     * did not change the frames over 18 ms and the doubled steps were 17 against 10 in 14,000 frames: not shown to matter. */
    static int cw = -1;
    if (cw < 0) cw = getenv("WT_PACE_COUNTWAIT") && atoi(getenv("WT_PACE_COUNTWAIT"));
    uint64_t ca = cw ? g_wnd_count_addr : 0, c0 = ca ? rd64(ca) : 0;
    LONG64 n0;
    AcquireSRWLockExclusive(&g_vsync_lock);
    n0 = g_vsync_n;
    while (g_vsync_n < g_latch) SleepConditionVariableSRW(&g_vsync_cv, &g_vsync_lock, 100, 0);
    n0 = g_vsync_n - n0;
    ReleaseSRWLockExclusive(&g_vsync_lock);
    if (ca && n0 > 0) {
        LARGE_INTEGER t0, t1;
        static LONG64 waited, timed_out;
        QueryPerformanceCounter(&t0);
        while (rd64(ca) - c0 < (uint64_t)n0) {
            QueryPerformanceCounter(&t1);
            if ((t1.QuadPart - t0.QuadPart) * 1000 > 3 * g_freq.QuadPart) { if (timed_out++ < 5) printf("display: the game had not counted the refresh 3 ms after it (count wait)%c", 10); break; }
            Sleep(0);
            waited++;
        }
    }
    lat_release();                                         /* L1: latency = low / lowest; the release time */
    hitch_pacing(0);
    QueryPerformanceCounter(&b);
    nvn_pf_pace(b.QuadPart - a.QuadPart);
    return 1;
}
/* Before a present: a frame queued earlier that nobody waited for (a caller that does not wait on the window sync). */
void display_before_present(void) {
    static int said;
    if (old_pacing() || !g_latch_pending) return;
    if (!said) { said = 1; printf("display: a present without a wait on the window texture's sync: held at the next present instead%c", 10); }
    display_wait_refresh();
}
void display_pace(void) {
    static LARGE_INTEGER next, second_start;
    static LONG64 second_frames;
    LARGE_INTEGER now;
    if (!old_pacing()) { frame_queued(); return; }
    QueryPerformanceCounter(&now);
    if (!next.QuadPart) { next = now; second_start = now; }
    LONG64 n = InterlockedIncrement64(&g_frames);
    second_frames++;
    clock_stat(n, now);
    next.QuadPart += g_freq.QuadPart * g_interval / 60;
    /* P3: wait until `next` exactly. Sleep(ms) cut the wait to whole milliseconds and, at the default 15.6 ms timer period,
     * could overshoot by a frame; a frame that came late was then followed by frames shown early (up to 100 ms of debt).
     * Now: a high-resolution waitable timer up to 0.5 ms before the deadline, then a spin; a late frame may be made up for
     * by at most one refresh interval, as a display that missed a refresh shows the next frame at the next one. */
    LONGLONG left = next.QuadPart - now.QuadPart, frame_ticks = g_freq.QuadPart * (g_interval ? g_interval : 1) / 60;
    if (!g_interval) next = now;
    else if (left > 0) {
        static HANDLE timer;
        LARGE_INTEGER after;
        hitch_pacing(1);
        if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        precise_wait_until(next.QuadPart, timer);
        QueryPerformanceCounter(&after);
        hitch_pacing(0);
        nvn_pf_pace(after.QuadPart - now.QuadPart);
    } else if (-left > frame_ticks) next.QuadPart = now.QuadPart - frame_ticks;
    if ((now.QuadPart - second_start.QuadPart) >= g_freq.QuadPart) {
        char title[160];
        perf_second(second_frames, second_frames ? (double)(now.QuadPart - second_start.QuadPart) * 1000.0 / (double)g_freq.QuadPart / (double)second_frames : 0.0);
        if (gfx_options()->overlay && second_frames) {
            double ms = (double)(now.QuadPart - second_start.QuadPart) * 1000.0 / (double)g_freq.QuadPart / (double)second_frames;
            snprintf(title, sizeof title, "%s - frame %lld - %lld fps - %.2f ms per frame", g_title, (long long)n, (long long)second_frames, ms);
        } else
        snprintf(title, sizeof title, "%s - frame %lld - %lld fps", g_title, (long long)n, (long long)second_frames);
        SetWindowTextA(g_hwnd, title);
        second_frames = 0;
        second_start = now;
    }
}

void display_report(FILE *out) {
    fprintf(out, "\ndisplay: %lld frames presented\n", (long long)g_frames);
    fprintf(out, "display: %s; %lld vsync signals, %lld refreshes slept through by the vsync thread\n", old_pacing() ? "old pacing (WT_OLD_PACING=1: two clocks)" : "one refresh clock", (long long)g_vsync_signals, (long long)g_vsync_late);
    if (g_pc_n > 0) fprintf(out, "display: the game's thread was on an EFFICIENCY core at %lld of %lld presents (%s)\n", (long long)g_pc_frames_slow, (long long)g_pc_frames, g_pc_on ? "performance cores asked for" : "WT_PCORES=0: left to the system");
    if (g_vb_state == 2) {
        fprintf(out, "display: refresh %.3f Hz measured; %s (ticks for %d fps); presents held for their tick %lld, late frames presented at once %lld; display lock lost after a vblank gap %lld times, taken again %lld times; dropped because the refresh drifted %lld times, taken again %lld times\n", (double)g_freq.QuadPart / g_vb_period,
                g_lock_k ? "DISPLAY LOCK (the tick is the display's vblank)" : "our own clock", g_pace_hz, (long long)g_hold_n, (long long)g_hold_late, (long long)g_lock_drops, (long long)g_lock_relocks,
                (long long)g_drift_drops, (long long)g_drift_relocks);
        pace_stat_line(out, "all frames", 0, 0);
        pace_stat_line(out, "fight frames", 1, 0);
        fprintf(out, "display-timing: presents by tenth of a refresh after the vblank before them: %lld %lld %lld %lld %lld %lld %lld %lld %lld %lld\n", (long long)g_ps_phase[0], (long long)g_ps_phase[1], (long long)g_ps_phase[2], (long long)g_ps_phase[3],
                (long long)g_ps_phase[4], (long long)g_ps_phase[5], (long long)g_ps_phase[6], (long long)g_ps_phase[7], (long long)g_ps_phase[8], (long long)g_ps_phase[9]);
    } else {                                               /* no vblank measured (macOS, a hidden window): the ticks are the program's clock */
        fprintf(out, "display: our own clock (ticks for %d fps); presents held for their tick %lld, late frames presented at once %lld\n", g_pace_hz, (long long)g_hold_n, (long long)g_hold_late);
        pace_stat_line(out, "all frames", 0, 0);
        pace_stat_line(out, "fight frames", 1, 0);
    }
    l1_report(out);
    nvn_gl_report(out);
}

/* ---- nn::vi: one display, one layer; the native window is an opaque token for NVN */
static uint8_t g_display_token[16], g_layer_token[16], g_native_window_token[16];
static void vi_OpenDefaultDisplay(Ctx *c) { wr64(A0, (uint64_t)(uintptr_t)g_display_token); RET(0); }
static void vi_CreateLayer(Ctx *c) { wr64(A0, (uint64_t)(uintptr_t)g_layer_token); RET(0); }
static void vi_GetNativeWindow(Ctx *c) { wr64(A0, (uint64_t)(uintptr_t)g_native_window_token); RET(0); }
static void nothing(Ctx *c) { (void)c; }

static const ImportDef vi_imports[] = {
    {"_ZN2nn2vi10InitializeEv", nothing},
    {"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", vi_OpenDefaultDisplay},
    {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", vi_CreateLayer},
    {"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", vi_GetNativeWindow},
};

void register_display_imports(void) {
    register_imports(vi_imports, (int)(sizeof vi_imports / sizeof vi_imports[0]));
}
