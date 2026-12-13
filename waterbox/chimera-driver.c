/* chimera-driver.c - QEMU's main() for a Chimera core.
 *
 * Copied into extern/qemu/system/ by waterbox/apply-patches.sh; patch 0001
 * links it into qemu-system-x86_64 in place of system/main.c, in both
 * builds:
 *
 * - the native reference (a program for the build machine), where main()
 *   reads the same files the sandbox is given from a folder, runs a number
 *   of frames and writes what the test scripts compare;
 * - the guest build (core.wbx, run by miniBox), where main() does nothing
 *   and Chimera calls the exports below.
 *
 * The machine is an x86 PC: one processor on TCG (QEMU's software CPU), a
 * VGA card, a PS/2 keyboard and mouse, an IDE hard disk, one CD drive (two
 * when the project has a disc for the second), a floppy drive, the PC
 * speaker, a Sound Blaster 16 with an OPL3 (or, as the sound setting says,
 * the OPL3 alone, an AC97 or Intel HD Audio), and SeaBIOS. Its clock is the
 * instruction count (-icount): every instruction costs 2^shift ns of machine
 * time and nothing reads the host's clock, so a frame is a fixed slice of the
 * machine's time, 1/60 s, and the same inputs give the same frames.
 *
 * Built on the xemu core's ui/xemu-waterbox.c (the frame loop, the warp
 * governor, the state stream), which is QEMU in the same sandbox.
 */

#include "qemu/osdep.h"
#include "qemu/main-loop.h"
#include "qemu/timer.h"
#include "qemu/thread.h"
#include "system/system.h"
#include "system/runstate.h"
#include "system/replay.h"
#include "system/cpus.h"
#include "qemu/seqlock.h"
#include "system/cpu-timers-internal.h"
#include "system/ram_addr.h"
#include "hw/core/cpu.h"
#include "ui/console.h"
#include "ui/surface.h"
#include "ui/input.h"
#include "migration/qemu-file.h"
#include "migration/savevm.h"
#include "io/channel-file.h"
#include "io/channel-buffer.h"
#include "qapi/error.h"
#include "qobject/qdict.h"
#include "block/block-global-state.h"
#include "block/block_int.h"
#include "system/block-backend.h"
#include "qemu-main.h"
#include "standard-headers/linux/input-event-codes.h"

#include "waterbox_settings.h"
#include "waterbox_slots.h"

#include <locale.h>
#ifndef CHIMERA_GUEST
#include <sys/prctl.h>
#endif
#include <sched.h>

int (*qemu_main)(void);

/* exec/tb-flush.h, declared here: that header wants the target's own
 * headers, and this file is built like system/main.c, for no target */
void tb_flush__exclusive_or_serial(void);
/* system/ramblock.h and system/ramlist.h, declared for the same reason */
RAMBlock *qemu_ram_block_by_name(const char *name);
void *qemu_ram_get_host_addr(const RAMBlock *rb);
ram_addr_t qemu_ram_get_used_length(const RAMBlock *rb);
const char *qemu_ram_get_idstr(const RAMBlock *rb);
typedef int (RAMBlockIterFunc)(RAMBlock *rb, void *opaque);
int qemu_ram_foreach_block(RAMBlockIterFunc func, void *opaque);

/* system/runstate.c, patch 0002: the reset, shutdown and power requests the
 * guest made, handled as qemu_main_loop handles them */
bool qemu_main_loop_should_exit(int *status);
/* block/block-backend.c, patch 0002: the machine time between a disk
 * request and its completion reaching the device */
extern int64_t chimera_blk_latency_ns;
/* accel/tcg/icount-common.c, patch 0002: the machine time an IN or OUT takes */
extern int64_t chimera_io_cost_ns;
/* audio/noaudio.c, patch 0004: what the machine played up to now, a fixed
 * number of frames of it */
void chimera_audio_pull(int16_t *out, int frames);
/* block/qapi-system.c: the floppy drive's medium, changed by the swap button */
void qmp_blockdev_remove_medium(const char *id, Error **errp);
void qmp_blockdev_insert_medium(const char *id, const char *node_name, Error **errp);
/* the same file: the first CD drive's tray and disc, changed by the CD swap
 * button */
void qmp_eject(const char *device, const char *id, bool has_force, bool force,
               Error **errp);
void qmp_blockdev_close_tray(const char *device, const char *id, Error **errp);

#ifndef __GLIBC__
/* The sandbox's musl has no signals and no sigsetjmp. Every QEMU call site
 * passes savemask=0, which makes sigsetjmp exactly setjmp - and the alias
 * must be a tail jump, not a C wrapper, or the jmp_buf would capture a
 * frame that is gone by the time anyone longjmps to it. (xemu core) */
__asm__(".globl sigsetjmp\n"
        ".type sigsetjmp,@function\n"
        "sigsetjmp:\n"
        "\tjmp setjmp\n");
#endif

#ifdef CHIMERA_GUEST
#include "emulibc.h"
#define CHIMERA_EXPORT ECL_EXPORT
#define CHIMERA_INVISIBLE ECL_INVISIBLE
/* the firmware travels in the package as assets/<name>, mounted as /<name> */
#define ASSET_PREFIX "/"
#else
#define CHIMERA_EXPORT
#define CHIMERA_INVISIBLE
/* natively the files are in the current folder */
#define ASSET_PREFIX ""
#endif

/* A text a person reads is a key of languages/en.json, each of its arguments
 * after a TEXT_ARG (chimera docs/translations.md). */
#define TEXT_ARG "\x1f"

static char g_loadError[512];
/* the hard disk's name in the project, set at power-on ("" for none) */
static char g_hddName[256];

/* ---- the controls ----------------------------------------------------------
 *
 * The order is the wire format: index i here is button i of waterbox.config.
 * A key is sent to the PS/2 keyboard as the Linux key code QEMU's input layer
 * takes. */

typedef struct { const char *name; unsigned code; } ChimeraKey;

