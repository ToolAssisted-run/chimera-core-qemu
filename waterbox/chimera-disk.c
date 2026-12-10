/*
 * The disk a Chimera machine sees: an image the project mounted, never
 * written. Every write goes into an overlay in the machine's own memory,
 * so the image file stays as it is, the sandbox needs no writable file,
 * and what the guest wrote is part of every savestate.
 *
 * When a request completes is not this filter's business any more: the
 * read itself is synchronous (block/file-posix.c runs it in place, patch
 * 0002), and block/block-backend.c hands the completion to the device at
 * a fixed virtual instant after the request. So nothing of the host's
 * storage speed reaches the machine.
 *
 * Taken from the xemu core's block/chimera-latency.c (the overlay and its
 * mirror of copied sectors), with the frame-boundary pacing removed.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/coroutine.h"
#include "block/block-io.h"
#include "block/block_int.h"
#include "system/runstate.h"
#include "qobject/qdict.h"
#include "qapi/error.h"
#include "qemu/cutils.h"
#include <sys/mman.h>

/* cow=on keeps every write in an in-memory overlay and never touches the
 * underlying file: the image stays pristine on disk, the written state lives
 * in (savestated) memory, and the sandbox needs no writable host file at all.
 * Reads merge the overlay over the base.
 *
 * The overlay is chunked, and a chunk is per-SECTOR: each sector is either
 * still the base's, held as bytes, known to be zero, or a MIRROR - a sector
 * whose bytes are provably a stretch of a mounted image, held as that image
 * and an offset. A game installs itself: Prince of Persia copies 287 MB off
 * the DVD onto the hard disk in its first 2400 frames, and every savestate
 * carried that second copy of the disc (the machine's own memory in use was
 * 37 MB). The filter sees both ends of the copy - the DVD's reads and the
 * disk's writes both pass through it - so it remembers the last reads that
 * came straight off a base image, and a write whose bytes equal what one of
 * them read (compared, never assumed) is recorded as a mirror of that image
 * rather than stored. Any write that matches nothing is held as bytes, as
 * before, so nothing a game can do reads differently; a mirrored sector costs
 * eight bytes instead of 512.
 *
 * Deterministic: the decision depends only on the guest's sequence of reads
 * and writes, which is the machine's, so native and sandbox agree - and no
 * comparison ever waits, because every request already completes at the next
 * frame boundary whatever the host did meanwhile.
 */
#define COW_CHUNK 65536
#define COW_SECTOR 512
#define COW_SECTORS (COW_CHUNK / COW_SECTOR)

enum {
    SRC_BASE = -1, /* never written: the base image's */
    SRC_DATA = -2, /* held in the chunk's own bytes */
    SRC_ZERO = -3, /* written as zeros (write_zeroes) */
    /* >= 0: an offset in `src`'s base image holding exactly these bytes */
};

typedef struct CowChunk {
    guint8 *data;                 /* COW_CHUNK bytes, once a sector is held */
    BlockDriverState *src;        /* the filter the mirrored sectors read from */
    int64_t sector[COW_SECTORS];
} CowChunk;

typedef struct ChimeraDiskState {
    bool cow;
    GHashTable *overlay; /* chunk index -> CowChunk */
} ChimeraDiskState;

/* The last reads that came straight off a base image (no overlay in their
 * range), newest last: what a copy's writes are compared against. Shared by
 * every instance, because the copy goes from one device to another. */
#define RECENT_READS 64
#define MIRROR_MIN 2048  /* a write smaller than this is metadata, not a copy */
static struct { BlockDriverState *bs; int64_t offset, bytes; } recent_reads[RECENT_READS];
static unsigned recent_next;
/* where the copy will most likely continue: just past the last match */
static struct { BlockDriverState *bs; int64_t next; } copy_cursor;

/* Where the overlay's bytes live (issue 761). Not on the heap: a chunk's 64
 * KiB came from g_malloc0, so an installer's gigabyte of writes filled musl's
 * 512 MiB brk heap and then grew it in mmap'd pieces that double each time,
 * until one piece of 512 MiB found no room in a sandbox with 400 MiB free.
 * Here a chunk's bytes are carved from slabs of SLAB bytes mapped from the
 * sandbox's mmap arena, in order, and never given back (the overlay only
 * grows). A slab's pages are the sandbox's fresh zero pages until a sector is
 * written, so a sector never written costs no memory and is in no savestate,
 * where g_malloc0 wrote the whole 64 KiB at once. The slabs, the cursor and
 * the count are machine memory like the chunks, so a savestate takes them
 * back together. */
