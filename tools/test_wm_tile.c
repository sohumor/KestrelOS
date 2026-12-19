#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "kestrel_abi.h"
#include "wm_formation.h"
#include "wm_tile.h"

static void fail(const char *msg, int a, int b)
{
    fprintf(stderr, "wm_tile: %s (%d, %d)\n", msg, a, b);
    exit(1);
}

#define CHECK(cond) do { \
    if (!(cond)) fail(#cond, __LINE__, 0); \
} while (0)

static struct wm_form_rect rect(int x, int y, int w, int h)
{
    struct wm_form_rect r = { x, y, w, h };
    return r;
}

static void test_sort(void)
{
    int slots[4];
    int32_t keys[4];

    /* Equal keys keep their original relative order (stable). */
    slots[0] = 0; slots[1] = 1; slots[2] = 2; slots[3] = 3;
    keys[0] = 5; keys[1] = 5; keys[2] = 5; keys[3] = 5;
    wm_tile_sort(slots, keys, 4);
    CHECK(slots[0] == 0 && slots[1] == 1 && slots[2] == 2 && slots[3] == 3);
    CHECK(keys[0] == 5 && keys[1] == 5 && keys[2] == 5 && keys[3] == 5);

    /* Mixed keys: slots and keys move together, equal keys stay stable. */
    slots[0] = 10; slots[1] = 20; slots[2] = 30; slots[3] = 40;
    keys[0] = 2; keys[1] = 1; keys[2] = 2; keys[3] = 1;
    wm_tile_sort(slots, keys, 4);
    CHECK(slots[0] == 20 && slots[1] == 40 && slots[2] == 10 && slots[3] == 30);
    CHECK(keys[0] == 1 && keys[1] == 1 && keys[2] == 2 && keys[3] == 2);

    /* Negative keys sort below zero. */
    slots[0] = 0; slots[1] = 1; slots[2] = 2; slots[3] = 3;
    keys[0] = -3; keys[1] = 0; keys[2] = -7; keys[3] = 5;
    wm_tile_sort(slots, keys, 4);
    CHECK(slots[0] == 2 && slots[1] == 0 && slots[2] == 1 && slots[3] == 3);
    CHECK(keys[0] == -7 && keys[1] == -3 && keys[2] == 0 && keys[3] == 5);

    /* n = 0 and n = 1 are harmless. */
    wm_tile_sort(slots, keys, 0);
    slots[0] = 7;
    keys[0] = 9;
    wm_tile_sort(slots, keys, 1);
    CHECK(slots[0] == 7 && keys[0] == 9);
}

/* Master on the left half, three stack windows filling the right column
 * top/middle/bottom (the wingman-style split BSP produces at landscape
 * resolutions). */
static void test_pick_master_stack(void)
{
    struct wm_form_rect r[4];

    r[0] = rect(0, 0, 400, 800);      /* master, left */
    r[1] = rect(410, 0, 590, 264);    /* stack top */
    r[2] = rect(410, 274, 590, 264);  /* stack middle */
    r[3] = rect(410, 548, 590, 252);  /* stack bottom */

    CHECK(wm_dir_pick(r, 4, 0, K_WIN_DIR_RIGHT) == 2);
    CHECK(wm_dir_pick(r, 4, 1, K_WIN_DIR_LEFT) == 0);
    CHECK(wm_dir_pick(r, 4, 2, K_WIN_DIR_LEFT) == 0);
    CHECK(wm_dir_pick(r, 4, 3, K_WIN_DIR_LEFT) == 0);
    CHECK(wm_dir_pick(r, 4, 2, K_WIN_DIR_UP) == 1);
    CHECK(wm_dir_pick(r, 4, 2, K_WIN_DIR_DOWN) == 3);
    CHECK(wm_dir_pick(r, 4, 1, K_WIN_DIR_UP) == -1);
    CHECK(wm_dir_pick(r, 4, 3, K_WIN_DIR_DOWN) == -1);
}

