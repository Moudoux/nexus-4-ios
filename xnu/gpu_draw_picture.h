#pragma once
/* What the two drawing tests share, gpu_draw_test.c without iOS and user/gputest.c in it: triangles, which pixels they cover,
 * and Mesa's commands with our addresses filled in. */
#include <stdint.h>
typedef uint32_t u32; /* as in board.h, for the commands */
#include "gpu_draw_commands.h"

#define SIDE 256u /* pixels */
#define PIXELS (SIDE * SIDE)
#define EMPTY(i) (0xB3000000u | ((i) & 0x3FFFF) << 2) /* as a command: do nothing; as a pixel: none of our colours */

/* Pages of a test's memory for the GPU. Those nobody should touch are compared too. */
enum { LIST, VERTICES, PLAIN_CODE, GRADIENT_CODE = 4, SPARE = 6, PICTURE_PAGE = 11, PICTURE_PAGES = 64, PAGES = 80 };

/* Corners in quarters of a pixel, so a pixel's middle is at 4x + 2, 4y + 2. */
struct point { int x, y; };
struct triangle { struct point corner[3]; };

static const struct triangle first = {{{102, 153}, {973, 359}, {460, 946}}}, moved = {{{901, 120}, {140, 333}, {611, 890}}},
                             again = {{{80, 873}, {321, 97}, {931, 642}}}, steep = {{{242, 281}, {683, 370}, {392, 721}}},
                             small = {{{33, 34}, {122, 41}, {48, 115}}},
                             halves[2] = {{{{128, 128}, {896, 128}, {896, 896}}}, {{{128, 128}, {896, 896}, {128, 896}}}};

/* Called for every pixel, so without a call and without writes to the stack: the phone's RAM isn't cached in the bare test. */
#define FAST static inline __attribute__((always_inline))
FAST int edge(struct point a, struct point b, struct point p) { return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x); }

FAST int weights(const struct triangle *t, uint32_t pixel, int e[3]) { /* how much of each corner; returns the least */
    const struct point *c = t->corner, p = {(int)(pixel % SIDE) * 4 + 2, (int)(pixel / SIDE) * 4 + 2};
    int sign = edge(c[0], c[1], c[2]) < 0 ? -1 : 1, least = 0x7FFFFFFF;
    for (uint32_t i = 0; i < 3; i++) {
        e[i] = sign * edge(c[(i + 1) % 3], c[(i + 2) % 3], p);
        if (e[i] < least) least = e[i];
    }
    return least;
}

/* Which pixels it covers, the same as weights() > 0 and == 0, but by steps along each row, because it is needed for every picture. */
enum { OUTSIDE, INSIDE, ON_EDGE };
static void cover(const struct triangle *t, uint8_t *map) { /* PIXELS bytes */
    const struct point *c = t->corner, start = {2, 2};
    int sign = edge(c[0], c[1], c[2]) < 0 ? -1 : 1, row[3], right[3], down[3];
    for (uint32_t i = 0; i < 3; i++) {
        struct point a = c[(i + 1) % 3], b = c[(i + 2) % 3];
        row[i] = sign * edge(a, b, start);
        right[i] = -4 * sign * (b.y - a.y);
        down[i] = 4 * sign * (b.x - a.x);
    }
    for (uint32_t y = 0; y < SIDE; y++) {
        int p = row[0], q = row[1], r = row[2], dp = right[0], dq = right[1], dr = right[2];
        for (uint8_t *end = map + SIDE; map < end; map++, p += dp, q += dq, r += dr)
            *map = (p | q | r) < 0 ? OUTSIDE : p && q && r ? INSIDE : ON_EDGE;
        for (uint32_t i = 0; i < 3; i++) row[i] += down[i];
    }
}

static struct triangle some_triangle(uint32_t *seed) { /* the same ones in both tests, none very small */
    struct triangle t;
    int area;
    do {
        for (uint32_t i = 0; i < 6; i++) {
            *seed = *seed * 1664525u + 1013904223u;
            *(i & 1 ? &t.corner[i / 2].y : &t.corner[i / 2].x) = (int)(*seed >> 22);
        }
        area = edge(t.corner[0], t.corner[1], t.corner[2]);
    } while (area > -8000 && area < 8000); /* 250 pixels */
    return t;
}

