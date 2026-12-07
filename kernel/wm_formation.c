#include "wm_formation.h"

#include "kestrel_abi.h"

#define FORM_MIN_W 64
#define FORM_MIN_H 48
#define BSP_MAX_COUNT 32
#define FORM_CASCADE_STEP 28
#define FORM_CASCADE_SLOTS 8U

static int iceil_div(int a, int b) { return (a + b - 1) / b; }

static int isqrt_ceil(int n) {
  int r = 0;
  while (r * r < n) r++;
  return r;
}

// Converts an outer decorated-frame rectangle into the client rectangle
// stored in struct window and returned through wm_form_rect.
static void place_client(struct wm_form_rect* out, int ox, int oy, int ow,
                         int oh, int title_h, int border) {
  out->x = ox + border;
  out->y = oy + title_h + border;
  out->w = ow - 2 * border;
  out->h = oh - title_h - 2 * border;
  if (out->w < FORM_MIN_W) out->w = FORM_MIN_W;
  if (out->h < FORM_MIN_H) out->h = FORM_MIN_H;
}

void wm_formation_free_place(int sw, int sh, int bottom_inset, int title_h,
                             int border, int base_x, int base_y, int w, int h,
                             unsigned sequence, int* out_x, int* out_y) {
  int frame_x, frame_y, frame_w, frame_h, bottom, room_x, room_y, room;
  unsigned slots = FORM_CASCADE_SLOTS, step;

  if (out_x == 0 || out_y == 0) return;

  frame_x = base_x - border;
  frame_y = base_y - title_h - border;
  frame_w = w + 2 * border;
  frame_h = h + title_h + 2 * border;
  bottom = sh - bottom_inset;
  if (bottom > sh) bottom = sh;
  if (bottom < 0) bottom = 0;

  /* The classic cascade is (sequence % 8) * 28 px. When that would push a
   * wide or tall frame beyond the screen edge / bottom work-area boundary,
   * reduce the number of slots instead of letting win_clamp collapse the
   * tail of the cascade into one overlapping position. The first slot is
   * always the application's requested base position. */
  room_x = sw - frame_x - frame_w;
  room_y = bottom - frame_y - frame_h;
  room = room_x < room_y ? room_x : room_y;
  if (room < 0) {
    slots = 1;
  } else {
    unsigned fit = (unsigned)room / FORM_CASCADE_STEP + 1U;
    if (fit < slots) slots = fit;
  }
  step = (sequence % slots) * FORM_CASCADE_STEP;
  *out_x = base_x + (int)step;
  *out_y = base_y + (int)step;
}

static void vertical_stack(struct wm_form_rect* out, int first, int n, int x,
                           int y, int w, int h, int title_h, int border,
                           int gap) {
  int total_gap = gap * (n - 1);
  int each = n > 0 ? (h - total_gap) / n : h;
  int extra = n > 0 ? (h - total_gap) % n : 0;
  int cy = y;
  for (int i = 0; i < n; i++) {
    int oh = each + (i < extra ? 1 : 0);
    place_client(&out[first + i], x, cy, w, oh, title_h, border);
    cy += oh + gap;
  }
}

static void solve_wingman(const struct wm_form_params* p, int count, int x,
                          int y, int w, int h, struct wm_form_rect* out) {
  if (count == 1) {
    place_client(&out[0], x, y, w, h, p->title_h, p->border);
    return;
  }
  int ratio = p->master_ratio_pct;
  int avail = w - p->gaps_inner;
  int left_w = avail * ratio / 100;
  int right_w = avail - left_w;
  place_client(&out[0], x, y, left_w, h, p->title_h, p->border);
  vertical_stack(out, 1, count - 1, x + left_w + p->gaps_inner, y, right_w,
                 h, p->title_h, p->border, p->gaps_inner);
}

static void solve_grid(const struct wm_form_params* p, int count, int x,
                       int y, int w, int h, struct wm_form_rect* out) {
  int cols = isqrt_ceil(count);
  int rows = iceil_div(count, cols);
  int index = 0;
  int frameless_h = h - p->gaps_inner * (rows - 1);
  int base_h = frameless_h / rows;
  int extra_h = frameless_h % rows;
  int cy = y;

  for (int row = 0; row < rows; row++) {
    int remaining = count - index;
    int row_cols = remaining < cols ? remaining : cols;
    int frameless_w = w - p->gaps_inner * (row_cols - 1);
    int base_w = frameless_w / row_cols;
    int extra_w = frameless_w % row_cols;
    int row_h = base_h + (row < extra_h ? 1 : 0);
    int cx = x;
    for (int col = 0; col < row_cols; col++, index++) {
      int cell_w = base_w + (col < extra_w ? 1 : 0);
      place_client(&out[index], cx, cy, cell_w, row_h, p->title_h,
                   p->border);
      cx += cell_w + p->gaps_inner;
    }
    cy += row_h + p->gaps_inner;
  }
}