static const ChimeraKey chimera_keys[] = {
    { "Key Escape", KEY_ESC },
    { "Key F1", KEY_F1 }, { "Key F2", KEY_F2 }, { "Key F3", KEY_F3 },
    { "Key F4", KEY_F4 }, { "Key F5", KEY_F5 }, { "Key F6", KEY_F6 },
    { "Key F7", KEY_F7 }, { "Key F8", KEY_F8 }, { "Key F9", KEY_F9 },
    { "Key F10", KEY_F10 }, { "Key F11", KEY_F11 }, { "Key F12", KEY_F12 },
    { "Key PrintScreen", KEY_SYSRQ }, { "Key ScrollLock", KEY_SCROLLLOCK },
    { "Key Pause", KEY_PAUSE },
    { "Key Grave", KEY_GRAVE },
    { "Key 1", KEY_1 }, { "Key 2", KEY_2 }, { "Key 3", KEY_3 },
    { "Key 4", KEY_4 }, { "Key 5", KEY_5 }, { "Key 6", KEY_6 },
    { "Key 7", KEY_7 }, { "Key 8", KEY_8 }, { "Key 9", KEY_9 },
    { "Key 0", KEY_0 },
    { "Key Minus", KEY_MINUS }, { "Key Equals", KEY_EQUAL },
    { "Key Backspace", KEY_BACKSPACE },
    { "Key Tab", KEY_TAB },
    { "Key Q", KEY_Q }, { "Key W", KEY_W }, { "Key E", KEY_E },
    { "Key R", KEY_R }, { "Key T", KEY_T }, { "Key Y", KEY_Y },
    { "Key U", KEY_U }, { "Key I", KEY_I }, { "Key O", KEY_O },
    { "Key P", KEY_P },
    { "Key LeftBracket", KEY_LEFTBRACE }, { "Key RightBracket", KEY_RIGHTBRACE },
    { "Key Backslash", KEY_BACKSLASH },
    { "Key CapsLock", KEY_CAPSLOCK },
    { "Key A", KEY_A }, { "Key S", KEY_S }, { "Key D", KEY_D },
    { "Key F", KEY_F }, { "Key G", KEY_G }, { "Key H", KEY_H },
    { "Key J", KEY_J }, { "Key K", KEY_K }, { "Key L", KEY_L },
    { "Key Semicolon", KEY_SEMICOLON }, { "Key Quote", KEY_APOSTROPHE },
    { "Key Enter", KEY_ENTER },
    { "Key LeftShift", KEY_LEFTSHIFT }, { "Key Less", KEY_102ND },
    { "Key Z", KEY_Z }, { "Key X", KEY_X }, { "Key C", KEY_C },
    { "Key V", KEY_V }, { "Key B", KEY_B }, { "Key N", KEY_N },
    { "Key M", KEY_M },
    { "Key Comma", KEY_COMMA }, { "Key Period", KEY_DOT },
    { "Key Slash", KEY_SLASH },
    { "Key RightShift", KEY_RIGHTSHIFT },
    { "Key LeftCtrl", KEY_LEFTCTRL }, { "Key LeftWin", KEY_LEFTMETA },
    { "Key LeftAlt", KEY_LEFTALT }, { "Key Space", KEY_SPACE },
    { "Key RightAlt", KEY_RIGHTALT }, { "Key RightWin", KEY_RIGHTMETA },
    { "Key Menu", KEY_COMPOSE }, { "Key RightCtrl", KEY_RIGHTCTRL },
    { "Key Insert", KEY_INSERT }, { "Key Home", KEY_HOME },
    { "Key PageUp", KEY_PAGEUP }, { "Key Delete", KEY_DELETE },
    { "Key End", KEY_END }, { "Key PageDown", KEY_PAGEDOWN },
    { "Key Up", KEY_UP }, { "Key Left", KEY_LEFT },
    { "Key Down", KEY_DOWN }, { "Key Right", KEY_RIGHT },
    { "Key NumLock", KEY_NUMLOCK }, { "Key KeypadDivide", KEY_KPSLASH },
    { "Key KeypadMultiply", KEY_KPASTERISK }, { "Key KeypadMinus", KEY_KPMINUS },
    { "Key Keypad7", KEY_KP7 }, { "Key Keypad8", KEY_KP8 }, { "Key Keypad9", KEY_KP9 },
    { "Key KeypadPlus", KEY_KPPLUS },
    { "Key Keypad4", KEY_KP4 }, { "Key Keypad5", KEY_KP5 }, { "Key Keypad6", KEY_KP6 },
    { "Key Keypad1", KEY_KP1 }, { "Key Keypad2", KEY_KP2 }, { "Key Keypad3", KEY_KP3 },
    { "Key KeypadEnter", KEY_KPENTER },
    { "Key Keypad0", KEY_KP0 }, { "Key KeypadPeriod", KEY_KPDOT },
};
#define N_KEYS ((int)(sizeof chimera_keys / sizeof chimera_keys[0]))

/* after the keys: the mouse's buttons, then the machine's own */
enum {
    BTN_MOUSE_LEFT = N_KEYS,
    BTN_MOUSE_RIGHT,
    BTN_MOUSE_MIDDLE,
    BTN_RESET,
    BTN_POWER,
    BTN_FLOPPY_SWAP,
    BTN_CD_SWAP,
    N_BUTTONS
};
/* the mouse's movement this frame, in its own counts */
enum { AXIS_MOUSE_X, AXIS_MOUSE_Y, N_AXES };

/* What the frontend says is held, and what the machine was last told. Both
 * are machine state (in the savestate): a load must leave the keyboard
 * holding what the state's frame held, or the first frame after a load
 * would press or release keys the straight run did not. */
static uint8_t g_held[N_BUTTONS];
static uint8_t g_told[N_BUTTONS];
static int32_t g_axis[N_AXES];

/* the project's floppy images, each opened once with its own overlay, and
 * the one in the drive (machine state: a load puts the state's disk back) */
#define MAX_FLOPPIES 16
static int g_floppyCount;
static int g_floppyInserted;
static char g_floppyName[MAX_FLOPPIES][256];

static void swap_floppy(void)
{
    if (g_floppyCount < 2) {
        return;
    }
    Error *err = NULL;
    int next = (g_floppyInserted + 1) % g_floppyCount;
    char node[32];
    snprintf(node, sizeof node, "chimera-fd%d", next);
    qmp_blockdev_remove_medium("chimera-floppy", &err);
    if (!err) {
        qmp_blockdev_insert_medium("chimera-floppy", node, &err);
    }
    if (err) {
        error_report_err(err);
        return;
    }
    g_floppyInserted = next;
}

/* The project's CD images for the first CD drive, and the one in it (machine
 * state, as the floppy's). The first is the drive's own medium, opened by
 * -drive as before there were several; the others are opened at power-on
 * beside it. Every image is held open for the machine's whole life: the
 * hard disk's overlay can record a sector as a copy of a CD's (chimera-disk's
 * mirrors), and reads it from that CD's node again later, whichever disc is
 * in the drive by then. */
#define MAX_CDS 16
static int g_cdCount;
static int g_cdInserted;
static char g_cdName[MAX_CDS][256];
static BlockDriverState *g_cdNode[MAX_CDS];

/* What a person does to change a disc, at one instant: the tray opens (even
 * one the guest locked: the button is the person's hand, and a refused swap
 * would leave a movie with a press that did nothing), the disc comes out,
 * the next goes in, the tray closes. The drive tells the guest as QEMU's
 * own "change" command does: the next command the guest sends is answered
 * NOT READY, medium not present, the one after UNIT ATTENTION, medium may
 * have changed, and GET EVENT STATUS NOTIFICATION reports new media - which
 * is how DOS's, Windows' and Linux's CD drivers find a new disc. */
static void swap_cd(void)
{
    if (g_cdCount < 2) {
        return;
    }
    Error *err = NULL;
    int next = (g_cdInserted + 1) % g_cdCount;
    BlockBackend *blk = blk_by_name("cd0");
    qmp_eject("cd0", NULL, true, true, &err);
    if (!err) {
        blk_insert_bs(blk, g_cdNode[next], &err);
    }
    if (!err) {
        qmp_blockdev_close_tray("cd0", NULL, &err);
    }
    if (err) {
        error_report_err(err);
        return;
    }
    g_cdInserted = next;
}

static bool is_modifier(unsigned code)
{
    return code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT ||
           code == KEY_LEFTCTRL || code == KEY_RIGHTCTRL ||
           code == KEY_LEFTALT || code == KEY_RIGHTALT ||
           code == KEY_LEFTMETA || code == KEY_RIGHTMETA;
}

static void send_key(unsigned code, bool down)
{
    QemuInputEvent evt = { .type = INPUT_EVENT_KIND_KEY,
                           .key = { .key = code, .down = down } };
    /* _impl: the plain sender drops every event while the machine is
     * paused, and the machine is always paused here */
    qemu_input_event_send_impl(NULL, &evt);
}

static void send_mouse_button(InputButton b, bool down)
{
    QemuInputEvent evt = { .type = INPUT_EVENT_KIND_BTN,
                           .btn = { .button = b, .down = down } };
    qemu_input_event_send_impl(NULL, &evt);
}

static void send_mouse_move(InputAxis axis, int value)
{
    QemuInputEvent evt = { .type = INPUT_EVENT_KIND_REL,
                           .rel = { .axis = axis, .value = value } };
    qemu_input_event_send_impl(NULL, &evt);
}

/* Levels in, events out. At the frame boundary, with the machine paused,
 * every key that changed is sent: releases first, then the modifier keys
 * pressed, then the other keys pressed, each in the order of the list - so
 * Shift and A pressed on the same frame type a capital A. The keyboard
 * raises its interrupt now, and the guest sees it as the frame starts. */
