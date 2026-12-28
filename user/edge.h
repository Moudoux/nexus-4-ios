#pragma once
/* The phone has no Home button: a swipe up from the left two thirds of the bottom edge is one. edge_filter looks at every state of the
 * touch screen before iOS gets it and holds back a finger that comes down there until it is clear what it does. A tap or anything else is handed on
 * a little later, from where it began. The right third stays with iOS, for the Control Center.
 * In run m5-j-1 all six swipes from below were first seen in the very last row, and had risen 160 rows after 55 to 90 ms. */
#include <stdint.h>
#include "touch.h"
#define EDGE_ROWS 40                         /* of 2560: 20 pixels */
#define EDGE_RIGHT (TOUCH_WIDTH * 2 / 3)
#define EDGE_RISE 160                        /* so far up is Home */
#define EDGE_SIDE 60                         /* so far sideways isn't */
#define EDGE_WAIT (300 * TOUCH_TICKS_PER_MS) /* and nor is a finger that rests */
#define EDGE_TAP (40 * TOUCH_TICKS_PER_MS)   /* how long iOS sees a tap that was over when we knew */

struct edge {
    enum { EDGE_FREE, EDGE_HOLD, EDGE_PASS, EDGE_TAPPED, EDGE_OURS } phase;
    int finger;
    int x, y;
    uint32_t since;
};

static void edge_none(struct touch_state *out) {
    for (int i = 0; i < FINGERS; i++) out->finger[i].down = 0;
    out->count = 0;
}
static void edge_start(const struct edge *e, struct touch_state *out) { /* only that finger, where it came down */
    edge_none(out);
    out->finger[e->finger].down = 1;
    out->finger[e->finger].x = e->x;
    out->finger[e->finger].y = e->y;
    out->count = 1;
}

/* `state` comes in as the touch screen has it and goes out as iOS should see it. 1: press Home. */
static int edge_filter(struct edge *e, struct touch_state *state) {
    switch (e->phase) {
    case EDGE_FREE:
        if (!state->count) return 0;
        e->phase = EDGE_PASS;
        if (state->count > 1) return 0;
        for (e->finger = 0; !state->finger[e->finger].down;) if (++e->finger == FINGERS) return 0;
        e->x = state->finger[e->finger].x;
        e->y = state->finger[e->finger].y;
        if (e->y < TOUCH_HEIGHT - EDGE_ROWS || e->x >= EDGE_RIGHT) return 0;
        e->phase = EDGE_HOLD;
        e->since = state->ticks;
        edge_none(state);
        return 0;
    case EDGE_HOLD: {
        /* A finger that is gone keeps its last place, so this also sees a swipe that is over already. */
        int up = e->y - state->finger[e->finger].y, side = state->finger[e->finger].x - e->x;
        if (side < 0) side = -side;
        if (state->count > 1) {
            e->phase = EDGE_PASS;
        } else if (up >= EDGE_RISE && up > side) {
            e->phase = state->count ? EDGE_OURS : EDGE_FREE;
            edge_none(state);
            return 1;
        } else if (!state->finger[e->finger].down) {
            e->phase = EDGE_TAPPED;
            e->since = state->ticks;
            edge_start(e, state);
        } else if ((side >= EDGE_SIDE && side > up) || state->ticks - e->since >= EDGE_WAIT) {
            e->phase = EDGE_PASS;
            edge_start(e, state);
        } else edge_none(state);
        return 0;
    }
    case EDGE_TAPPED:
        if (state->ticks - e->since < EDGE_TAP) edge_start(e, state);
        else {
            e->phase = EDGE_FREE;
            edge_none(state);
        }
        return 0;
    case EDGE_OURS:
        if (!state->count) e->phase = EDGE_FREE;
        edge_none(state);
        return 0;
    case EDGE_PASS:
        if (!state->count) e->phase = EDGE_FREE;
    }
    return 0;
}
