#ifndef KERNEL_INCLUDE_WM_FORMATION_H_
#define KERNEL_INCLUDE_WM_FORMATION_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct wm_form_rect {
  int x;
  int y;
  int w;
  int h;
};

struct wm_form_params {
  unsigned mode;
  int sw;
  int sh;
  int top_inset;
  int bottom_inset;
  int title_h;
  int border;
  int gaps_inner;
  int gaps_outer;
  int master_ratio_pct;
};

int wm_formation_solve_ex(const struct wm_form_params* params, int count,
                          struct wm_form_rect* out);
int wm_formation_solve(unsigned mode, int sw, int sh, int top_inset,
                       int bottom_inset, int title_h, int border, int count,
                       struct wm_form_rect* out);

/* FREE formation placement. x/y are client-space coordinates. The requested
 * position is a base hint; sequence selects a diagonal cascade slot while
 * keeping as much of the decorated frame inside the work area as the base
 * geometry allows. */
void wm_formation_free_place(int sw, int sh, int bottom_inset, int title_h,
                             int border, int base_x, int base_y, int w, int h,
                             unsigned sequence, int* out_x, int* out_y);

#ifdef __cplusplus
}
#endif

#endif  // KERNEL_INCLUDE_WM_FORMATION_H_