static void apply_input(void)
{
    bool any = false;
    for (int i = 0; i < N_KEYS; i++) {
        if (g_told[i] && !g_held[i]) {
            send_key(chimera_keys[i].code, false);
            g_told[i] = 0;
            any = true;
        }
    }
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < N_KEYS; i++) {
            if (!g_told[i] && g_held[i] &&
                is_modifier(chimera_keys[i].code) == (pass == 0)) {
                send_key(chimera_keys[i].code, true);
                g_told[i] = 1;
                any = true;
            }
        }
    }
    static const InputButton mb[3] = { INPUT_BUTTON_LEFT, INPUT_BUTTON_RIGHT,
                                       INPUT_BUTTON_MIDDLE };
    for (int i = 0; i < 3; i++) {
        int b = BTN_MOUSE_LEFT + i;
        if (g_told[b] != g_held[b]) {
            send_mouse_button(mb[i], g_held[b]);
            g_told[b] = g_held[b];
            any = true;
        }
    }
    if (g_axis[AXIS_MOUSE_X] != 0) {
        send_mouse_move(INPUT_AXIS_X, g_axis[AXIS_MOUSE_X]);
        any = true;
    }
    if (g_axis[AXIS_MOUSE_Y] != 0) {
        send_mouse_move(INPUT_AXIS_Y, g_axis[AXIS_MOUSE_Y]);
        any = true;
    }
    if (any) {
        qemu_input_event_sync_impl();
    }

    /* the machine's buttons act as they are pressed */
    if (g_held[BTN_RESET] && !g_told[BTN_RESET]) {
        /* what qemu_main_loop does for a reset request, with the machine
         * already paused */
        qemu_system_reset(SHUTDOWN_CAUSE_HOST_UI);
    }
    g_told[BTN_RESET] = g_held[BTN_RESET];
    if (g_held[BTN_POWER] && !g_told[BTN_POWER]) {
        qemu_system_powerdown_request();   /* the ACPI power button */
    }
    g_told[BTN_POWER] = g_held[BTN_POWER];
    if (g_held[BTN_FLOPPY_SWAP] && !g_told[BTN_FLOPPY_SWAP]) {
        swap_floppy();   /* the next of the project's floppies goes in */
    }
    g_told[BTN_FLOPPY_SWAP] = g_held[BTN_FLOPPY_SWAP];
    if (g_held[BTN_CD_SWAP] && !g_told[BTN_CD_SWAP]) {
        swap_cd();   /* the next of the project's CDs goes in */
    }
    g_told[BTN_CD_SWAP] = g_held[BTN_CD_SWAP];
}

/* ---- the frame loop (after xemu-waterbox.c) ------------------------------ */

/* 60 Hz. A frame is 1/60 s = 16,666,666 2/3 ns, not a whole number, so the
 * boundary walks an exact schedule (every third deadline is a whole
 * 50,000,000 ns) instead of adding a rounded quantum that would drift. */
#define FRAMES3_NS 50000000LL

/* The warp governor. With icount sleep=off an idle guest's clock leaps to
 * the next timer deadline at once. A permanently pending short timer bounds
 * every leap, and in the sandbox (cooperative threads) its tick is where the
 * processor's thread lets the others run, at an exact machine instant. Every
 * periodic timer here advances by an ABSOLUTE deadline: re-arming off "now"
 * would add up callback lateness, which is host timing. */
static int64_t governor_ns = 1000000;  /* 1 ms; CHIMERA_GOVERNOR_NS, 0: none */

static QEMUTimer *governor;
static int64_t governor_next;

static void governor_tick(void *opaque)
{
    (void)opaque;
#ifdef CHIMERA_GUEST
    sched_yield();
#endif
    governor_next += governor_ns;
    timer_mod_ns(governor, governor_next);
}

static bool frame_done;
static QEMUTimer *frame_timer;
static int64_t frame_base;   /* machine time the schedule starts from */
static int64_t frame_index;  /* frames since frame_base */
static int64_t frame_next;

static void frame_boundary(void *opaque)
{
    (void)opaque;
    frame_done = true;
    /* Stop exactly here. Under icount this callback can run on the
     * processor's own thread; vm_stop() from there is deferred and the
     * machine would run past the boundary by a host-dependent amount. So the
     * processor stops itself at this instant, and the main thread completes
     * the stop when the frame loop returns. (xemu core) */
    if (qemu_in_vcpu_thread()) {
        cpu_stop_current();
    } else {
        vm_stop(RUN_STATE_PAUSED);
    }
}

static void frame_machinery_init(void)
{
    /* for measuring: CHIMERA_GOVERNOR_NS natively, and in the sandbox (which
     * sees no environment) a "testGovernorNs" the package does not declare,
     * so Chimera never passes it */
    const char *g = getenv("CHIMERA_GOVERNOR_NS");
    if (g != NULL && *g != '\0') {
        governor_ns = strtoll(g, NULL, 10);
    }
    governor_ns = wbx_setting_long("testGovernorNs", governor_ns);
    if (governor_ns > 0) {
        governor = timer_new_ns(QEMU_CLOCK_VIRTUAL, governor_tick, NULL);
        governor_next = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        governor_tick(NULL);
    }

    frame_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, frame_boundary, NULL);
    frame_base = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    frame_index = 0;
    frame_next = frame_base;
}

#define AUDIO_FRAMES 735
static CHIMERA_INVISIBLE int16_t g_audio[AUDIO_FRAMES * 2];

static bool machine_off(void)
{
    return runstate_check(RUN_STATE_SHUTDOWN);
}

static uint32_t *read_picture(void); /* the picture, below */

static void run_one_frame(void)
{
    int status = 0;

    apply_input();
    /* requests made while paused (the power button above) */
    qemu_main_loop_should_exit(&status);

    frame_index++;
    frame_next = frame_base + (frame_index * FRAMES3_NS) / 3;
    if (!machine_off()) {
        frame_done = false;
        timer_mod_ns(frame_timer, frame_next);
        if (!runstate_is_running()) {
            vm_start();
        }
        while (!frame_done && !machine_off()) {
            main_loop_wait(false);
            /* a reset the guest asked for (the keyboard controller, port
             * 0xcf9, a triple fault), or a shutdown: the guest stopped its
             * processor at the instruction that asked, so the machine waits
             * here at that instant */
            qemu_main_loop_should_exit(&status);
        }
        if (runstate_is_running()) {
            vm_stop(RUN_STATE_PAUSED);
        }
        /* Stopping adds the time the host's processor counter moved while
         * the machine ran to cpu_ticks_offset, a number no two runs share.
         * Under icount nothing reads it (the TSC and the clocks come from the
         * instruction count; patch 0002 writes it as zero in the state
         * stream too), but it is in every savestate, so a state stored while
         * playing and one stored at the same frame in a Turbo seek, which
         * runs faster, were not the same bytes. It is zero at every frame's
         * end instead. */
        timers_state.cpu_ticks_offset = 0;
    }
    /* the picture: the VGA card draws its memory into the console's surface,
     * and it is converted to the BGRA handed out on every frame, drawn or
     * not. The conversion takes memory from the heap and fills pixman's
     * cache of drawing routines, both in the savestate, so done only when the
     * frontend asks for the picture, it made a state stored in a Turbo seek
     * (which asks for none) other bytes than one stored while playing. */
    qemu_console_hw_update(qemu_console_lookup_by_index(0));
    read_picture();
    /* the sound: everything up to this instant is mixed, and the frame takes
     * its 735 frames of it (44100 / 60). Every frame, whether anybody listens
     * or not: taking it runs the sound cards. */
    chimera_audio_pull(g_audio, AUDIO_FRAMES);
}

/* after qemu_init: it returns holding the BQL and the replay lock, and the
 * main loop takes them itself (system/main.c does this same dance) */
static void release_and_retake_locks(void)
{
    bql_unlock();
    replay_mutex_unlock();
    replay_mutex_lock();
    bql_lock();
}

/* ---- the machine's memory -------------------------------------------------- */

static uint8_t *g_ramPtr;
static int64_t g_ramSize;
static uint8_t *g_vramPtr;
static int64_t g_vramSize;