#define SLAB (32u << 20)
static guint8 *slab_next, *slab_end;
static uint64_t overlay_chunks;     /* chunks with bytes of their own */
static uint64_t overlay_said;       /* the last 256 MiB mark the log was told of */

static guint8 *cow_data_alloc(void)
{
    if (slab_next == NULL || slab_end - slab_next < COW_CHUNK) {
        void *p = mmap(NULL, SLAB, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            /* Said in words, then ended: the machine cannot go on without the
             * write it is making, and a write refused would be a disk that
             * lies to the guest. A savestate from before this still loads. */
            fprintf(stderr, "The machine's hard disk writes kept in memory reached %"
                    PRIu64 " MiB, and the core has no memory left for more. "
                    "A savestate from before this still loads.\n",
                    overlay_chunks * COW_CHUNK >> 20);
            fflush(stderr);
            abort();
        }
        slab_next = p;
        slab_end = slab_next + SLAB;
    }
    guint8 *d = slab_next;
    slab_next += COW_CHUNK;
    overlay_chunks++;
    const uint64_t mib = overlay_chunks * COW_CHUNK >> 20;
    if (mib >= overlay_said + 256) {
        overlay_said = mib - mib % 256;
        fprintf(stderr, "chimera-disk: %" PRIu64 " MiB of the hard disk's writes kept in memory\n", overlay_said);
    }
    return d;
}

static void cow_chunk_free(gpointer p)
{
    /* the chunk's bytes stay in their slab: an overlay is dropped only with
     * the machine */
    g_free(p);
}

static void remember_read(BlockDriverState *bs, int64_t offset, int64_t bytes)
{
    if (bytes < MIRROR_MIN) {
        return;
    }
    recent_reads[recent_next % RECENT_READS].bs = bs;
    recent_reads[recent_next % RECENT_READS].offset = offset;
    recent_reads[recent_next % RECENT_READS].bytes = bytes;
    recent_next++;
}

static int chimera_disk_open(BlockDriverState *bs, QDict *options,
                                int flags, Error **errp)
{
    ChimeraDiskState *st = bs->opaque;

    st->cow = false;
    const char *cow = qdict_get_try_str(options, "cow");
    if (cow) {
        st->cow = strcmp(cow, "on") == 0;
        qdict_del(options, "cow");
    }
    if (st->cow) {
        st->overlay = g_hash_table_new_full(g_int64_hash, g_int64_equal,
                                            g_free, cow_chunk_free);
        /* writes never reach the file, so open it read-only */
        flags &= ~BDRV_O_RDWR;
    }

    int ret = bdrv_open_file_child(NULL, options, "image", bs, errp);
    if (ret < 0) {
        return ret;
    }
    bs->supported_write_flags = BDRV_REQ_WRITE_UNCHANGED;
    bs->supported_zero_flags = BDRV_REQ_WRITE_UNCHANGED;
    return 0;
}

/* fetch-or-create the overlay chunk holding `chunk_idx`: every sector still
 * the base's, and no bytes of its own yet */
static CowChunk *cow_chunk_for_write(BlockDriverState *bs, int64_t chunk_idx)
{
    ChimeraDiskState *st = bs->opaque;
    CowChunk *c = g_hash_table_lookup(st->overlay, &chunk_idx);
    if (c) {
        return c;
    }
    c = g_new0(CowChunk, 1);
    for (int i = 0; i < COW_SECTORS; i++) {
        c->sector[i] = SRC_BASE;
    }
    int64_t *key = g_new(int64_t, 1);
    *key = chunk_idx;
    g_hash_table_insert(st->overlay, key, c);
    return c;
}

/* whether any overlay chunk lies in [offset, offset + bytes) */
static bool cow_touched(BlockDriverState *bs, int64_t offset, int64_t bytes)
{
    ChimeraDiskState *st = bs->opaque;
    for (int64_t c = offset / COW_CHUNK; c * COW_CHUNK < offset + bytes; c++) {
        if (g_hash_table_lookup(st->overlay, &c)) {
            return true;
        }
    }
    return false;
}