/* Four bytes from 51, 102, 153 and 204, given by 1 to 4, red first. */
static const uint32_t fifths[] = {0, 0x3e4ccccd, 0x3ecccccd, 0x3f19999a, 0x3f4ccccd}; /* 0.2 to 0.8 */
static uint32_t colour_of(uint32_t digits) {
    return (digits >> 12) * 51 | (digits >> 8 & 15) * 51 << 8 | (digits >> 4 & 15) * 51 << 16 | (digits & 15) * 51 << 24;
}

static uint32_t place_of(int quarters) { /* from -1 to 1 across the picture, as a float: (quarters - 512) / 512, exact */
    int n = quarters - 512;
    uint32_t size = (uint32_t)(n < 0 ? -n : n), top;
    if (!n) return 0;
    top = 31 - (uint32_t)__builtin_clz(size);
    return (n < 0 ? 1u << 31 : 0) | (top - 9 + 127) << 23 | (size << (23 - top) & 0x7FFFFF);
}

#define CORNER_WORDS 24u
static void make_corners(const struct triangle *t, uint32_t *to) { /* place and colour: red, green, blue */
    for (uint32_t i = 0; i < 3; i++) {
        *to++ = place_of(t->corner[i].x);
        *to++ = place_of(t->corner[i].y);
        *to++ = 0;
        *to++ = 0x3f800000;
        for (uint32_t n = 0; n < 4; n++) *to++ = n == i || n == 3 ? 0x3f800000 : 0;
    }
}

/* Mesa's list with our addresses; colour 0: the gradient. pages: where the GPU sees the page LIST. Returns the words. */
#define LIST_WORDS 320u
_Static_assert(sizeof plain_list <= LIST_WORDS * 4 && sizeof gradient_list <= LIST_WORDS * 4, "a longer list");
static uint32_t make_list(uint32_t colour, uint32_t pages, uint32_t picture, uint32_t vertices, int mesas_invalidate, uint32_t *to) {
    const uint32_t *list = colour ? plain_list : gradient_list;
    const struct place *places = colour ? plain_places : gradient_places;
    uint32_t words = colour ? sizeof plain_list / 4 : sizeof gradient_list / 4;
    uint32_t n = colour ? sizeof plain_places / sizeof *places : sizeof gradient_places / sizeof *places;
    uint32_t code = pages + (colour ? PLAIN_CODE : GRADIENT_CODE) * 4096;
    for (uint32_t i = 0; i < words; i++) to[i] = list[i];
    for (; n--; places++) {
        uint32_t what = places->what, value = 0;
        if (what == VERTEX_CODE) value = code;
        else if (what == PIXEL_CODE) value = code + 4096;
        else if (what == VERTEX_SPARE) value = pages + SPARE * 4096;
        else if (what == PIXEL_SPARE) value = pages + (SPARE + 2) * 4096;
        else if (what == PICTURE) value = picture >> 1;
        else if (what == CORNERS) value = vertices;
        else if (what == COLOURS) value = vertices + 16;
        else if (what >= COLOUR) value = fifths[colour >> (12 - (what - COLOUR) * 4) & 15];
        else { /* INVALIDATE: three words that do nothing instead */
            if (!mesas_invalidate)
                for (uint32_t i = 0; i < 3; i++) to[places->at + i] = 0x80000000;
            continue;
        }
        to[places->at] = value;
    }
    return words;
}

/* The four pieces of shader code and the page each belongs to. */
static const struct { const uint32_t *words; uint32_t count, page; } shaders[] = {
    {plain_vertex_code, sizeof plain_vertex_code / 4, PLAIN_CODE}, {plain_pixel_code, sizeof plain_pixel_code / 4, PLAIN_CODE + 1},
    {gradient_vertex_code, sizeof gradient_vertex_code / 4, GRADIENT_CODE}, {gradient_pixel_code, sizeof gradient_pixel_code / 4, GRADIENT_CODE + 1}};

/* How far a pixel is from the gradient between the corners red, green and blue, in steps of 1 / area. */
FAST int gradient_error(const int e[3], int area, uint32_t is) {
    int most = 0;
    for (uint32_t n = 0; n < 4; n++) {
        int off = (int)(is >> n * 8 & 0xFF) * area - 255 * (n < 3 ? e[n] : area);
        if (off < 0) off = -off;
        if (off > most) most = off;
    }
    return most;
}
#define GRADIENT_BAD(error, area) (2 * (error) > 3 * (area)) /* 1, and half for the rounding */
