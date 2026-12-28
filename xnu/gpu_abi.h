#pragma once
/* What the GPU's kernel part (gpu_client.c) and the programs that use it (user/gputest.c) agree on. All calls take and give
 * 64-bit numbers, through IOConnectCallScalarMethod; GPU_SUBMIT_LISTS takes a table instead, through IOConnectCallMethod. */
#define GPU_CLASS "SGXDriver543" /* Apple's class, whose methods are replaced */
#define GPU_VERSION 1

enum { /* the calls: what goes in -> what comes out */
    GPU_INFO,   /* -> enum below */
    GPU_SUBMIT, /* address of a list of commands, words -> number of the job */
    GPU_WAIT,   /* number of the job, ms -> GPU_... bits below, first wrong address */
    GPU_MAP,    /* address in the program, bytes (whole pages) -> address for the GPU. Memory that the program can't write, the GPU can only read */
    GPU_UNMAP,  /* address for the GPU */
    GPU_SUBMIT_LISTS, /* struct gpu_list for each list, at most GPU_LISTS -> number of the one job that runs them all in turn */
    GPU_CALLS
};
#define GPU_LISTS 512u /* 4096 bytes: more isn't handed over inside the call */
struct gpu_list { unsigned address, words; };
enum { INFO_VERSION, INFO_SLICE, INFO_SLICE_BYTES, INFO_PROGRAMS, INFO_PAGES_HELD, INFO_JOBS, INFO_INTERRUPTS, INFO_FAULTS,
       INFO_RESETS, INFO_EARLY, INFO_LOST, INFO_COUNT };

/* How a job ended; 0 is good. */
#define GPU_BUSY 1u          /* not ended within the given time */
#define GPU_WRONG_ADDRESS 2u /* it used an address without a page; the rest of it ran */
#define GPU_ERROR 4u         /* the GPU reported an error */
#define GPU_STUCK 8u         /* ended by a reset */

/* IOConnectMapMemory with type 0 gives a program its piece of the GPU's memory; ask for it write-combined. */
#define GPU_MEMORY 0