/* one sector of a chunk as the machine would read it, into `out` */
static int coroutine_fn GRAPH_RDLOCK
cow_sector_read(BlockDriverState *bs, CowChunk *c, int64_t chunk_idx, int s,
                guint8 *out)
{
    int64_t at = chunk_idx * COW_CHUNK + (int64_t)s * COW_SECTOR;
    switch (c->sector[s]) {
    case SRC_DATA:
        memcpy(out, c->data + s * COW_SECTOR, COW_SECTOR);
        return 0;
    case SRC_ZERO:
        memset(out, 0, COW_SECTOR);
        return 0;
    case SRC_BASE: {
        int64_t len = bdrv_co_getlength(bs->file->bs);
        memset(out, 0, COW_SECTOR);
        if (at < len) {
            return bdrv_co_pread(bs->file, at, MIN((int64_t)COW_SECTOR, len - at), out, 0);
        }
        return 0;
    }
    default:
        return bdrv_co_pread(c->src->file, c->sector[s], COW_SECTOR, out, 0);
    }
}

/* the sector becomes bytes of the chunk's own, holding what it held */
static int coroutine_fn GRAPH_RDLOCK
cow_sector_materialise(BlockDriverState *bs, CowChunk *c, int64_t chunk_idx, int s)
{
    if (c->sector[s] == SRC_DATA) {
        return 0;
    }
    if (!c->data) {
        c->data = cow_data_alloc();
    }
    int ret = cow_sector_read(bs, c, chunk_idx, s, c->data + s * COW_SECTOR);
    if (ret < 0) {
        return ret;
    }
    c->sector[s] = SRC_DATA;
    return 0;
}

/* copy any overlaid sectors over a buffer just read from the base: bytes
 * from the chunk, zeros, or the mirrored image - the last in runs, since a
 * copied file is contiguous in both places */
static int coroutine_fn GRAPH_RDLOCK
cow_apply_overlay(BlockDriverState *bs, int64_t offset, int64_t bytes, guint8 *buf)
{
    ChimeraDiskState *st = bs->opaque;
    for (int64_t ci = offset / COW_CHUNK; ci * COW_CHUNK < offset + bytes; ci++) {
        CowChunk *c = g_hash_table_lookup(st->overlay, &ci);
        if (!c) {
            continue;
        }
        int64_t cs = ci * COW_CHUNK;
        int64_t from = MAX(offset, cs);
        int64_t to = MIN(offset + bytes, cs + (int64_t)COW_CHUNK);
        /* a partial sector at either edge: through a sector buffer */
        for (int64_t at = from; at < to; ) {
            int s = (int)((at - cs) / COW_SECTOR);
            int64_t sec_start = cs + (int64_t)s * COW_SECTOR;
            int64_t sec_end = sec_start + COW_SECTOR;
            int64_t n = MIN(to, sec_end) - at;
            if (c->sector[s] == SRC_BASE) {
                at += n;
                continue;
            }
            if (at != sec_start || n != COW_SECTOR) {
                guint8 sec[COW_SECTOR];
                int ret = cow_sector_read(bs, c, ci, s, sec);
                if (ret < 0) {
                    return ret;
                }
                memcpy(buf + (at - offset), sec + (at - sec_start), n);
                at += n;
                continue;
            }
            if (c->sector[s] >= 0) {
                /* a run of mirrored sectors that follow each other in the
                 * source too: one read */
                int64_t src = c->sector[s];
                int64_t run = COW_SECTOR;
                int k = s + 1;
                while (at + run + COW_SECTOR <= to && k < COW_SECTORS
                       && c->sector[k] == src + run) {
                    run += COW_SECTOR;
                    k++;
                }
                int ret = bdrv_co_pread(c->src->file, src, run, buf + (at - offset), 0);
                if (ret < 0) {
                    return ret;
                }
                at += run;
                continue;
            }
            if (c->sector[s] == SRC_ZERO) {
                memset(buf + (at - offset), 0, COW_SECTOR);
            } else {
                memcpy(buf + (at - offset), c->data + s * COW_SECTOR, COW_SECTOR);
            }
            at += COW_SECTOR;
        }
    }
    return 0;
}

/* Where, if anywhere, a base image holds exactly these bytes: the copy's
 * cursor first (the next piece of a file being copied), then the start of
 * each recent read, newest first. Compared byte for byte. */
