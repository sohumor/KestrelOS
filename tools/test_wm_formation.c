#include <stdio.h>
#include <stdlib.h>

#include "kestrel_abi.h"
#include "wm_formation.h"

#define TEST_SW 1280
#define TEST_SH 800
#define TEST_TOP 34
#define TEST_BOTTOM 60
#define TEST_TITLE_H 30
#define TEST_BORDER 1
#define TEST_MAX_WINDOWS 8

struct FrameRect {
  int x;
  int y;
  int w;
  int h;
};

static struct FrameRect frame_for(struct wm_form_rect r, int title_h,
                                  int border) {
  struct FrameRect out;
  out.x = r.x - border;
  out.y = r.y - title_h - border;
  out.w = r.w + 2 * border;
  out.h = r.h + title_h + 2 * border;
  return out;
}

static int overlap(struct FrameRect a, struct FrameRect b) {
  return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h &&
         a.y + a.h > b.y;
}

static struct wm_form_params params_for(unsigned mode, int title_h,
                                        int inner, int outer, int ratio) {
  struct wm_form_params p = {
      mode, TEST_SW, TEST_SH, TEST_TOP, TEST_BOTTOM,
      title_h, TEST_BORDER, inner, outer, ratio,
  };
  return p;
}

static void check_mode(unsigned mode, int count, int title_h, int inner,
                       int outer, int ratio) {
  struct wm_form_rect r[TEST_MAX_WINDOWS];
  struct wm_form_params p = params_for(mode, title_h, inner, outer, ratio);
  int x0 = outer;
  int y0 = TEST_TOP + outer;
  int x1 = TEST_SW - outer;
  int y1 = TEST_SH - TEST_BOTTOM - outer;

  for (int i = 0; i < TEST_MAX_WINDOWS; i++)
    r[i] = (struct wm_form_rect){11, 13, 17, 19};
  if (!wm_formation_solve_ex(&p, count, r)) {
    fprintf(stderr, "mode %u count %d did not solve\n", mode, count);
    exit(1);
  }

  for (int i = 0; i < count; i++) {
    struct FrameRect fi = frame_for(r[i], title_h, TEST_BORDER);
    if (r[i].w < 64 || r[i].h < 48 || fi.x < x0 || fi.y < y0 ||
        fi.x + fi.w > x1 || fi.y + fi.h > y1) {
      fprintf(stderr, "bad frame mode %u count %d slot %d\n", mode, count, i);
      exit(1);
    }
    if (mode == K_WM_FORM_MONOCLE) {
      struct FrameRect first = frame_for(r[0], title_h, TEST_BORDER);
      if (fi.x != first.x || fi.y != first.y || fi.w != first.w ||
          fi.h != first.h) {
        fprintf(stderr, "monocle frame mismatch\n");
        exit(1);
      }
      continue;
    }
    for (int j = i + 1; j < count; j++) {
      struct FrameRect fj = frame_for(r[j], title_h, TEST_BORDER);
      if (overlap(fi, fj)) {
        fprintf(stderr, "outer overlap mode %u count %d slots %d/%d\n", mode,
                count, i, j);
        exit(1);
      }
    }
  }
}

int main(void) {
  struct wm_form_rect keep[2] = {{3, 4, 5, 6}, {7, 8, 9, 10}};

  for (unsigned mode = K_WM_FORM_WINGMAN; mode < K_WM_FORM_COUNT; mode++)
    for (int n = 1; n <= TEST_MAX_WINDOWS; n++)
      check_mode(mode, n, TEST_TITLE_H, 8, 8, 62);

  /* Scaled titlebars are just another runtime solver parameter. Exercise
   * the large/huge heights explicitly so frame overlap and work-area
   * containment invariants cannot regress while normal remains 30px. */
  for (int n = 1; n <= 4; n++) {
    check_mode(K_WM_FORM_WINGMAN, n, 45, 8, 8, 62);
    check_mode(K_WM_FORM_GRID, n, 60, 8, 8, 62);
    check_mode(K_WM_FORM_MONOCLE, n, 45, 8, 8, 62);
  }

  for (int n = 1; n <= TEST_MAX_WINDOWS; n++) {
    check_mode(K_WM_FORM_WINGMAN, n, 0, 14, 12, 70);
    check_mode(K_WM_FORM_GRID, n, 0, 14, 12, 70);
    check_mode(K_WM_FORM_DECK, n, 0, 14, 12, 70);
    check_mode(K_WM_FORM_BSP, n, 0, 14, 12, 70);
    check_mode(K_WM_FORM_MONOCLE, n, 0, 14, 12, 70);
  }

  if (wm_formation_solve(K_WM_FORM_FREE, TEST_SW, TEST_SH, TEST_TOP,
                         TEST_BOTTOM, TEST_TITLE_H, TEST_BORDER, 2,
                         keep) != 0 ||
      keep[0].x != 3 || keep[0].y != 4 || keep[0].w != 5 || keep[0].h != 6 ||
      keep[1].x != 7 || keep[1].y != 8 || keep[1].w != 9 || keep[1].h != 10) {
    fprintf(stderr, "FREE mutated or solved layout\n");
    return 1;
  }

  for (unsigned seq = 0; seq < 16; seq++) {
    int x = -1, y = -1;
    unsigned slot = seq % 8;
    wm_formation_free_place(TEST_SW, TEST_SH, TEST_BOTTOM, TEST_TITLE_H,
                            TEST_BORDER, 90, 60, 640, 480, seq, &x, &y);
    if (x != 90 + (int)(slot * 28) || y != 60 + (int)(slot * 28)) {
      fprintf(stderr, "ample cascade mismatch seq %u -> %d,%d\n", seq, x, y);
      return 1;
    }
  }

  for (unsigned seq = 0; seq < 8; seq++) {
    int x = -1, y = -1;
    unsigned slot = seq % 3;
    int frame_y, frame_h;
    wm_formation_free_place(TEST_SW, TEST_SH, TEST_BOTTOM, TEST_TITLE_H,
                            TEST_BORDER, 40, 40, 900, 620, seq, &x, &y);
    if (x != 40 + (int)(slot * 28) || y != 40 + (int)(slot * 28)) {
      fprintf(stderr, "bounded cascade mismatch seq %u -> %d,%d\n", seq, x, y);
      return 1;
    }
    frame_y = y - TEST_TITLE_H - TEST_BORDER;
    frame_h = 620 + TEST_TITLE_H + 2 * TEST_BORDER;
    if (frame_y + frame_h > TEST_SH - TEST_BOTTOM) {
      fprintf(stderr, "bounded cascade escaped work area\n");
      return 1;
    }
  }

  puts("wm formation: layouts and free-placement cascade passed");
  return 0;
}
