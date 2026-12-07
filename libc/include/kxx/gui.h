#ifndef LIBC_INCLUDE_KXX_GUI_H_
#define LIBC_INCLUDE_KXX_GUI_H_

#include <gui.h>
#include <kxx/core.h>

namespace kxx {

class Window {
 public:
  Window() : win_(nullptr) {}
  Window(const char* title, int x, int y, int w, int h, unsigned flags = 0)
      : win_(gui_open(title, x, y, w, h, flags)) {}
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
  Window(Window&& other) : win_(other.win_) { other.win_ = nullptr; }
  Window& operator=(Window&& other) {
    if (this != &other) {
      Close();
      win_ = other.win_;
      other.win_ = nullptr;
    }
    return *this;
  }
  ~Window() { Close(); }

  bool Open(const char* title, int x, int y, int w, int h, unsigned flags = 0) {
    Close();
    win_ = gui_open(title, x, y, w, h, flags);
    return win_ != nullptr;
  }
  void Close() {
    if (win_) gui_close(win_);
    win_ = nullptr;
  }

  bool Valid() const { return win_ != nullptr && win_->open; }
  gui_window* Raw() { return win_; }
  const gui_window* Raw() const { return win_; }
  int w() const { return win_ ? win_->w : 0; }
  int h() const { return win_ ? win_->h : 0; }

  void Clear(uint32_t color) { gui_clear(win_, color); }
  void Rect(int x, int y, int w, int h, uint32_t color) {
    gui_rect(win_, x, y, w, h, color);
  }
  void RoundRect(gui_rc r, int radius, uint32_t color) {
    gui_fill_round_rect(win_, r, radius, color);
  }
  void StrokeRoundRect(gui_rc r, int radius, int width, uint32_t color) {
    gui_stroke_round_rect(win_, r, radius, width, color);
  }
  void LineAA(int x0, int y0, int x1, int y1, uint32_t color) {
    gui_line_aa(win_, x0, y0, x1, y1, color);
  }
  void Circle(int cx, int cy, int r, uint32_t color) {
    gui_circle(win_, cx, cy, r, color);
  }
  void FillCircle(int cx, int cy, int r, uint32_t color) {
    gui_fill_circle(win_, cx, cy, r, color);
  }
  void Pill(gui_rc r, uint32_t fill, long border) {
    gui_draw_pill(win_, r, fill, border);
  }
  int Text(int x, int y, const char* s, uint32_t fg, long bg) {
    return gui_text(win_, x, y, s, fg, bg);
  }
  int TextAA(int x, int y, const char* s, int size, int weight, int style,
             uint32_t fg, long bg) {
    return gui_draw_text_aa(win_, x, y, s, size, weight, style, fg, bg);
  }
  int Flush() { return gui_flush(win_); }

 private:
  gui_window* win_;
};

class ClipGuard {
 public:
  ClipGuard(Window& win, gui_rc r) : win_(win.Raw()) { gui_push_clip(win_, r); }
  ClipGuard(const ClipGuard&) = delete;
  ClipGuard& operator=(const ClipGuard&) = delete;
  ~ClipGuard() { gui_pop_clip(win_); }

 private:
  gui_window* win_;
};

}  // namespace kxx

#endif  // LIBC_INCLUDE_KXX_GUI_H_