static BlockDriverState * coroutine_fn GRAPH_RDLOCK
cow_find_source(const guint8 *buf, int64_t bytes, int64_t *src_offset)
{
    guint8 *tmp = g_malloc(bytes);
    BlockDriverState *found = NULL;
    for (int i = -1; i < RECENT_READS && !found; i++) {
        BlockDriverState *src;
        int64_t at;
        if (i < 0) {
            if (!copy_cursor.bs) {
                continue;
            }
            src = copy_cursor.bs;
            at = copy_cursor.next;
        } else {
            unsigned k = (recent_next + RECENT_READS - 1 - (unsigned)i) % RECENT_READS;
            src = recent_reads[k].bs;
            if (!src || recent_reads[k].bytes < bytes) {
                continue;
            }
            at = recent_reads[k].offset;
        }
        int64_t len = bdrv_co_getlength(src->file->bs);
        if (at < 0 || at + bytes > len) {
            continue;
        }
        if (bdrv_co_pread(src->file, at, bytes, tmp, 0) < 0) {
            continue;
        }
        if (memcmp(tmp, buf, bytes) == 0) {
            found = src;
            *src_offset = at;
        }
    }
    g_free(tmp);
    return found;
}

/* the bytes of one write into the overlay, as a mirror where a source was
 * found and as bytes where not */
static int coroutine_fn GRAPH_RDLOCK
cow_write(BlockDriverState *bs, int64_t offset, int64_t bytes, const guint8 *buf,
          BlockDriverState *src, int64_t src_offset)
{
    for (int64_t done = 0; done < bytes; ) {
        int64_t pos = offset + done;
        int64_t ci = pos / COW_CHUNK;
        CowChunk *c = cow_chunk_for_write(bs, ci);
        int64_t cs = ci * COW_CHUNK;
        int s = (int)((pos - cs) / COW_SECTOR);
        int64_t sec_start = cs + (int64_t)s * COW_SECTOR;
        int64_t n = MIN(bytes - done, sec_start + COW_SECTOR - pos);
        const bool whole = pos == sec_start && n == COW_SECTOR;
        /* a chunk mirrors one image; a second one's sectors are held as bytes */
        const bool mirror = whole && src && (c->src == NULL || c->src == src);
        if (mirror) {
            c->src = src;
            c->sector[s] = src_offset + done;
        } else if (whole && buffer_is_zero(buf + done, COW_SECTOR)) {
            /* a sector of zeros is said, not held: it reads back the same */
            c->sector[s] = SRC_ZERO;
        } else {
            int ret = cow_sector_materialise(bs, c, ci, s);
            if (ret < 0) {
                return ret;
            }
            memcpy(c->data + (pos - cs), buf + done, n);
        }
        done += n;
    }
    return 0;
}

/* with cow on, the child is strictly read-only: writes live in the overlay,
 * so no write permission may propagate down - the image may well be a
 * read-only mount */
static void chimera_disk_child_perm(BlockDriverState *bs, BdrvChild *c,
                                       BdrvChildRole role,
                                       BlockReopenQueue *reopen_queue,
                                       uint64_t perm, uint64_t shared,
                                       uint64_t *nperm, uint64_t *nshared)
{
    ChimeraDiskState *st = bs->opaque;
    bdrv_default_perms(bs, c, role, reopen_queue, perm, shared, nperm, nshared);
    if (st->cow) {
        *nperm &= ~(BLK_PERM_WRITE | BLK_PERM_RESIZE |
                    BLK_PERM_WRITE_UNCHANGED);
        *nshared = BLK_PERM_ALL;
    }
}

static int64_t coroutine_fn GRAPH_RDLOCK
chimera_disk_co_getlength(BlockDriverState *bs)
{
    return bdrv_co_getlength(bs->file->bs);
}

static int coroutine_fn GRAPH_RDLOCK
chimera_disk_co_preadv(BlockDriverState *bs, int64_t offset, int64_t bytes,
                          QEMUIOVector *qiov, BdrvRequestFlags flags)
{
    ChimeraDiskState *st = bs->opaque;
    int ret;
    if (st->cow) {
        guint8 *buf = g_malloc(bytes);
        ret = bdrv_co_pread(bs->file, offset, bytes, buf, flags);
        if (ret >= 0) {
            if (cow_touched(bs, offset, bytes)) {
                ret = cow_apply_overlay(bs, offset, bytes, buf);
            } else {
                /* straight off the image: what a copy's writes may match */
                remember_read(bs, offset, bytes);
            }
        }
        if (ret >= 0) {
            qemu_iovec_from_buf(qiov, 0, buf, bytes);
        }
        g_free(buf);
    } else {
        ret = bdrv_co_preadv(bs->file, offset, bytes, qiov, flags);
    }
    return ret;
}