static void test_pick_grid(void)
{
    struct wm_form_rect r[4];

    r[0] = rect(0, 0, 400, 400);      /* top-left */
    r[1] = rect(410, 0, 400, 400);    /* top-right */
    r[2] = rect(0, 410, 400, 400);    /* bottom-left */
    r[3] = rect(410, 410, 400, 400);  /* bottom-right */

    CHECK(wm_dir_pick(r, 4, 0, K_WIN_DIR_RIGHT) == 1);
    CHECK(wm_dir_pick(r, 4, 0, K_WIN_DIR_DOWN) == 2);
    CHECK(wm_dir_pick(r, 4, 0, K_WIN_DIR_LEFT) == -1);
    CHECK(wm_dir_pick(r, 4, 0, K_WIN_DIR_UP) == -1);
    CHECK(wm_dir_pick(r, 4, 1, K_WIN_DIR_LEFT) == 0);
    CHECK(wm_dir_pick(r, 4, 1, K_WIN_DIR_DOWN) == 3);
    CHECK(wm_dir_pick(r, 4, 1, K_WIN_DIR_RIGHT) == -1);
    CHECK(wm_dir_pick(r, 4, 1, K_WIN_DIR_UP) == -1);
    CHECK(wm_dir_pick(r, 4, 2, K_WIN_DIR_RIGHT) == 3);
    CHECK(wm_dir_pick(r, 4, 2, K_WIN_DIR_UP) == 0);
    CHECK(wm_dir_pick(r, 4, 2, K_WIN_DIR_LEFT) == -1);
    CHECK(wm_dir_pick(r, 4, 2, K_WIN_DIR_DOWN) == -1);
    CHECK(wm_dir_pick(r, 4, 3, K_WIN_DIR_LEFT) == 2);
    CHECK(wm_dir_pick(r, 4, 3, K_WIN_DIR_UP) == 1);
    CHECK(wm_dir_pick(r, 4, 3, K_WIN_DIR_RIGHT) == -1);
    CHECK(wm_dir_pick(r, 4, 3, K_WIN_DIR_DOWN) == -1);
}

static void test_pick_monocle_and_degenerate(void)
{
    struct wm_form_rect same[3];

    /* Identical rects (monocle): no centre is strictly beyond another. */
    same[0] = rect(10, 10, 800, 600);
    same[1] = rect(10, 10, 800, 600);
    same[2] = rect(10, 10, 800, 600);
    for (unsigned d = 0; d < 4; d++)
        for (int i = 0; i < 3; i++)
            CHECK(wm_dir_pick(same, 3, i, d) == -1);

    /* Only non-overlapping candidates: nearest by d+p wins. Doubled
     * centres make r[0] (100,100), r[1] (1100,700) d=600 p=1000 sum=1600,
     * r[2] (1100,1300) d=1200 p=1000 sum=2200, r[3] (400,600)
     * d=500 p=300 sum=800 -> r[3]. */
    {
        struct wm_form_rect r[4];

        r[0] = rect(0, 0, 100, 100);
        r[1] = rect(500, 300, 100, 100);
        r[2] = rect(500, 600, 100, 100);
        r[3] = rect(150, 250, 100, 100);
        CHECK(wm_dir_pick(r, 4, 0, K_WIN_DIR_DOWN) == 3);
    }

    /* An overlapping candidate always beats a non-overlapping one, even
     * when the non-overlapping one's d+p is smaller: r[1] overlaps the x
     * span (d=800, p=0), r[2] does not (d+p=700). */
    {
        struct wm_form_rect r[3];

        r[0] = rect(0, 0, 100, 100);
        r[1] = rect(0, 400, 100, 100);
        r[2] = rect(150, 200, 100, 100);
        CHECK(wm_dir_pick(r, 3, 0, K_WIN_DIR_DOWN) == 1);
    }
}

static void test_pick_invalid(void)
{
    struct wm_form_rect r[2];

    r[0] = rect(0, 0, 100, 100);
    r[1] = rect(200, 0, 100, 100);

    CHECK(wm_dir_pick(r, 2, 0, 4) == -1);
    CHECK(wm_dir_pick(r, 2, 0, 99) == -1);
    CHECK(wm_dir_pick(r, 2, -1, K_WIN_DIR_RIGHT) == -1);
    CHECK(wm_dir_pick(r, 2, 2, K_WIN_DIR_RIGHT) == -1);
    CHECK(wm_dir_pick(r, 0, 0, K_WIN_DIR_RIGHT) == -1);
    CHECK(wm_dir_pick(r, -3, 0, K_WIN_DIR_RIGHT) == -1);
    CHECK(wm_dir_pick(0, 2, 0, K_WIN_DIR_RIGHT) == -1);
}

int main(void)
{
    test_sort();
    test_pick_master_stack();
    test_pick_grid();
    test_pick_monocle_and_degenerate();
    test_pick_invalid();
    puts("wm tile: sort, directional pick, overlap ranking and degenerate cases passed");
    return 0;
}