static int find_vram(RAMBlock *rb, void *opaque)
{
    (void)opaque;
    const char *id = qemu_ram_get_idstr(rb);
    size_t n = strlen(id);
    if (n >= 5 && strcmp(id + n - 5, ".vram") == 0 && g_vramPtr == NULL) {
        g_vramPtr = qemu_ram_get_host_addr(rb);
        g_vramSize = (int64_t)qemu_ram_get_used_length(rb);
    }
    return 0;
}

static void find_memory(void)
{
    RAMBlock *rb = qemu_ram_block_by_name("pc.ram");
    if (rb != NULL) {
        g_ramPtr = qemu_ram_get_host_addr(rb);
        g_ramSize = (int64_t)qemu_ram_get_used_length(rb);
    }
    qemu_ram_foreach_block(find_vram, NULL);
}

/* ---- the machine, from the settings and the project's files --------------- */

typedef struct { const char *value, *arg; } Choice;

static const char *choose(const char *setting, const Choice *c, char *buf,
                          int bufsz)
{
    snprintf(buf, bufsz, "%s", c[0].value);
    wbx_setting_str(setting, buf, bufsz);
    for (int i = 0; c[i].value; i++) {
        if (strcmp(buf, c[i].value) == 0) {
            return c[i].arg;
        }
    }
    return NULL;
}

static bool file_exists(const char *name)
{
    FILE *f = fopen(name, "rb");
    if (f == NULL) {
        return false;
    }
    fclose(f);
    return true;
}

static int64_t file_size(const char *name)
{
    FILE *f = fopen(name, "rb");
    if (f == NULL) {
        return -1;
    }
    fseek(f, 0, SEEK_END);
    int64_t n = ftell(f);
    fclose(f);
    return n;
}

/* an ISO 9660 image says CD001 at 0x8001 */
static bool looks_like_iso(const char *name)
{
    char sig[5] = { 0 };
    FILE *f = fopen(name, "rb");
    if (f == NULL) {
        return false;
    }
    bool ok = fseek(f, 0x8001, SEEK_SET) == 0 && fread(sig, 1, 5, f) == 5 &&
              memcmp(sig, "CD001", 5) == 0;
    fclose(f);
    return ok;
}

/* a qcow2 image starts QFI\xfb; anything else is a raw image */
static const char *image_format(const char *name)
{
    unsigned char m[4] = { 0 };
    FILE *f = fopen(name, "rb");
    if (f != NULL) {
        if (fread(m, 1, 4, f) != 4) {
            m[0] = 0;
        }
        fclose(f);
    }
    return (m[0] == 'Q' && m[1] == 'F' && m[2] == 'I' && m[3] == 0xfb) ? "qcow2" : "raw";
}

/* QEMU's -drive takes commas doubled */
static char *escape_commas(const char *s)
{
    GString *o = g_string_new(NULL);
    for (; *s; s++) {
        if (*s == ',') {
            g_string_append_c(o, ',');
        }
        g_string_append_c(o, *s);
    }
    return g_string_free(o, false);
}

#define MAX_ARGS 64
static char *g_argv[MAX_ARGS];
static int g_argc;

static void arg(const char *s)
{
    if (g_argc < MAX_ARGS - 1) {
        g_argv[g_argc++] = g_strdup(s);
        g_argv[g_argc] = NULL;
    }
}

static void argf(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static void argf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *s = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    arg(s);
    g_free(s);
}

/* the disk: an image read through chimera-disk, every write kept in memory */
static void add_disk(const char *id, const char *file, bool cdrom,
                     const char *bus, int unit)
{
    if (file == NULL) {
        /* a CD drive with no disc */
        arg("-drive");
        argf("if=none,id=%s,media=cdrom,read-only=on", id);
        arg("-device");
        argf("ide-cd,drive=%s,bus=%s,unit=%d", id, bus, unit);
        return;
    }
    char *esc = escape_commas(file);
    arg("-drive");
    argf("if=none,id=%s,%sdriver=%s,read-only=%s,"
         "file.driver=chimera-disk,file.cow=on,"
         "file.image.driver=file,file.image.filename=%s,file.image.locking=off,"
         "file.image.read-only=on",
         id, cdrom ? "media=cdrom," : "", cdrom ? "raw" : image_format(file),
         cdrom ? "on" : "off", esc);
    g_free(esc);
    arg("-device");
    argf("%s,drive=%s,bus=%s,unit=%d", cdrom ? "ide-cd" : "ide-hd", id, bus, unit);
}

/* The floppy images are opened once each, beside the drive, every one with
 * its own overlay (so what the guest wrote to a disk is still there when the
 * disk comes back), and the drive is given the first. -blockdev would want
 * chimera-disk in QEMU's schema; bdrv_open takes the same options as -drive
 * does. */
static bool open_floppies(void)
{
    for (int i = 0; i < g_floppyCount; i++) {
        Error *err = NULL;
        char node[32];
        snprintf(node, sizeof node, "chimera-fd%d", i);
        QDict *o = qdict_new();
        qdict_put_str(o, "driver", "raw");
        qdict_put_str(o, "node-name", node);
        qdict_put_str(o, "file.driver", "chimera-disk");
        qdict_put_str(o, "file.cow", "on");
        qdict_put_str(o, "file.image.driver", "file");
        qdict_put_str(o, "file.image.filename", g_floppyName[i]);
        qdict_put_str(o, "file.image.locking", "off");
        qdict_put_str(o, "file.image.read-only", "on");   /* writes stay in the overlay */
        if (bdrv_open(NULL, NULL, o, BDRV_O_RDWR, &err) == NULL) {
            snprintf(g_loadError, sizeof g_loadError, "error.file_unreadable" TEXT_ARG "%s",
                     g_floppyName[i]);
            error_report_err(err);
            return false;
        }
    }
    if (g_floppyCount) {
        Error *err = NULL;
        qmp_blockdev_insert_medium("chimera-floppy", "chimera-fd0", &err);
        if (err) {
            snprintf(g_loadError, sizeof g_loadError, "error.file_unreadable" TEXT_ARG "%s",
                     g_floppyName[0]);
            error_report_err(err);
            return false;
        }
    }
    return true;
}

/* The first CD drive's other discs, opened as the drive's own first disc is
 * (read-only, through chimera-disk), and that first disc held too, so that
 * taking it out does not close it. Nothing here is seen by the guest; the
 * drive keeps the first disc until the swap button is pressed. */
static bool open_cds(void)
{
    if (g_cdCount < 2) {
        return true;
    }
    BlockBackend *blk = blk_by_name("cd0");
    g_cdNode[0] = blk ? blk_bs(blk) : NULL;
    if (g_cdNode[0] == NULL) {
        snprintf(g_loadError, sizeof g_loadError, "error.file_unreadable" TEXT_ARG "%s",
                 g_cdName[0]);
        return false;
    }
    bdrv_ref(g_cdNode[0]);
    for (int i = 1; i < g_cdCount; i++) {
        Error *err = NULL;
        char node[32];
        snprintf(node, sizeof node, "chimera-cd%d", i);
        QDict *o = qdict_new();
        qdict_put_str(o, "driver", "raw");
        qdict_put_str(o, "node-name", node);
        qdict_put_str(o, "read-only", "on");
        qdict_put_str(o, "file.driver", "chimera-disk");
        qdict_put_str(o, "file.cow", "on");
        qdict_put_str(o, "file.image.driver", "file");
        qdict_put_str(o, "file.image.filename", g_cdName[i]);
        qdict_put_str(o, "file.image.locking", "off");
        qdict_put_str(o, "file.image.read-only", "on");
        g_cdNode[i] = bdrv_open(NULL, NULL, o, 0, &err);
        if (g_cdNode[i] == NULL) {
            snprintf(g_loadError, sizeof g_loadError, "error.file_unreadable" TEXT_ARG "%s",
                     g_cdName[i]);
            error_report_err(err);
            return false;
        }
    }
    return true;
}