static int coroutine_fn GRAPH_RDLOCK
chimera_disk_co_pwritev(BlockDriverState *bs, int64_t offset, int64_t bytes,
                           QEMUIOVector *qiov, BdrvRequestFlags flags)
{
    ChimeraDiskState *st = bs->opaque;
    int ret = 0;
    if (st->cow) {
        guint8 *buf = g_malloc(bytes);
        qemu_iovec_to_buf(qiov, 0, buf, bytes);
        BlockDriverState *src = NULL;
        int64_t src_offset = 0;
        if (bytes >= MIRROR_MIN) {
            src = cow_find_source(buf, bytes, &src_offset);
        }
        if (src) {
            copy_cursor.bs = src;
            copy_cursor.next = src_offset + bytes;
        }
        ret = cow_write(bs, offset, bytes, buf, src, src_offset);
        g_free(buf);
    } else {
        ret = bdrv_co_pwritev(bs->file, offset, bytes, qiov, flags);
    }
    return ret;
}

static int coroutine_fn GRAPH_RDLOCK
chimera_disk_co_pwrite_zeroes(BlockDriverState *bs, int64_t offset,
                                 int64_t bytes, BdrvRequestFlags flags)
{
    ChimeraDiskState *st = bs->opaque;
    int ret = 0;
    if (st->cow) {
        for (int64_t done = 0; done < bytes && ret >= 0; ) {
            int64_t pos = offset + done;
            int64_t ci = pos / COW_CHUNK;
            CowChunk *c = cow_chunk_for_write(bs, ci);
            int64_t cs = ci * COW_CHUNK;
            int s = (int)((pos - cs) / COW_SECTOR);
            int64_t sec_start = cs + (int64_t)s * COW_SECTOR;
            int64_t n = MIN(bytes - done, sec_start + COW_SECTOR - pos);
            if (pos == sec_start && n == COW_SECTOR) {
                c->sector[s] = SRC_ZERO;
            } else {
                ret = cow_sector_materialise(bs, c, ci, s);
                if (ret >= 0) {
                    memset(c->data + (pos - cs), 0, n);
                }
            }
            done += n;
        }
    } else {
        ret = bdrv_co_pwrite_zeroes(bs->file, offset, bytes, flags);
    }
    return ret;
}

static int coroutine_fn GRAPH_RDLOCK
chimera_disk_co_pdiscard(BlockDriverState *bs, int64_t offset, int64_t bytes)
{
    ChimeraDiskState *st = bs->opaque;
    int ret = 0;
    if (!st->cow) {
        ret = bdrv_co_pdiscard(bs->file, offset, bytes);
    }
    return ret;
}

static int coroutine_fn GRAPH_RDLOCK
chimera_disk_co_flush(BlockDriverState *bs)
{
    ChimeraDiskState *st = bs->opaque;
    int ret = 0;
    if (!st->cow) {
        ret = bdrv_co_flush(bs->file->bs);
    }
    return ret;
}

/* ---- Export Save Data (Chimera issue 788, user-decided 2026-12-10) -------
 *
 * The image as the machine has it now: the file the project gave, with every
 * sector the overlay holds laid over it. The overlay sits under the image's
 * format driver (raw or qcow2: the drive is format -> chimera-disk -> file),
 * so these bytes are the image FILE's, in its own format: a qcow2 comes out a
 * qcow2, its own tables included, grown where QEMU's qcow2 driver grew it. At
 * a frame boundary the qcow2 driver holds no table it has not written into
 * the overlay: every frame ends with vm_stop(), which flushes every disk
 * (bdrv_flush_all in system/cpus.c).
 *
 * Read with the system's own calls, never through the block layer, and only
 * read: no request is made, no coroutine runs, and no read is remembered for
 * the copy matching above (remember_read), so an export between two frames
 * changes nothing of the machine. The project's file is only opened to read:
 * it stays as it was. */

int64_t chimera_disk_export_size(BlockDriverState *bs);
int64_t chimera_disk_export_read(BlockDriverState *bs, int64_t offset,
                                 uint8_t *buf, int64_t len);

/* the file under a chimera-disk node, opened to read */
static int export_open(BlockDriverState *filter)
{
    if (filter == NULL || filter->file == NULL || filter->file->bs == NULL) {
        return -1;
    }
    return open(filter->file->bs->filename, O_RDONLY);
}

static int64_t export_base_length(BlockDriverState *bs)
{
    int fd = export_open(bs);
    if (fd < 0) {
        return -1;
    }
    off_t end = lseek(fd, 0, SEEK_END);
    close(fd);
    return end;
}

/* the image's length: the file's, or past it where the guest's writes (a
 * qcow2's new clusters) went further */
