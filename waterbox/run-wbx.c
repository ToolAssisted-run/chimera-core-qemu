/* run-wbx: runs core.wbx under miniBox's host as Chimera's engine does, for
 * the test scripts. It mounts files under the names a project gives them,
 * runs frames with an input file, and writes what the native reference
 * writes (waterbox/chimera-driver.c, the CHIMERA_* variables), so the two
 * can be compared byte for byte.
 *
 * usage: run-wbx <core.wbx> [--mount <name>=<path>]... [--frames N]
 *          [--input F] [--framelog F] [--ramhash-every N]
 *          [--ram-out F] [--video-out F] [--state-out F]
 *          [--rerecord] [--save-at N --state-file F] [--load F]
 *          [--timing N] [--audio-out F]
 *
 * --rerecord   saves and loads miniBox's snapshot around every frame
 * --save-at N  after frame N (counted from 1), writes the snapshot to
 *              --state-file and goes on
 * --load F     loads a snapshot written by --save-at before the first frame,
 *              and numbers frames from the frame it was saved after
 * --timing N   says how many frames a second every N frames ran at
 * --no-state-loaded  with --rerecord: does not tell the core a state was
 *              loaded (for finding what a load changes)
 * --flush-every-frame  tells the core a state was loaded before every frame,
 *              with no load
 * --savedata-out DIR  after the last frame, writes what Export Save Data
 *              exports (the hard disk) into DIR under its name, read a window
 *              at a time as Chimera's engine reads it (issue 788)
 *
 * Based on the xemu core's run-wbx.c.
 */
#include "minibox.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

typedef struct { FILE *f; } freader;
static intptr_t file_read(uintptr_t ud, uint8_t *d, uintptr_t s)
{
    return (intptr_t)fread(d, 1, s, ((freader *)ud)->f);
}
static int32_t file_write(uintptr_t ud, const uint8_t *d, uintptr_t n)
{
    return fwrite(d, 1, n, (FILE *)ud) == n ? 0 : -1;
}

typedef struct { uint8_t *b; size_t len, cap, pos; } membuf;
static int32_t mem_write(uintptr_t ud, const uint8_t *d, uintptr_t n)
{
    membuf *m = (membuf *)ud;
    if (m->len + n > m->cap) {
        m->cap = (m->len + n) * 2 + 64;
        m->b = realloc(m->b, m->cap);
    }
    memcpy(m->b + m->len, d, n);
    m->len += n;
    return 0;
}
static intptr_t mem_read(uintptr_t ud, uint8_t *d, uintptr_t n)
{
    membuf *m = (membuf *)ud;
    uintptr_t avail = m->len - m->pos;
    if (n > avail) n = avail;
    memcpy(d, m->b + m->pos, n);
    m->pos += n;
    return (intptr_t)n;
}

typedef int (*intfn)(void);
typedef int64_t (*i64fn)(void);
typedef void (*voidfn)(void);
typedef void (*framefn)(uint64_t);
typedef void (*setfn)(int32_t, int32_t);
typedef const char *(*strfn)(void);
typedef uint8_t *(*bytesfn)(void);
typedef uint32_t *(*pixfn)(void);

static mb_host *g_h;

static uintptr_t proc(const char *n)
{
    mb_return r;
    wbx_get_proc_addr(g_h, n, &r);
    if (r.error_message[0] || !r.data) {
        fprintf(stderr, "get_proc %s: %s\n", n, r.error_message);
        exit(1);
    }
    return (uintptr_t)r.data;
}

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

typedef struct { long frame; char kind; int index, value; } InputLine;

/* the mmap arena of waterbox.config's memoryLayoutMiB */
#define MMAP_MIB 6144

