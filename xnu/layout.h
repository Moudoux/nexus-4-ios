/* Where things are, shared by the loader, the shim and build.py (which reads the
 * #define lines). Kernel addresses are for iOS 9.3.5 (13G36), iPhone 4S. */
#define VIRT 0x80000000
#define PHYS 0xB0000000
#define MEMSIZE 0x20000000
#define PAYLOAD 0x80240000    /* behind the loader */
#define RAMDISK 0x81800000    /* where the bootloader puts the boot image's ramdisk (mkboot.py) */
#define SHIM_DATA 0x81280000  /* virtual; starts with the log below */
#define FAKE_IO 0xD0000000    /* spare RAM that stands in for the iPhone's devices */
#define FAKE_AIC 0x0f200000   /* offsets in it, from the device tree */
#define FAKE_UART 0x02500000
#define PRAM 0xE0000000       /* the kernel's own panic log */

/* The two buffers iOS's frames are copied to, 32-bit pixels. In a range the Nexus 4 kernel keeps for its media firmware,
 * so the rescue image doesn't use it either and tools/screenshot.py can fetch the last frame after a run. */
#define FB_FIRST 0xA0000000
#define FB_BYTES 0x3C0000
#define FB_WIDTH 768
#define FB_HEIGHT 1280

/* Showing iOS's pictures where they are (xnu/screen_table.c): the display unit's page table, behind the GPU's, and two places where it sees
 * a picture. Without the table those would be addresses of the same unused RAM as the buffers', never of a device. */
#define SCREEN_TABLE 0xE1400000
#define SCREEN_TABLE_BYTES 0xC000 /* 16 KB, then 1 KB for each megabyte that is used */
#define SCREEN_SLOTS 0xA0800000
#define SCREEN_SLOT_BYTES 0x400000

/* The GPU's memory: RAM that neither iOS, the loader nor the log uses. Command ring and the number of the last finished
 * job; a page table per program (gpu_queue.c); then a piece of memory per program. */
#define GPU_CLIENTS 8
#define GPU_RING 0xE1000000
#define GPU_FENCE 0xE1008000
#define GPU_TABLES 0xE1100000
#define GPU_TABLE_BYTES 0x50000
#define GPU_SLICES 0xE2000000
#define GPU_SLICE_BYTES 0x3800000 /* 56 MB */
/* Where the GPU sees memory of iOS, page by page. Without a page table these would be addresses of RAM that nobody
 * uses, never of a device. */
#define GPU_WINDOW 0x91000000
#define GPU_WINDOW_BYTES 0xE000000

/* The only blocks of the phone's storage that our driver can write: /private/var, 2 GiB
 * into the userdata partition, behind the root file system. build.py checks that. */
#define VAR_FIRST 8294400
#define VAR_BLOCKS 4194304    /* 2 GiB */

/* The log: written through to RAM, so it survives a reset. */
#define LOG_MAGIC 0x474f4c58
#define LOG_STAGE 4           /* offsets */
#define LOG_POS 8
#define LOG_SCREEN 12         /* framebuffer address from the loader, or 0 */
#define LOG_IRQ 0x40          /* last interrupted pc, spsr, thread, count */
#define LOG_EXC 0x80          /* 4 x 0x100: undefined, prefetch abort, data abort, system call */
#define LOG_TEXT 0x1000
#define LOG_TEXT_SIZE 0x30000
#define STAGE_LOADER 0x11     /* the loader is about to jump */
#define STAGE_ENTRY 0x22      /* the kernel's entry code, MMU still off */
#define STAGE_TIMER 0x33      /* the shim's timer setup ran */
#define STAGE_TICK 0x44       /* the first timer interrupt */
