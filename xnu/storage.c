/* The kernel's memory disks on top of the eMMC: md0, the root, read only, and md1,
 * /private/var. Takes the place of the memory disk's strategy routine; the way there follows ios-jflte and 5420Xnu (GPL-3.0).
 *
 * This file and emmc.c lie in the code of the iPhone's video encoder driver, which
 * never starts here (build.py, DRIVER_AREA). */
#include "emmc.h"
#include "layout.h"
#include "storage.h"

typedef uint32_t u32;
typedef struct buf *buf_t;
struct uio { u32 vectors, count; int64_t offset; u32 space, direction; int32_t left; }; /* the start of it, from 0x800d4828 */
#define buf_flags ((u32 (*)(buf_t))0x800da9cd)
#define buf_seterror ((void (*)(buf_t, int))0x800da991)
#define buf_count ((u32 (*)(buf_t))0x800da9f9)
#define buf_setresid ((void (*)(buf_t, u32))0x800daa0d)
#define buf_blkno ((int64_t (*)(buf_t))0x800dac91)
#define buf_device ((u32 (*)(buf_t))0x800dacb9)
#define buf_map ((int (*)(buf_t, uint32_t **))0x800dad01)
#define buf_unmap ((int (*)(buf_t))0x800dad55)
#define buf_biodone ((void (*)(buf_t))0x800db15d)
#define mdevstrategy ((void (*)(buf_t))0x800d4461)
#define mdevrw ((int (*)(u32, struct uio *, int))0x800d4829)
#define uiomove64 ((int (*)(uint64_t, int, struct uio *))0x802b0345)
#define ml_io_map ((uintptr_t (*)(uintptr_t, u32))0x800c0bf5)
#define lock_alloc ((void *(*)(void))0x8032969d)
#define lock_take ((void (*)(void *))0x800c2ae9)
#define lock_give ((void (*)(void *))0x800c2b79)
/* The kernel's table of memory disks. */
struct mdev { u32 base, base_high, pages, flags, block_size, block_device, raw_device; void *block_node, *raw_node; };
#define MDEV ((volatile struct mdev *)0x8043d2bc)
#define MDEV_READY 1u
#define mdev_major (*(volatile int *)0x80403be0)
#define devfs_make_node ((void *(*)(u32, int, u32, u32, int, const char *, ...))0x80111c35)
#define B_READ 1u
#define EIO 5
#define EINVAL 22
#define EROFS 30

/* Set by build.py. Root from the eMMC: its first block and length. Or the test: the
 * RAM disk stays the root, but each read of it first reads the same place counted from
 * test_first on the eMMC, and compares that with a checksum per block. */
u32 root_first, root_blocks;
/* Blocks of 4096 bytes of the root that this image brings along, instead of what is on the eMMC: in rising order. */
u32 overlay_count;
const u32 *overlay_list, *overlay_data;
u32 var_on; /* md1 is there: VAR_FIRST and VAR_BLOCKS in layout.h */
u32 test_first, test_blocks;
const u32 *test_hashes;

static void *lock;
static u32 requests, blocks_read, writes, blocks_written, largest, bad_blocks, failures, refused, ticks_used, overlaid;

static void take_lock(void **which) {
    if (!*which) {
        void *fresh = lock_alloc(); /* two at once: one of them is lost, which is fine */
        __sync_bool_compare_and_swap(which, (void *)0, fresh);
    }
    lock_take(*which);
}

static void take(void) {
    take_lock(&lock);
    if (!emmc_base) emmc_base = ml_io_map(SDCC1_PA, 0x1000);
}

static int move_blocks(u32 first, u32 blocks, u32 *data, int writing) {
    int rc = 0;
    take();
    u32 start = dgt();
    for (u32 at = 0; at < blocks && !rc; at += EMMC_MAX_BLOCKS) {
        u32 n = blocks - at < EMMC_MAX_BLOCKS ? blocks - at : EMMC_MAX_BLOCKS;
        rc = writing ? emmc_write(first + at, n, data + at * 128) : emmc_read(first + at, n, data + at * 128);
        if (rc && failures++ < 8) {
            put(writing ? "[shim] eMMC write failed: " : "[shim] eMMC read failed: "); put_number(rc);
            put(" block "); put_number(first + at);
            put(" count "); put_number(n);
            put(" status "); put_hex(emmc_status);
            put(" card "); put_hex(emmc_response);
            put("\n");
        }
    }
    ticks_used += dgt() - start;
    if (writing) { writes++; blocks_written += blocks; } else { requests++; blocks_read += blocks; }
    if (blocks > largest) largest = blocks;
    lock_give(lock);
    return rc;
}

static int read_root(u32 at, u32 blocks, u32 *data) {
    int rc = move_blocks(root_first + at, blocks, data, 0);
    u32 low = 0, high = overlay_count; /* the first one that ends behind `at` */
    while (low < high) {
        u32 middle = (low + high) / 2;
        if (overlay_list[middle] * 8 + 8 <= at) low = middle + 1;
        else high = middle;
    }
    for (u32 i = low; i < overlay_count && overlay_list[i] * 8 < at + blocks && !rc; i++)
        for (u32 b = 0; b < 8; b++) {
            u32 to = overlay_list[i] * 8 + b - at;
            if (to >= blocks) continue; /* also when it lies before */
            for (u32 w = 0; w < 128; w++) data[to * 128 + w] = overlay_data[(i * 8 + b) * 128 + w];
            overlaid++;
        }
    return rc;
}