int main(int argc, char **argv)
{
    const char *wbx = 0, *inputPath = 0, *logPath = 0, *ramOut = 0, *videoOut = 0;
    const char *stateOut = 0, *stateFile = 0, *loadPath = 0, *audioOut = 0, *layoutArg = 0;
    const char *savedataOut = 0;
    const char *mounts[64];
    int nmounts = 0;
    long frames = 60, ramEvery = 0, saveAt = -1;
    int rerecord = 0, noStateLoaded = 0, flushEveryFrame = 0;
    long timingEvery = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--mount") && i + 1 < argc && nmounts < 64) mounts[nmounts++] = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = strtol(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) inputPath = argv[++i];
        else if (!strcmp(argv[i], "--layout") && i + 1 < argc) layoutArg = argv[++i];
        else if (!strcmp(argv[i], "--framelog") && i + 1 < argc) logPath = argv[++i];
        else if (!strcmp(argv[i], "--ramhash-every") && i + 1 < argc) ramEvery = strtol(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--ram-out") && i + 1 < argc) ramOut = argv[++i];
        else if (!strcmp(argv[i], "--video-out") && i + 1 < argc) videoOut = argv[++i];
        else if (!strcmp(argv[i], "--state-out") && i + 1 < argc) stateOut = argv[++i];
        else if (!strcmp(argv[i], "--save-at") && i + 1 < argc) saveAt = strtol(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--state-file") && i + 1 < argc) stateFile = argv[++i];
        else if (!strcmp(argv[i], "--load") && i + 1 < argc) loadPath = argv[++i];
        else if (!strcmp(argv[i], "--rerecord")) rerecord = 1;
        else if (!strcmp(argv[i], "--no-state-loaded")) noStateLoaded = 1;
        else if (!strcmp(argv[i], "--flush-every-frame")) flushEveryFrame = 1;
        else if (!strcmp(argv[i], "--audio-out") && i + 1 < argc) audioOut = argv[++i];
        else if (!strcmp(argv[i], "--savedata-out") && i + 1 < argc) savedataOut = argv[++i];
        else if (!strcmp(argv[i], "--timing") && i + 1 < argc) timingEvery = strtol(argv[++i], 0, 0);
        else if (!wbx) wbx = argv[i];
        else { fprintf(stderr, "unknown argument %s\n", argv[i]); return 2; }
    }
    if (!wbx) {
        fprintf(stderr, "usage: run-wbx <core.wbx> [--mount name=path]... [--frames N] ...\n");
        return 2;
    }

    /* the input file: the same format the native reference reads */
    InputLine *input = NULL;
    int ninput = 0, capinput = 0;
    if (inputPath) {
        FILE *f = fopen(inputPath, "r");
        if (!f) { fprintf(stderr, "cannot read %s\n", inputPath); return 1; }
        char line[128];
        while (fgets(line, sizeof line, f)) {
            InputLine l;
            if (sscanf(line, "%ld %c%d=%d", &l.frame, &l.kind, &l.index, &l.value) != 4) continue;
            if (ninput == capinput) {
                capinput = capinput ? capinput * 2 : 64;
                input = realloc(input, capinput * sizeof *input);
            }
            input[ninput++] = l;
        }
        fclose(f);
    }

    FILE *wf = fopen(wbx, "rb");
    if (!wf) { fprintf(stderr, "cannot open %s\n", wbx); return 1; }
    /* waterbox.config's memoryLayoutMiB, in the same order; --layout
     * <sbrk>,<sealed>,<invisible>,<plain>,<mmap> in MiB gives another (the
     * test script's leg that runs the memory out on purpose) */
    mb_memory_layout_template layout = {
        (uintptr_t)512 << 20,   /* sbrk: glib */
        (uintptr_t)16 << 20,    /* sealed */
        (uintptr_t)320 << 20,   /* invisible: the 256 MiB of translated code, and room */
        (uintptr_t)256 << 20,   /* plain */
        (uintptr_t)MMAP_MIB << 20, /* mmap: RAM, coroutine stacks, the disk's writes */
    };
    if (layoutArg) {
        unsigned long m[5];
        if (sscanf(layoutArg, "%lu,%lu,%lu,%lu,%lu", &m[0], &m[1], &m[2], &m[3], &m[4]) != 5) {
            fprintf(stderr, "bad --layout %s\n", layoutArg);
            return 2;
        }
        layout.sbrk_size = (uintptr_t)m[0] << 20;
        layout.sealed_size = (uintptr_t)m[1] << 20;
        layout.invis_size = (uintptr_t)m[2] << 20;
        layout.plain_size = (uintptr_t)m[3] << 20;
        layout.mmap_size = (uintptr_t)m[4] << 20;
    }
    freader fr = { wf };
    mb_return r;
    wbx_create_host(&layout, "core.wbx", file_read, (uintptr_t)&fr, &r);
    fclose(wf);
    if (r.error_message[0]) { fprintf(stderr, "create: %s\n", r.error_message); return 1; }
    g_h = (mb_host *)r.data;

    for (int i = 0; i < nmounts; i++) {
        char name[256];
        const char *eq = strchr(mounts[i], '=');
        if (!eq || eq - mounts[i] >= (long)sizeof name) { fprintf(stderr, "bad --mount %s\n", mounts[i]); return 2; }
        memcpy(name, mounts[i], eq - mounts[i]);
        name[eq - mounts[i]] = 0;
        wbx_mount_file_path(g_h, name, eq + 1, &r);
        if (r.error_message[0]) { fprintf(stderr, "mount %s: %s\n", mounts[i], r.error_message); return 1; }
    }

    wbx_activate_host(g_h, &r);
    intfn Init = (intfn)proc("Init");
    if (Init() != 1) {
        strfn GetLoadError = (strfn)proc("GetLoadError");
        fprintf(stderr, "Init failed: %s\n", GetLoadError());
        return 1;
    }
    framefn FrameAdvance = (framefn)proc("FrameAdvance");
    setfn SetButton = (setfn)proc("SetButton");
    setfn SetAxis = (setfn)proc("SetAxis");
    voidfn StateLoaded = (voidfn)proc("StateLoaded");
    pixfn GetVideoBgra = (pixfn)proc("GetVideoBgra");
    intfn GetVideoWidth = (intfn)proc("GetVideoWidth");
    intfn GetVideoHeight = (intfn)proc("GetVideoHeight");
    i64fn GetMachineTimeNs = (i64fn)proc("GetMachineTimeNs");
    typedef int16_t *(*audiofn)(void);
    audiofn GetAudio = (audiofn)proc("GetAudio");
    intfn GetAudioSampleCount = (intfn)proc("GetAudioSampleCount");
    typedef uint8_t *(*ptrfn_i)(int);
    typedef int64_t (*i64fn_i)(int);
    ptrfn_i GetMemoryDomainPtr = (ptrfn_i)proc("GetMemoryDomainPtr");
    i64fn_i GetMemoryDomainSize = (i64fn_i)proc("GetMemoryDomainSize");

    wbx_deactivate_host(g_h, &r);
    wbx_seal(g_h, &r);
    if (r.error_message[0]) { fprintf(stderr, "seal: %s\n", r.error_message); return 1; }
    wbx_activate_host(g_h, &r);

    long first = 0;
    if (loadPath) {
        FILE *f = fopen(loadPath, "rb");
        if (!f) { fprintf(stderr, "cannot read %s\n", loadPath); return 1; }
        if (fread(&first, sizeof first, 1, f) != 1) { fprintf(stderr, "short state %s\n", loadPath); return 1; }
        freader lr = { f };
        wbx_load_state(g_h, file_read, (uintptr_t)&lr, &r);
        fclose(f);
        if (r.error_message[0]) { fprintf(stderr, "load_state: %s\n", r.error_message); return 1; }
        StateLoaded();
        fprintf(stderr, "run-wbx: loaded %s, saved after frame %ld\n", loadPath, first);
    }

    FILE *log = logPath ? fopen(logPath, "w") : NULL;
    FILE *af = audioOut ? fopen(audioOut, "wb") : NULL;
    membuf st = { 0 };
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int next = 0;
    /* the input that was held before the first frame run here */
    while (next < ninput && input[next].frame < first) {
        InputLine *l = &input[next++];
        if (l->kind == 'b') SetButton(l->index, l->value);
        else if (l->kind == 'a') SetAxis(l->index, l->value);
    }
    for (long i = first; i < first + frames; i++) {
        if (rerecord) {
            st.len = 0;
            wbx_save_state(g_h, mem_write, (uintptr_t)&st, &r);
            if (r.error_message[0]) { fprintf(stderr, "save_state: %s\n", r.error_message); return 1; }
            st.pos = 0;
            wbx_load_state(g_h, mem_read, (uintptr_t)&st, &r);
            if (r.error_message[0]) { fprintf(stderr, "load_state: %s\n", r.error_message); return 1; }
            if (!noStateLoaded) StateLoaded();
        } else if (flushEveryFrame) {
            StateLoaded();   /* what a load tells the core, with no load */
        }
        while (next < ninput && input[next].frame <= i) {
            InputLine *l = &input[next++];
            if (l->kind == 'b') SetButton(l->index, l->value);
            else if (l->kind == 'a') SetAxis(l->index, l->value);
        }
        FrameAdvance(0);
        if (af) {
            fwrite(GetAudio(), 4, (size_t)GetAudioSampleCount(), af);
        }
        if (log) {
            uint32_t *pix = GetVideoBgra();
            int w = GetVideoWidth(), h = GetVideoHeight();
            fprintf(log, "%ld %" PRId64 " %dx%d %016" PRIx64 " snd %016" PRIx64, i, GetMachineTimeNs(), w, h,
                    fnv1a(pix, (size_t)w * h * 4), fnv1a(GetAudio(), (size_t)GetAudioSampleCount() * 4));
            if (ramEvery > 0 && (i + 1) % ramEvery == 0) {
                fprintf(log, " ram %016" PRIx64, fnv1a(GetMemoryDomainPtr(0), (size_t)GetMemoryDomainSize(0)));
            }
            fputc('\n', log);
        }
        if (timingEvery > 0 && (i + 1 - first) % timingEvery == 0) {
            static struct timespec tl;
            struct timespec tn;
            clock_gettime(CLOCK_MONOTONIC, &tn);
            if (tl.tv_sec == 0 && tl.tv_nsec == 0) tl = t0;
            double ds = (double)(tn.tv_sec - tl.tv_sec) + (double)(tn.tv_nsec - tl.tv_nsec) / 1e9;
            fprintf(stderr, "run-wbx: frames %ld-%ld: %.1f frames a second\n", i + 1 - timingEvery, i, timingEvery / ds);
            tl = tn;
        }
        if (saveAt >= 0 && i + 1 == saveAt && stateFile) {
            FILE *f = fopen(stateFile, "wb");
            if (!f) { fprintf(stderr, "cannot write %s\n", stateFile); return 1; }
            long after = i + 1;
            fwrite(&after, sizeof after, 1, f);
            wbx_save_state(g_h, file_write, (uintptr_t)f, &r);
            fclose(f);
            if (r.error_message[0]) { fprintf(stderr, "save_state: %s\n", r.error_message); return 1; }
            fprintf(stderr, "run-wbx: state after frame %ld written to %s\n", after, stateFile);
        }
    }
    if (log) fclose(log);
    if (af) fclose(af);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    fprintf(stderr, "run-wbx: ran %ld frames in %.2f s (%.1f frames a second), machine time %" PRId64 " ns\n",
            frames, secs, frames / secs, GetMachineTimeNs());

    if (ramOut) {
        FILE *f = fopen(ramOut, "wb");
        if (!f) { fprintf(stderr, "cannot write %s\n", ramOut); return 1; }
        fwrite(GetMemoryDomainPtr(0), 1, (size_t)GetMemoryDomainSize(0), f);
        fclose(f);
    }
    if (videoOut) {
        uint32_t *pix = GetVideoBgra();
        uint32_t hdr[3] = { (uint32_t)GetVideoWidth(), (uint32_t)GetVideoHeight(), 0 };
        FILE *f = fopen(videoOut, "wb");
        if (!f) { fprintf(stderr, "cannot write %s\n", videoOut); return 1; }
        fwrite(hdr, 4, 3, f);
        fwrite(pix, 4, (size_t)hdr[0] * hdr[1], f);
        fclose(f);
    }
    if (stateOut) {
        i64fn GetStateSize = (i64fn)proc("GetStateSize");
        bytesfn GetStateData = (bytesfn)proc("GetStateData");
        int64_t size = GetStateSize();
        if (size < 0) { fprintf(stderr, "state stream failed\n"); return 1; }
        FILE *f = fopen(stateOut, "wb");
        if (!f) { fprintf(stderr, "cannot write %s\n", stateOut); return 1; }
        fwrite(GetStateData(), 1, (size_t)size, f);
        fclose(f);
    }
    if (savedataOut) {
        typedef int32_t (*countfn)(void);
        typedef const char *(*namefn)(int32_t);
        typedef int64_t (*sizefn)(int32_t);
        typedef int64_t (*readfn)(int32_t, int64_t, int64_t);
        typedef const uint8_t *(*scratchfn)(void);
        countfn count = (countfn)proc("GetSaveDataFileCount");
        namefn name = (namefn)proc("GetSaveDataFileName");
        sizefn size = (sizefn)proc("GetSaveDataFileSize");
        readfn read = (readfn)proc("ReadSaveDataFile");
        scratchfn scratch = (scratchfn)proc("GetSaveDataScratch");
        struct timespec e0, e1;
        clock_gettime(CLOCK_MONOTONIC, &e0);
        for (int32_t i = 0, n = count(); i < n; i++) {
            char path[4096];
            snprintf(path, sizeof path, "%s/%s", savedataOut, name(i));
            FILE *f = fopen(path, "wb");
            if (!f) { fprintf(stderr, "cannot write %s\n", path); return 1; }
            const int64_t total = size(i);
            int64_t at = 0;
            while (at < total) {
                int64_t got = read(i, at, total - at);
                if (got <= 0 || got > total - at) break;
                fwrite(scratch(), 1, (size_t)got, f);
                at += got;
            }
            fclose(f);
            clock_gettime(CLOCK_MONOTONIC, &e1);
            fprintf(stderr, "savedata %s %" PRId64 "%s in %.2f s\n", name(i), at, at == total ? "" : " (short)",
                    (double)(e1.tv_sec - e0.tv_sec) + (double)(e1.tv_nsec - e0.tv_nsec) / 1e9);
        }
    }
    wbx_deactivate_host(g_h, &r);
    return 0;
}