int64_t chimera_disk_export_size(BlockDriverState *bs)
{
    ChimeraDiskState *st = bs->opaque;
    int64_t end = export_base_length(bs);
    if (end < 0) {
        return -1;
    }
    if (st->cow && st->overlay) {
        GHashTableIter it;
        gpointer key, value;
        g_hash_table_iter_init(&it, st->overlay);
        while (g_hash_table_iter_next(&it, &key, &value)) {
            const CowChunk *c = value;
            for (int s = COW_SECTORS - 1; s >= 0; s--) {
                if (c->sector[s] != SRC_BASE) {
                    end = MAX(end, *(int64_t *)key * COW_CHUNK + (int64_t)(s + 1) * COW_SECTOR);
                    break;
                }
            }
        }
    }
    return end;
}

static int64_t export_pread(int fd, uint8_t *buf, int64_t len, int64_t at)
{
    int64_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, buf + done, (size_t)(len - done), (off_t)(at + done));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        done += n;
    }
    return done;
}

/* [offset, offset + len) of the image into buf; the bytes given, or -1 */
int64_t chimera_disk_export_read(BlockDriverState *bs, int64_t offset,
                                 uint8_t *buf, int64_t len)
{
    ChimeraDiskState *st = bs->opaque;
    const int64_t size = chimera_disk_export_size(bs);
    if (size < 0 || offset < 0 || len < 0) {
        return -1;
    }
    if (offset >= size || len == 0) {
        return 0;
    }
    len = MIN(len, size - offset);

    /* the file's bytes, zeros past its end */
    int fd = export_open(bs);
    if (fd < 0) {
        return -1;
    }
    int64_t got = export_pread(fd, buf, len, offset);
    close(fd);
    memset(buf + got, 0, (size_t)(len - got));
    if (!st->cow || st->overlay == NULL) {
        return len;
    }

    /* then every sector the overlay holds in the range, over them */
    BlockDriverState *src_bs = NULL;   /* the image the last mirror came from */
    int src_fd = -1;
    int64_t ret = len;
    for (int64_t ci = offset / COW_CHUNK; ci * COW_CHUNK < offset + len && ret >= 0; ci++) {
        const CowChunk *c = g_hash_table_lookup(st->overlay, &ci);
        if (c == NULL) {
            continue;
        }
        const int64_t cs = ci * COW_CHUNK;
        for (int s = 0; s < COW_SECTORS; s++) {
            const int64_t sec = cs + (int64_t)s * COW_SECTOR;
            const int64_t from = MAX(offset, sec);
            const int64_t to = MIN(offset + len, sec + COW_SECTOR);
            if (from >= to || c->sector[s] == SRC_BASE) {
                continue;
            }
            uint8_t *dst = buf + (from - offset);
            const int64_t n = to - from;
            if (c->sector[s] == SRC_DATA) {
                memcpy(dst, c->data + s * COW_SECTOR + (from - sec), (size_t)n);
            } else if (c->sector[s] == SRC_ZERO) {
                memset(dst, 0, (size_t)n);
            } else {
                /* a mirror: the same bytes at an offset of another image */
                if (c->src != src_bs) {
                    if (src_fd >= 0) {
                        close(src_fd);
                    }
                    src_bs = c->src;
                    src_fd = export_open(src_bs);
                }
                if (src_fd < 0 || export_pread(src_fd, dst, n, c->sector[s] + (from - sec)) != n) {
                    ret = -1;
                    break;
                }
            }
        }
    }
    if (src_fd >= 0) {
        close(src_fd);
    }
    return ret;
}

static BlockDriver bdrv_chimera_disk = {
    .format_name            = "chimera-disk",
    .instance_size          = sizeof(ChimeraDiskState),
    .is_filter              = true,

    .bdrv_open              = chimera_disk_open,
    .bdrv_child_perm        = chimera_disk_child_perm,
    .bdrv_co_getlength      = chimera_disk_co_getlength,

    .bdrv_co_preadv         = chimera_disk_co_preadv,
    .bdrv_co_pwritev        = chimera_disk_co_pwritev,
    .bdrv_co_pwrite_zeroes  = chimera_disk_co_pwrite_zeroes,
    .bdrv_co_pdiscard       = chimera_disk_co_pdiscard,
    .bdrv_co_flush          = chimera_disk_co_flush,
};

static void bdrv_chimera_disk_init(void)
{
    bdrv_register(&bdrv_chimera_disk);
}

block_init(bdrv_chimera_disk_init);