static void solve_deck(const struct wm_form_params* p, int count, int x,
                       int y, int w, int h, struct wm_form_rect* out) {
  if (count == 1) {
    int deck_w = w * 76 / 100;
    place_client(&out[0], x + (w - deck_w) / 2, y, deck_w, h, p->title_h,
                 p->border);
    return;
  }
  if (count == 2) {
    int primary_w = (w - p->gaps_inner) * 68 / 100;
    int side_w = (w - p->gaps_inner) - primary_w;
    place_client(&out[0], x, y, primary_w, h, p->title_h, p->border);
    place_client(&out[1], x + primary_w + p->gaps_inner, y, side_w, h,
                 p->title_h, p->border);
    return;
  }

  int rail_w = (w - p->gaps_inner * 2) * 18 / 100;
  int primary_w = w - rail_w * 2 - p->gaps_inner * 2;
  int left_n = count / 2;
  int right_n = (count - 1) / 2;
  place_client(&out[0], x + rail_w + p->gaps_inner, y, primary_w, h,
               p->title_h, p->border);

  for (int i = 1; i < count; i++) {
    int odd = (i & 1) != 0;
    int rail_count = odd ? left_n : right_n;
    int rail_index = odd ? (i - 1) / 2 : (i - 2) / 2;
    int rx = odd ? x : x + rail_w + p->gaps_inner + primary_w + p->gaps_inner;
    int total_gap = p->gaps_inner * (rail_count - 1);
    int base_h = (h - total_gap) / rail_count;
    int extra_h = (h - total_gap) % rail_count;
    int ry = y;
    for (int j = 0; j < rail_index; j++)
      ry += base_h + (j < extra_h ? 1 : 0) + p->gaps_inner;
    place_client(&out[i], rx, ry, rail_w,
                 base_h + (rail_index < extra_h ? 1 : 0), p->title_h,
                 p->border);
  }
}

static void solve_bsp_node(const struct wm_form_params* p, int first, int n,
                           int x, int y, int w, int h, int depth,
                           struct wm_form_rect* out) {
  if (n <= 1) {
    place_client(&out[first], x, y, w, h, p->title_h, p->border);
    return;
  }

  int gap = p->gaps_inner;
  int horizontal = w >= h;
  int ratio = depth == 0 ? p->master_ratio_pct : 50;
  int left_n = (n + 1) / 2;
  int right_n = n - left_n;
  if (horizontal) {
    int avail = w - gap;
    int first_w = avail * ratio / 100;
    int second_w = avail - first_w;
    solve_bsp_node(p, first, left_n, x, y, first_w, h, depth + 1, out);
    solve_bsp_node(p, first + left_n, right_n, x + first_w + gap, y,
                   second_w, h, depth + 1, out);
  } else {
    int avail = h - gap;
    int first_h = avail * ratio / 100;
    int second_h = avail - first_h;
    solve_bsp_node(p, first, left_n, x, y, w, first_h, depth + 1, out);
    solve_bsp_node(p, first + left_n, right_n, x, y + first_h + gap, w,
                   second_h, depth + 1, out);
  }
}

int wm_formation_solve_ex(const struct wm_form_params* params, int count,
                          struct wm_form_rect* out) {
  if (params == 0 || out == 0 || count <= 0 || params->sw <= 0 ||
      params->sh <= 0) {
    return 0;
  }
  if (params->mode == K_WM_FORM_FREE || params->mode >= K_WM_FORM_COUNT)
    return 0;

  int x = params->gaps_outer;
  int y = params->top_inset + params->gaps_outer;
  int w = params->sw - params->gaps_outer * 2;
  int h = params->sh - params->top_inset - params->bottom_inset -
          params->gaps_outer * 2;
  if (w <= 0 || h <= 0) return 0;

  switch (params->mode) {
    case K_WM_FORM_WINGMAN:
      solve_wingman(params, count, x, y, w, h, out);
      return 1;
    case K_WM_FORM_GRID:
      solve_grid(params, count, x, y, w, h, out);
      return 1;
    case K_WM_FORM_DECK:
      solve_deck(params, count, x, y, w, h, out);
      return 1;
    case K_WM_FORM_BSP:
      if (count > BSP_MAX_COUNT) return 0;
      solve_bsp_node(params, 0, count, x, y, w, h, 0, out);
      return 1;
    case K_WM_FORM_MONOCLE:
      for (int i = 0; i < count; i++)
        place_client(&out[i], x, y, w, h, params->title_h, params->border);
      return 1;
    default:
      return 0;
  }
}

int wm_formation_solve(unsigned mode, int sw, int sh, int top_inset,
                       int bottom_inset, int title_h, int border, int count,
                       struct wm_form_rect* out) {
  struct wm_form_params params = {
      mode, sw, sh, top_inset, bottom_inset, title_h, border, 8, 8, 62,
  };
  return wm_formation_solve_ex(&params, count, out);
}