/* the drive's type from the first image's size: 5.25 inch for 360 KiB and
 * 1.2 MiB images, 2.88 MiB for those, 3.5 inch 1.44 MiB for the rest */
static const char *floppy_drive_type(const char *file)
{
    int64_t n = file_size(file);
    if (n == 368640 || n == 1228800) {
        return "120";
    }
    if (n > 1474560 + 512 * 18) {
        return "288";
    }
    return "144";
}

#ifdef CHIMERA_GUEST
/* GLib's fatal errors (a failed g_malloc among them) end the core with an
 * abort, after saying what went wrong. GLib's own way out is a breakpoint
 * instruction, which the sandbox does not report as the core's death: on
 * Windows it took Chimera down with the core (issue 761). With an abort the
 * sandbox says "the core aborted" and passes on the message. */
static void chimera_glib_fatal(const gchar *domain, GLogLevelFlags level,
                               const gchar *message, gpointer opaque)
{
    (void)level;
    (void)opaque;
    fprintf(stderr, "%s%s%s\n", domain ? domain : "", domain ? ": " : "", message);
    fflush(stderr);
    abort();
}
#endif

static int chimera_init(void)
{
    char buf[64];
    g_loadError[0] = '\0';
    setlocale(LC_NUMERIC, "C");
#ifdef CHIMERA_GUEST
    {
        const GLogLevelFlags fatal = G_LOG_LEVEL_ERROR | G_LOG_FLAG_FATAL | G_LOG_FLAG_RECURSION;
        g_log_set_handler(NULL, fatal, chimera_glib_fatal, NULL);
        g_log_set_handler("GLib", fatal, chimera_glib_fatal, NULL);
    }
#endif

    /* the machine: the chipset QEMU 11.1 builds, by its versioned name so a
     * later QEMU's defaults never change a movie's machine */
    static const Choice machines[] = {
        { "pc", "pc-i440fx-11.1" }, { "q35", "pc-q35-11.1" }, { NULL, NULL }
    };
    const char *machine = choose("machine", machines, buf, sizeof buf);
    if (!machine) {
        snprintf(g_loadError, sizeof g_loadError, "error.setting" TEXT_ARG "machine" TEXT_ARG "%s", buf);
        return 0;
    }
    char machine_name[32];
    snprintf(machine_name, sizeof machine_name, "%s", machine);
    const bool q35 = strncmp(machine_name, "pc-q35", 6) == 0;

    static const Choice cpus[] = {
        { "pentium3", "pentium3" }, { "pentium", "pentium" },
        { "pentium2", "pentium2" }, { "athlon", "athlon" },
        { "qemu32", "qemu32" }, { "qemu64", "qemu64" },
        { "core2duo", "core2duo" }, { NULL, NULL }
    };
    char cpu_buf[32];
    const char *cpu = choose("cpu", cpus, cpu_buf, sizeof cpu_buf);
    if (!cpu) {
        snprintf(g_loadError, sizeof g_loadError, "error.setting" TEXT_ARG "cpu" TEXT_ARG "%s", cpu_buf);
        return 0;
    }

    /* the processor's speed: icount's shift, a power of two of ns per
     * instruction, so 1000, 500, 250, 125, 62 or 31 million a second */
    static const Choice speeds[] = {
        { "250", "2" }, { "1000", "0" }, { "500", "1" }, { "125", "3" },
        { "62", "4" }, { "31", "5" }, { NULL, NULL }
    };
    char speed_buf[16];
    const char *shift = choose("cpuSpeed", speeds, speed_buf, sizeof speed_buf);
    if (!shift) {
        snprintf(g_loadError, sizeof g_loadError, "error.setting" TEXT_ARG "cpuSpeed" TEXT_ARG "%s", speed_buf);
        return 0;
    }
    const char *override = getenv("CHIMERA_ICOUNT_SHIFT");
    if (override != NULL && *override != '\0') {
        shift = override;
    }

    static const Choice rams[] = {
        { "128", "128" }, { "16", "16" }, { "32", "32" }, { "64", "64" },
        { "256", "256" }, { "512", "512" }, { "1024", "1024" }, { NULL, NULL }
    };
    char ram_buf[16];
    const char *ram = choose("ramMiB", rams, ram_buf, sizeof ram_buf);
    if (!ram) {
        snprintf(g_loadError, sizeof g_loadError, "error.setting" TEXT_ARG "ramMiB" TEXT_ARG "%s", ram_buf);
        return 0;
    }

    static const Choice vgas[] = {
        { "std", "VGA,romfile=" ASSET_PREFIX "vgabios-stdvga.bin" },
        { "cirrus", "cirrus-vga,romfile=" ASSET_PREFIX "vgabios-cirrus.bin" },
        { "bochs-display", "bochs-display,romfile=" ASSET_PREFIX "vgabios-bochs-display.bin" },
        { NULL, NULL }
    };
    char vga_buf[32];
    const char *vga = choose("vga", vgas, vga_buf, sizeof vga_buf);
    if (!vga) {
        snprintf(g_loadError, sizeof g_loadError, "error.setting" TEXT_ARG "vga" TEXT_ARG "%s", vga_buf);
        return 0;
    }

    static const Choice boots[] = {
        { "auto", "" }, { "hdd-first", "order=cd,menu=off" },
        { "cdrom-first", "order=dc,menu=off" }, { "floppy-first", "order=acd,menu=off" },
        { NULL, NULL }
    };
    char boot_buf[32];
    const char *boot = choose("bootOrder", boots, boot_buf, sizeof boot_buf);
    if (!boot) {
        snprintf(g_loadError, sizeof g_loadError, "error.setting" TEXT_ARG "bootOrder" TEXT_ARG "%s", boot_buf);
        return 0;
    }

    /* the sound: the PC speaker always; a Sound Blaster 16 (port 0x220,
     * IRQ 5, DMA 1 and 5) with its OPL3; the OPL3 alone, as an AdLib; or
     * one of two PCI cards (issue 812): an AC97 (Intel's 82801AA, QEMU's
     * "AC97"), or Intel HD Audio (the ICH6's controller on the 440FX, the
     * ICH9's on the Q35) with QEMU's line-out and line-in codec
     * ("hda-duplex", the codec QEMU's own -audio model=hda gives) */
    static const Choice sounds[] = {
        { "sb16", "sb16" }, { "opl3", "opl3" }, { "speaker", "speaker" },
        { "ac97", "ac97" }, { "hda", "hda" },
        { NULL, NULL }
    };
    char sound_buf[16];
    const char *sound = choose("sound", sounds, sound_buf, sizeof sound_buf);
    if (!sound) {
        snprintf(g_loadError, sizeof g_loadError, "error.setting" TEXT_ARG "sound" TEXT_ARG "%s", sound_buf);
        return 0;
    }

    /* the machine's calendar clock at power-on, seconds since 1970 (UTC) */
    long rtc = wbx_setting_long("rtcStart", 946684800L);
    time_t rtc_t = (time_t)rtc;
    struct tm tm;
    gmtime_r(&rtc_t, &tm);

    chimera_blk_latency_ns = wbx_setting_long("diskLatencyUs", 0) * 1000;
    chimera_io_cost_ns = wbx_setting_long("portAccessNs", 1000);

    /* the project's files: a hard disk, the CDs, a disc for the second CD
     * drive and the floppies, from the slot map */
    char hdd[256] = "", cdrom2[256] = "";
    wbx_slot_first("hdd", hdd, sizeof hdd);
    wbx_slot_first("cdrom2", cdrom2, sizeof cdrom2);
    g_cdCount = 0;
    while (g_cdCount < MAX_CDS &&
           wbx_slot_name("cdrom", g_cdCount, g_cdName[g_cdCount],
                         sizeof g_cdName[0]) != NULL) {
        if (file_size(g_cdName[g_cdCount]) <= 0) {
            snprintf(g_loadError, sizeof g_loadError, "error.file_unreadable" TEXT_ARG "%s",
                     g_cdName[g_cdCount]);
            return 0;
        }
        g_cdCount++;
    }
    g_cdInserted = 0;
    g_floppyCount = 0;
    while (g_floppyCount < MAX_FLOPPIES &&
           wbx_slot_name("floppy", g_floppyCount, g_floppyName[g_floppyCount],
                         sizeof g_floppyName[0]) != NULL) {
        if (file_size(g_floppyName[g_floppyCount]) <= 0) {
            snprintf(g_loadError, sizeof g_loadError, "error.file_unreadable" TEXT_ARG "%s",
                     g_floppyName[g_floppyCount]);
            return 0;
        }
        g_floppyCount++;
    }
    g_floppyInserted = 0;
    /* auto: the floppy if the project has one, then the hard disk, then
     * the CD */
    if (boot[0] == '\0') {
        boot = g_floppyCount ? "order=acd,menu=off" : "order=cd,menu=off";
    }
    if (!file_exists("slots") && file_exists("rom")) {
        /* a host without projects mounts one file as "rom" */
        if (looks_like_iso("rom")) {
            snprintf(g_cdName[0], sizeof g_cdName[0], "rom");
            g_cdCount = 1;
        } else {
            snprintf(hdd, sizeof hdd, "rom");
        }
    }
    if (hdd[0] && file_size(hdd) <= 0) {
        snprintf(g_loadError, sizeof g_loadError, "error.file_unreadable" TEXT_ARG "%s", hdd);
        return 0;
    }
    if (cdrom2[0] && file_size(cdrom2) <= 0) {
        snprintf(g_loadError, sizeof g_loadError, "error.file_unreadable" TEXT_ARG "%s", cdrom2);
        return 0;
    }

    static char icount_opt[64];
    snprintf(icount_opt, sizeof icount_opt, "shift=%s,sleep=off", shift);

    g_argc = 0;
    arg("qemu");
    arg("-no-user-config");
    arg("-nodefaults");
    arg("-S");                      /* the first frame starts it */
    arg("-machine"); argf("%s,pcspk-audiodev=snd0", machine_name);
    /* the "none" backend at 44100 Hz stereo, which keeps what it is given
     * (patch 0004) */
    arg("-audiodev");
    arg("none,id=snd0,out.frequency=44100,out.channels=2,out.format=s16,out.fixed-settings=on");
    arg("-accel"); arg("tcg,thread=single,tb-size=256");
    arg("-cpu"); arg(cpu);
    arg("-smp"); arg("1");
    arg("-m"); argf("%s", ram);
    arg("-icount"); arg(icount_opt);
    arg("-rtc");
    argf("base=%04d-%02d-%02dT%02d:%02d:%02d,clock=vm", tm.tm_year + 1900,
         tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    arg("-seed"); arg("1");         /* the guest's random numbers (RDRAND) */
    arg("-display"); arg("none");
    arg("-bios"); arg(ASSET_PREFIX "bios-256k.bin");
    arg("-device"); arg(vga);
    arg("-boot"); arg(boot);
    /* no TPR-patching option ROM (kvmvapic.bin): it speeds up KVM, which is
     * not here, and it is one file fewer for the machine to look for (the
     * native build would find it beside the program, the sandbox nowhere) */
    arg("-global"); arg("apic-common.vapic=off");
    arg("-action"); arg("shutdown=pause");
    arg("-serial"); arg("none");
    arg("-parallel"); arg("none");
    arg("-monitor"); arg("none");
    if (hdd[0]) {
        add_disk("hd0", hdd, false, "ide.0", 0);
    }
    /* the name Export Save Data writes the hard disk under: the project's */
    snprintf(g_hddName, sizeof g_hddName, "%s", hdd);
    /* the first CD drive is the secondary IDE channel's master (the Q35's
     * second SATA port); a project with a disc for the second drive has it
     * too, empty if the project has no other CD */
    if (g_cdCount || cdrom2[0]) {
        add_disk("cd0", g_cdCount ? g_cdName[0] : NULL, true, "ide.1", 0);
    }
    /* the second CD drive: the secondary channel's slave on the 440FX, the
     * third SATA port on the Q35 (a SATA port has one device). Only with a
     * disc for it, so a project without one keeps the machine it had. */
    if (cdrom2[0]) {
        add_disk("cd1", cdrom2, true, q35 ? "ide.2" : "ide.1", q35 ? 0 : 1);
    }
    if (g_floppyCount) {
        /* the PC's own floppy controller (the machine makes one) */
        arg("-global"); arg("isa-fdc.fallback=144");
        arg("-device");
        argf("floppy,id=chimera-floppy,unit=0,drive-type=%s", floppy_drive_type(g_floppyName[0]));
    }
    if (strcmp(sound, "sb16") == 0) {
        arg("-device"); arg("sb16,audiodev=snd0");
    }
    if (strcmp(sound, "sb16") == 0 || strcmp(sound, "opl3") == 0) {
        arg("-device"); arg("chimera-opl3,audiodev=snd0");
    }
    /* the PCI cards come after every other device, so the slots of the
     * devices before them are what they were without them */
    if (strcmp(sound, "ac97") == 0) {
        arg("-device"); arg("AC97,audiodev=snd0");
    }
    if (strcmp(sound, "hda") == 0) {
        arg("-device"); arg(q35 ? "ich9-intel-hda,id=hda" : "intel-hda,id=hda");
        arg("-device"); arg("hda-duplex,bus=hda.0,audiodev=snd0");
    }

    if (getenv("CHIMERA_PRINT_ARGS")) {
        for (int i = 0; i < g_argc; i++) {
            fprintf(stderr, "%s%s", i ? " " : "", g_argv[i]);
        }
        fprintf(stderr, "\n");
    }

    qemu_init(g_argc, g_argv);
    release_and_retake_locks();
    if (!open_floppies() || !open_cds()) {
        return 0;
    }
    find_memory();
    frame_machinery_init();
    return 1;
}

/* ---- the picture ----------------------------------------------------------
 * The console surface the VGA card drew at the end of the frame, converted
 * to BGRA by pixman. The buffer is the largest picture the card can draw
 * (VBE 2560x1600 with 16 MiB of video memory); waterbox.config declares the
 * same. It is output, in no savestate. */
#define CHIMERA_MAX_W 2560
#define CHIMERA_MAX_H 1600
static CHIMERA_INVISIBLE uint32_t g_video[CHIMERA_MAX_W * CHIMERA_MAX_H];
static CHIMERA_INVISIBLE int g_videoWidth = 640;
static CHIMERA_INVISIBLE int g_videoHeight = 480;

static uint32_t *read_picture(void)
{
    QemuConsole *con = qemu_console_lookup_by_index(0);
    DisplaySurface *surf = con ? qemu_console_surface(con) : NULL;
    if (surf == NULL || surface_is_placeholder(surf)) {
        /* no picture yet (or the machine is off): black */
        g_videoWidth = 640;
        g_videoHeight = 480;
        memset(g_video, 0, (size_t)640 * 480 * 4);
        return g_video;
    }
    int w = MIN(surface_width(surf), CHIMERA_MAX_W);
    int h = MIN(surface_height(surf), CHIMERA_MAX_H);
    pixman_image_t *dst = pixman_image_create_bits_no_clear(
        PIXMAN_a8r8g8b8, w, h, g_video, w * 4);
    pixman_image_composite(PIXMAN_OP_SRC, surf->image, NULL, dst,
                           0, 0, 0, 0, 0, 0, w, h);
    pixman_image_unref(dst);
    g_videoWidth = w;
    g_videoHeight = h;
    return g_video;
}

/* ---- the state stream (a test script's measure, not a savestate) ----------
 * QEMU's own description of every device and all of RAM, as savevm writes
 * it: what the test scripts compare between the native reference and the
 * sandbox. Chimera's savestates are miniBox's snapshot of the whole sandbox
 * and do not use this. */
static uint8_t *g_stateData;
static int64_t g_stateSize;

static int64_t write_state_stream(void)
{
    Error *err = NULL;
    g_free(g_stateData);
    g_stateData = NULL;
    g_stateSize = -1;

    const bool was_running = runstate_is_running();
    vm_stop(RUN_STATE_SAVE_VM);
    QIOChannelBuffer *buf = qio_channel_buffer_new(64 << 20);
    QEMUFile *f = qemu_file_new_output(QIO_CHANNEL(buf));
    int ret = qemu_savevm_state(f, &err);
    qemu_fflush(f);
    if (ret == 0) {
        g_stateSize = (int64_t)buf->usage;
        g_stateData = g_memdup2(buf->data, buf->usage);
    } else if (err) {
        error_report_err(err);
    }
    qemu_fclose(f);
    object_unref(OBJECT(buf));
    /* back to what a frame boundary leaves */
    runstate_set(RUN_STATE_PAUSED);
    (void)was_running;
    return g_stateSize;
}

/* ---- Export Save Data: the hard disk (Chimera issue 788) ------------------
 * The owner decided (2026-12-10): Export Save Data writes the hard disk the
 * project attached, with everything the machine wrote to it, in the image's
 * own format, under the project's name for it; the project's file is never
 * changed. One file, the hard disk: chimera-disk.c reads it out, the overlay
 * laid over the file. It is given back as a hard disk, in the Hard disk slot
 * (docs/PLAN.md, "Export Save Data"). Read a window at a time
 * (ReadSaveDataFile into the scratch below), as no address holds a disk of
 * gigabytes whole; GetSaveDataFileBuffer answers null, which says so. */
int64_t chimera_disk_export_size(BlockDriverState *bs);
int64_t chimera_disk_export_read(BlockDriverState *bs, int64_t offset,
                                 uint8_t *buf, int64_t len);

/* the hard disk's chimera-disk node: under the drive's format node (raw or
 * qcow2), or null for a machine with no hard disk */
static BlockDriverState *hdd_overlay(void)
{
    if (g_hddName[0] == '\0') {
        return NULL;
    }
    BlockBackend *blk = blk_by_name("hd0");
    BlockDriverState *format = blk ? blk_bs(blk) : NULL;
    BlockDriverState *f = format && format->file ? format->file->bs : NULL;
    if (f == NULL || f->drv == NULL || strcmp(f->drv->format_name, "chimera-disk") != 0) {
        return NULL;
    }
    return f;
}

static int32_t savedata_count(void)
{
    return hdd_overlay() ? 1 : 0;
}

static const char *savedata_name(int32_t index)
{
    return index == 0 && hdd_overlay() ? g_hddName : NULL;
}

static int64_t savedata_size(int32_t index)
{
    BlockDriverState *f = index == 0 ? hdd_overlay() : NULL;
    int64_t n = f ? chimera_disk_export_size(f) : 0;
    return n < 0 ? 0 : n;
}

static int64_t savedata_read(int32_t index, int64_t offset, uint8_t *buf, int64_t len)
{
    BlockDriverState *f = index == 0 ? hdd_overlay() : NULL;
    return f ? chimera_disk_export_read(f, offset, buf, len) : -1;
}

/* ---- FNV-1a, for the frame log both builds write -------------------------- */
static uint64_t fnv1a(const void *p, size_t n)
{
    const uint8_t *b = p;
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) {
        h ^= b[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

#ifdef CHIMERA_GUEST
/* ==== the exports Chimera calls ============================================ */

/* this core's windows in Chimera's Emulator menu: miniBox's ready-made Export
 * Save Data, built on the save data exports below (Chimera has no tool of its
 * own for a core, Chimera issue 610) */
#define WBX_WINDOWS_IMPLEMENTATION
#include "waterbox_windows.h"

int main(void)
{
    return 0; /* the work happens in the exports */
}

CHIMERA_EXPORT const char *GetLoadError(void)
{
    return g_loadError;
}

CHIMERA_EXPORT int Init(void)
{
    return chimera_init();
}

CHIMERA_EXPORT void SetButton(int32_t index, int32_t value)
{
    if (index >= 0 && index < N_BUTTONS) {
        g_held[index] = value != 0;
    }
}

CHIMERA_EXPORT void SetAxis(int32_t index, int32_t value)
{
    if (index >= 0 && index < N_AXES) {
        g_axis[index] = value;
    }
}

CHIMERA_EXPORT void FrameAdvance(uint64_t packed)
{
    (void)packed; /* wider than 64 buttons: everything comes by SetButton */
    run_one_frame();
}

CHIMERA_EXPORT uint32_t *GetVideoBgra(void)
{
    return g_video; /* converted at the end of the frame (run_one_frame) */
}

CHIMERA_EXPORT int GetVideoWidth(void)
{
    return g_videoWidth;
}

CHIMERA_EXPORT int GetVideoHeight(void)
{
    return g_videoHeight;
}

/* the frame's sound, taken at its end (run_one_frame): 735 stereo frames */
CHIMERA_EXPORT int16_t *GetAudio(void)
{
    return g_audio;
}

CHIMERA_EXPORT int GetAudioSampleCount(void)
{
    return AUDIO_FRAMES;
}

CHIMERA_EXPORT int GetVsyncNumerator(void)
{
    return 60;
}

CHIMERA_EXPORT int GetVsyncDenominator(void)
{
    return 1;
}

/* Told after every load of the machine. The translated code lives in memory
 * no state carries (patch 0003), so it describes the machine that was just
 * replaced: all of it goes, and the processor translates again from the
 * memory it was given. The flush wants the machine stopped, which it is
 * between frames; the runstate is machine memory and says what the loaded
 * state said, so it is set to the truth first. (xemu core) */
CHIMERA_EXPORT void StateLoaded(void)
{
    if (runstate_is_running()) {
        vm_stop(RUN_STATE_PAUSED);
    }
    tb_flush__exclusive_or_serial();
}

/* Export Save Data (Chimera issue 788): the hard disk, a window at a time */
#define SAVEDATA_WINDOW (4 << 20)
static CHIMERA_INVISIBLE uint8_t g_saveWindow[SAVEDATA_WINDOW];

CHIMERA_EXPORT int32_t GetSaveDataFileCount(void)
{
    return savedata_count();
}

CHIMERA_EXPORT const char *GetSaveDataFileName(int32_t index)
{
    return savedata_name(index);
}

CHIMERA_EXPORT int64_t GetSaveDataFileSize(int32_t index)
{
    return savedata_size(index);
}

/* null: no address holds the disk whole, so it is read a window at a time */
CHIMERA_EXPORT const uint8_t *GetSaveDataFileBuffer(int32_t index)
{
    (void)index;
    return NULL;
}

CHIMERA_EXPORT uintptr_t GetSaveDataScratch(void)
{
    return (uintptr_t)g_saveWindow;
}

CHIMERA_EXPORT int64_t ReadSaveDataFile(int32_t index, int64_t offset, int64_t len)
{
    if (len > SAVEDATA_WINDOW) {
        len = SAVEDATA_WINDOW;
    }
    int64_t n = savedata_read(index, offset, g_saveWindow, len);
    return n < 0 ? 0 : n;
}

CHIMERA_EXPORT int GetMemoryDomainCount(void)
{
    return g_ramPtr == NULL ? 0 : (g_vramPtr != NULL ? 2 : 1);
}

CHIMERA_EXPORT const char *GetMemoryDomainName(int i)
{
    return i == 0 ? "System RAM" : i == 1 ? "Video RAM" : NULL;
}

CHIMERA_EXPORT uint8_t *GetMemoryDomainPtr(int i)
{
    return i == 0 ? g_ramPtr : i == 1 ? g_vramPtr : NULL;
}

CHIMERA_EXPORT int64_t GetMemoryDomainSize(int i)
{
    return i == 0 ? g_ramSize : i == 1 ? g_vramSize : 0;
}

CHIMERA_EXPORT int GetMemoryDomainWritable(int i)
{
    return i == 0 || i == 1;
}

/* the test scripts' measure: QEMU's state stream, and how much machine time
 * has passed */
CHIMERA_EXPORT int64_t GetStateSize(void)
{
    return write_state_stream();
}

CHIMERA_EXPORT uint8_t *GetStateData(void)
{
    return g_stateData;
}

CHIMERA_EXPORT int64_t GetMachineTimeNs(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

#else /* !CHIMERA_GUEST: the native reference */

/* The native reference: the same machine, run in the current folder (or
 * CHIMERA_DIR), which holds what the sandbox would have mounted - the
 * settings file, the slots file, the disk images and the firmware - under
 * the same names.
 *
 *   CHIMERA_FRAMES=n      frames to run
 *   CHIMERA_INPUT=file    input: lines "<frame> b<index>=<0|1>" and
 *                         "<frame> a<index>=<value>", applied before that
 *                         frame runs and held until changed
 *   CHIMERA_FRAMELOG=file a line a frame: frame, machine time, picture
 *                         size and hash, the sound's hash (and the RAM's
 *                         hash every CHIMERA_RAMHASH_EVERY frames)
 *   CHIMERA_AUDIO_OUT=file every frame's sound, 16-bit stereo at 44100 Hz
 *   CHIMERA_RAM_OUT=file  System RAM at the end
 *   CHIMERA_VIDEO_OUT=file the last picture: 12-byte header (w, h, 0), BGRA
 *   CHIMERA_STATE_OUT=file QEMU's state stream at the end
 *   CHIMERA_TIMING=1      frames a second, every 600 frames
 *   CHIMERA_ALLOW_PTRACE=1 a debugger may attach (sampling)
 *   CHIMERA_GOVERNOR_NS=n the governor's period (0: none), for measuring
 */

typedef struct { long frame; char kind; int index, value; } InputLine;

static InputLine *read_input(const char *path, int *count)
{
    *count = 0;
    if (path == NULL) {
        return NULL;
    }
    FILE *f = fopen(path, "r");
    if (f == NULL) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(1);
    }
    InputLine *v = NULL;
    int cap = 0;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        InputLine l;
        if (sscanf(line, "%ld %c%d=%d", &l.frame, &l.kind, &l.index, &l.value) != 4) {
            continue;
        }
        if (*count == cap) {
            cap = cap ? cap * 2 : 64;
            v = g_renew(InputLine, v, cap);
        }
        v[(*count)++] = l;
    }
    fclose(f);
    return v;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
#ifdef PR_SET_PTRACER
    /* CHIMERA_ALLOW_PTRACE: let a debugger that is not this program's parent
     * attach, for sampling where the time goes */
    if (getenv("CHIMERA_ALLOW_PTRACE")) {
        prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);
    }
#endif
    const char *dir = getenv("CHIMERA_DIR");
    if (dir != NULL && chdir(dir) != 0) {
        fprintf(stderr, "cannot enter %s\n", dir);
        return 1;
    }
    if (!chimera_init()) {
        fprintf(stderr, "Init failed: %s\n", g_loadError);
        return 1;
    }

    long frames = getenv("CHIMERA_FRAMES") ? strtol(getenv("CHIMERA_FRAMES"), NULL, 10) : 60;
    int n_input = 0;
    InputLine *input = read_input(getenv("CHIMERA_INPUT"), &n_input);
    FILE *log = getenv("CHIMERA_FRAMELOG") ? fopen(getenv("CHIMERA_FRAMELOG"), "w") : NULL;
    FILE *audio_out = getenv("CHIMERA_AUDIO_OUT") ? fopen(getenv("CHIMERA_AUDIO_OUT"), "wb") : NULL;
    long ram_every = getenv("CHIMERA_RAMHASH_EVERY") ? strtol(getenv("CHIMERA_RAMHASH_EVERY"), NULL, 10) : 0;
    const bool timing = getenv("CHIMERA_TIMING") != NULL;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    int next = 0;
    for (long i = 0; i < frames; i++) {
        while (next < n_input && input[next].frame <= i) {
            InputLine *l = &input[next++];
            if (l->kind == 'b' && l->index >= 0 && l->index < N_BUTTONS) {
                g_held[l->index] = l->value != 0;
            } else if (l->kind == 'a' && l->index >= 0 && l->index < N_AXES) {
                g_axis[l->index] = l->value;
            }
        }
        run_one_frame();
        if (audio_out) {
            fwrite(g_audio, 4, AUDIO_FRAMES, audio_out);
        }
        if (log) {
            uint32_t *pix = read_picture();
            fprintf(log, "%ld %" PRId64 " %dx%d %016" PRIx64 " snd %016" PRIx64, i,
                    qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), g_videoWidth,
                    g_videoHeight,
                    fnv1a(pix, (size_t)g_videoWidth * g_videoHeight * 4),
                    fnv1a(g_audio, sizeof g_audio));
            if (ram_every > 0 && (i + 1) % ram_every == 0 && g_ramPtr) {
                fprintf(log, " ram %016" PRIx64, fnv1a(g_ramPtr, (size_t)g_ramSize));
            }
            fputc('\n', log);
        }
        if (timing && (i + 1) % 600 == 0) {
            clock_gettime(CLOCK_MONOTONIC, &t1);
            double s = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
            fprintf(stderr, "[timing] %ld frames in %.1f s: %.1f frames a second\n",
                    i + 1, s, (double)(i + 1) / s);
        }
    }
    if (log) {
        fclose(log);
    }
    if (audio_out) {
        fclose(audio_out);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    fprintf(stderr, "chimera-driver: ran %ld frames in %.2f s (%.1f frames a second), machine time %" PRId64 " ns\n",
            frames, secs, frames / secs, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));

    const char *ram_out = getenv("CHIMERA_RAM_OUT");
    if (ram_out && g_ramPtr) {
        FILE *f = fopen(ram_out, "wb");
        if (f) {
            fwrite(g_ramPtr, 1, (size_t)g_ramSize, f);
            fclose(f);
        }
    }
    const char *video_out = getenv("CHIMERA_VIDEO_OUT");
    if (video_out) {
        uint32_t *pix = read_picture();
        FILE *f = fopen(video_out, "wb");
        if (f) {
            uint32_t hdr[3] = { (uint32_t)g_videoWidth, (uint32_t)g_videoHeight, 0 };
            fwrite(hdr, 4, 3, f);
            fwrite(pix, 4, (size_t)g_videoWidth * g_videoHeight, f);
            fclose(f);
        }
    }
    /* CHIMERA_SAVEDATA_OUT=dir: what Export Save Data writes, the hard disk
     * under its name, as the sandbox's exports read it */
    const char *savedata_out = getenv("CHIMERA_SAVEDATA_OUT");
    if (savedata_out) {
        for (int32_t i = 0; i < savedata_count(); i++) {
            char path[4096];
            snprintf(path, sizeof path, "%s/%s", savedata_out, savedata_name(i));
            FILE *f = fopen(path, "wb");
            const int64_t size = savedata_size(i);
            static uint8_t window[4 << 20];
            int64_t at = 0;
            while (f && at < size) {
                int64_t n = savedata_read(i, at, window, MIN((int64_t)sizeof window, size - at));
                if (n <= 0) {
                    break;
                }
                fwrite(window, 1, (size_t)n, f);
                at += n;
            }
            if (f) {
                fclose(f);
            }
            fprintf(stderr, "savedata %s %" PRId64 "%s\n", savedata_name(i), at, at == size ? "" : " (short)");
        }
    }
    const char *state_out = getenv("CHIMERA_STATE_OUT");
    if (state_out) {
        int64_t n = write_state_stream();
        FILE *f = fopen(state_out, "wb");
        if (n < 0 || f == NULL) {
            fprintf(stderr, "state stream failed\n");
            return 1;
        }
        fwrite(g_stateData, 1, (size_t)n, f);
        fclose(f);
    }
    fflush(stderr);
    _exit(0);
}

#endif /* !CHIMERA_GUEST */