static void check(u32 at, u32 blocks, const u32 *data) {
    for (u32 i = 0; i < blocks; i++) {
        u32 h = 0x811c9dc5u;
        for (u32 w = 0; w < 128; w++) h = (h ^ *data++) * 0x01000193u;
        if (h != test_hashes[at + i] && bad_blocks++ < 8) {
            put("[shim] eMMC block differs: "); put_number(test_first + at + i); put("\n");
        }
    }
}

/* Where a request lies, in blocks of 512 bytes. */
static int place(buf_t bp, u32 minor, u32 limit, u32 *at, u32 *blocks) {
    uint64_t start = (uint64_t)buf_blkno(bp) * MDEV[minor].block_size;
    u32 count = buf_count(bp);
    if (buf_blkno(bp) < 0 || (start | count) & 511 || start >> 9 > limit || count >> 9 > limit - (u32)(start >> 9)) return EINVAL;
    *at = start >> 9;
    *blocks = count >> 9;
    return 0;
}

static void test_read(buf_t bp) {
    u32 at, blocks, *data;
    if (!(buf_flags(bp) & B_READ)) return;
    if (place(bp, 0, test_blocks, &at, &blocks)) { refused++; return; }
    if (!blocks || buf_map(bp, &data)) return;
    if ((uintptr_t)data & 3) refused++;
    else if (!move_blocks(test_first + at, blocks, data, 0)) check(at, blocks, data);
    buf_unmap(bp);
}

/* What IOFindBSDRoot does for md0 (0x8037b584), but without a raw device. */
static void add_var(void) {
    static u32 done;
    if (!var_on || !__sync_bool_compare_and_swap(&done, 0, 1)) return;
    volatile struct mdev *md = &MDEV[1];
    if (md->flags & MDEV_READY) { put("[shim] md1 is taken\n"); return; }
    md->base = md->base_high = 0;
    md->pages = VAR_BLOCKS / 8;
    md->block_size = 512;
    md->block_device = 1 | (u32)mdev_major << 24;
    md->block_node = devfs_make_node(md->block_device, 1, 0, 5, 0600, "md%d", 1);
    __asm__ volatile("dmb ish" : : : "memory");
    if (md->block_node) md->flags |= MDEV_READY;
    put(md->block_node ? "[shim] md1 added\n" : "[shim] md1 failed\n");
}

void md_strategy(buf_t bp) {
    drivers_run();
    u32 minor = buf_device(bp) & 0xffffff, at, blocks = 0, *data;
    int writing = !(buf_flags(bp) & B_READ), var = minor == 1 && var_on;
    if (!minor) { add_var(); speed_test_start(); } /* the first request for md0 comes after the device files exist */
    if (!var && (minor || !root_first)) {
        if (!minor && test_first) test_read(bp);
        mdevstrategy(bp);
        return;
    }
    int error = writing && !var ? EROFS : place(bp, minor, var ? VAR_BLOCKS : root_blocks, &at, &blocks);
    if (!error && blocks && !(error = buf_map(bp, &data))) {
        error = (uintptr_t)data & 3 ? EINVAL : (var ? move_blocks(VAR_FIRST + at, blocks, data, writing) : read_root(at, blocks, data)) ? EIO : 0;
        buf_unmap(bp);
    }
    if (error) {
        if (refused++ < 8) {
            put(var ? "[shim] md1" : "[shim] md0"); put(": refused with error "); put_number(error);
            put(writing ? ", write of " : ", read of "); put_number(buf_count(bp));
            put(" bytes at block "); put_number(buf_blkno(bp));
            put("\n");
        }
        buf_seterror(bp, error);
    }
    buf_setresid(bp, error ? buf_count(bp) : 0);
    buf_biodone(bp);
}

/* /dev/rmd0. The kernel's own routine would copy from memory. Goes through a buffer of
 * ours, because the program's memory may not be mapped here; uiomove64 copes with that.
 * It can fault in a page from md0, so this has its own lock. */
int md_read(u32 device, struct uio *uio, int flags) {
    static u32 bounce[EMMC_MAX_BLOCKS * 128];
    static void *bounce_lock;
    if (!root_first || device & 0xffffff) return mdevrw(device, uio, flags);
    uint64_t size = (uint64_t)root_blocks << 9;
    int error = 0;
    take_lock(&bounce_lock);
    while (!error && uio->left > 0 && uio->offset >= 0 && (uint64_t)uio->offset < size) {
        u32 at = uio->offset >> 9, skip = uio->offset & 511;
        u32 blocks = root_blocks - at < EMMC_MAX_BLOCKS ? root_blocks - at : EMMC_MAX_BLOCKS;
        u32 needed = (skip + (uint64_t)(u32)uio->left + 511) >> 9;
        if (needed < blocks) blocks = needed;
        u32 bytes = blocks * 512 - skip;
        if (bytes > (u32)uio->left) bytes = uio->left;
        error = read_root(at, blocks, bounce) ? EIO : uiomove64((uintptr_t)bounce + skip, bytes, uio);
    }
    lock_give(bounce_lock);
    return error;
}

int md_write(u32 device, struct uio *uio, int flags) {
    return !root_first || device & 0xffffff ? mdevrw(device, uio, flags) : EROFS;
}

/* From the timer interrupt, so only numbers and the log. */
void storage_report(void) {
    if (!requests && !writes && !refused) return;
    put("[shim] eMMC: "); put_number(requests);
    put(" reads, "); put_number(blocks_read);
    put(" blocks; "); put_number(writes);
    put(" writes, "); put_number(blocks_written);
    put(" blocks; largest "); put_number(largest);
    put(", "); put_number(ticks_used / 6750);
    put(" ms, "); put_number(failures);
    put(" failed, "); put_number(bad_blocks);
    put(" wrong, "); put_number(refused);
    put(" refused, "); put_number(overlaid);
    put(" from the image\n");
}
