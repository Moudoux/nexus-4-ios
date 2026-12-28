#pragma once
#include <stdint.h>
/* What the pretended kernel part has seen, and how it should behave. */
extern struct pretended {
    uint32_t jobs, lists, most_lists;
    uint64_t words;
    int slow;        /* a job never ends by itself */
    int plain_lists; /* the lists aren't commands: don't look into them */
} pretended;
