// kestrel_proto: live operating-system documents for the kestrel:// scheme.

#include "kestrel_proto.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef JS_HOST
#include <kestrel.h>
#endif

struct kbuf {
  char* data;
  unsigned long len;
  unsigned long cap;
  int failed;
};

static void kb_init(struct kbuf* b) {
  memset(b, 0, sizeof(*b));
}

static int kb_reserve(struct kbuf* b, unsigned long extra) {
  unsigned long need = b->len + extra + 1;
  unsigned long cap = b->cap ? b->cap : 4096;
  char* next;
  if (b->data && need <= cap) return 0;
  while (cap < need) cap *= 2;
  next = (char*)realloc(b->data, cap);
  if (!next) {
    b->failed = 1;
    return -1;
  }
  b->data = next;
  b->cap = cap;
  return 0;
}

static void kb_addn(struct kbuf* b, const char* text, unsigned long len) {
  if (b->failed || kb_reserve(b, len) != 0) return;
  if (len) memcpy(b->data + b->len, text, len);
  b->len += len;
  b->data[b->len] = '\0';
}

static void kb_add(struct kbuf* b, const char* text) {
  kb_addn(b, text, strlen(text));
}

static void kb_addf(struct kbuf* b, const char* fmt, ...) {
  va_list ap;
  va_list copy;
  int n;
  va_start(ap, fmt);
  va_copy(copy, ap);
  n = vsnprintf(0, 0, fmt, copy);
  va_end(copy);
  if (n < 0 || kb_reserve(b, (unsigned long)n) != 0) {
    va_end(ap);
    b->failed = 1;
    return;
  }
  vsnprintf(b->data + b->len, b->cap - b->len, fmt, ap);
  va_end(ap);
  b->len += (unsigned long)n;
}

static void kb_add_escaped(struct kbuf* b, const char* text,
                           unsigned long len) {
  unsigned long i;
  for (i = 0; i < len; i++) {
    unsigned char c = (unsigned char)text[i];
    if (c == '&') kb_add(b, "&amp;");
    else if (c == '<') kb_add(b, "&lt;");
    else if (c == '>') kb_add(b, "&gt;");
    else if (c == '"') kb_add(b, "&quot;");
    else if (c == '\'') kb_add(b, "&#39;");
    else if (c >= 32 || c == '\n' || c == '\t') kb_addn(b, text + i, 1);
  }
}

int kestrel_proto_is_url(const char* url) {
  static const char prefix[] = "kestrel://";
  unsigned long i;
  if (!url) return 0;
  for (i = 0; i < sizeof(prefix) - 1; i++) {
    char c = url[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c + 'a' - 'A');
    if (!c || c != prefix[i]) return 0;
  }
  return 1;
}

static const char* css_text(void) {
  return
    "<meta name=\"color-scheme\" content=\"light dark\">"
    "<style>"
    ":root{color-scheme:light dark}"
    "body{margin:0;padding:28px;font-family:system-ui,sans-serif;"
    "background:light-dark(#edf3fb,#07101d);"
    "color:light-dark(#142033,#e8f1fb)}"
    "main{max-width:1120px;margin:auto}"
    "h1{margin:0 0 8px;font-size:30px;letter-spacing:.2px}"
    "h2{margin:24px 0 10px;font-size:20px}"
    "a{color:light-dark(#175ddc,#78b7ff);text-decoration:none}"
    ".sub{color:light-dark(#53637a,#91a5bf);margin-bottom:20px}"
    ".nav{display:flex;flex-wrap:wrap;gap:8px;margin:16px 0 24px}"
    ".nav a,.card{border:1px solid light-dark(#b8c7d9,#29415f);"
    "border-radius:12px;background:light-dark(#fff,#0d1b2e)}"
    ".nav a{padding:7px 10px}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fit,"
    "minmax(210px,1fr));gap:12px}"
    ".card{padding:14px;box-shadow:0 8px 24px #0002}"
    ".big{font-size:25px;font-weight:700;margin-top:4px}"
    "table{width:100%;border-collapse:collapse;font-size:14px;"
    "background:light-dark(#fff,#0d1b2e);border-radius:12px;overflow:hidden}"
    "th,td{padding:7px 9px;border-bottom:1px solid "
    "light-dark(#d7e0eb,#233850);text-align:left;vertical-align:top}"
    "th{background:light-dark(#dce8f7,#132840);font-weight:700}"
    "code,pre{font-family:ui-monospace,monospace;"
    "background:light-dark(#e7eef8,#071626);border-radius:6px}"
    "code{padding:2px 4px}pre{padding:14px;overflow:auto}"
    ".ok{color:light-dark(#087f3b,#51df87);font-weight:700}"
    ".warn{color:light-dark(#a15c00,#ffbd59);font-weight:700}"
    "</style>";
}

static void page_begin(struct kbuf* b, const char* title) {
  kb_add(b, "<!doctype html><html><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width,"
            "initial-scale=1\"><title>");
  kb_add_escaped(b, title, strlen(title));
  kb_add(b, "</title>");
  kb_add(b, css_text());
  kb_add(b, "</head><body><main>");
}

static void page_nav(struct kbuf* b) {
  kb_add(b,
    "<nav class=\"nav\">"
    "<a href=\"kestrel://cockpit\">Cockpit</a>"
    "<a href=\"kestrel://missions\">Missions</a>"
    "<a href=\"kestrel://slipstream\">Slipstream</a>"
    "<a href=\"kestrel://flight\">Flight</a>"
    "<a href=\"kestrel://hangar\">Hangar</a>"
    "<a href=\"kestrel://wm\">WM</a>"
    "<a href=\"kestrel://wasm\">Wasm Lab</a>"
    "<a href=\"kestrel://sys/procs\">Processes</a>"
    "<a href=\"kestrel://sys/sockets\">Sockets</a>"
    "<a href=\"kestrel://sys/net\">Network</a>"
    "<a href=\"/doc/home.html\">Local Docs</a>"
    "</nav>");
}

static void page_end(struct kbuf* b) {
  kb_add(b, "</main></body></html>");
}

#ifndef JS_HOST
static char* read_file_heap(const char* path, unsigned long* out_len) {
  char* data = (char*)malloc(256 * 1024 + 1);
  unsigned long len = 0;
  int fd;
  if (!data) return 0;
  fd = open(path, 0);
  if (fd < 0) {
    free(data);
    return 0;
  }
  while (len < 256 * 1024) {
    long n = read(fd, data + len, 256 * 1024 - len);
    if (n <= 0) break;
    len += (unsigned long)n;
  }
  close(fd);
  data[len] = '\0';
  *out_len = len;
  return data;
}
#else
static char* read_file_heap(const char* path, unsigned long* out_len) {
  static const char demo[] =
    "@krec pid:int name:str state:str\n"
    "1\tinit\trunning\n"
    "2\tdesktop\trunning\n";
  char* data;
  (void)path;
  data = (char*)malloc(sizeof(demo));
  if (!data) return 0;
  memcpy(data, demo, sizeof(demo));
  *out_len = sizeof(demo) - 1;
  return data;
}

static unsigned long uptime_ms(void) { return 123456; }
static int meminfo(uint64_t* total_kb, uint64_t* free_kb) {
  *total_kb = 262144;
  *free_kb = 180000;
  return 0;
}
static int swapinfo(uint64_t* total_kb, uint64_t* used_kb) {
  *total_kb = 65536;
  *used_kb = 1024;
  return 0;
}
struct k_cpuinfo { uint32_t online, discovered, current_cpu, apic_id; };
static int cpuinfo(struct k_cpuinfo* out) {
  out->online = 2;
  out->discovered = 2;
  out->current_cpu = 0;
  out->apic_id = 0;
  return 0;
}
struct k_netinfo {
  uint32_t ip, netmask, gateway, dns;
  uint8_t mac[6], up, _pad;
};
static int netinfo(struct k_netinfo* out) {
  memset(out, 0, sizeof(*out));
  out->up = 1;
  return 0;
}
struct k_wm_config {
  uint32_t default_formation, gaps_inner, gaps_outer, border_width;
  uint32_t corner_radius, titlebar_mode, master_ratio_pct;
  uint32_t focus_follows_mouse, hide_dock, top_inset, bottom_inset;
  uint32_t anim_ms, border_active_rgb, border_inactive_rgb;
};
static int wm_config_get(struct k_wm_config* out) {
  memset(out, 0, sizeof(*out));
  out->default_formation = 4;
  out->gaps_inner = 10;
  out->gaps_outer = 10;
  out->border_width = 2;
  out->corner_radius = 8;
  out->master_ratio_pct = 60;
  out->focus_follows_mouse = 1;
  out->top_inset = 34;
  out->bottom_inset = 60;
  out->anim_ms = 110;
  return 0;
}
struct k_hangar_info {
  uint32_t bay, uid, parked_at, pages;
  uint64_t bytes;
  int32_t orig_pid;
  uint32_t nwins, nfiles;
  int32_t x, y;
  uint32_t width, height;
  char name[32], title[64];
};
static int hangar_list(int index, struct k_hangar_info* out) {
  if (index != 0) return -1;
  memset(out, 0, sizeof(*out));
  out->bay = 0;
  out->pages = 42;
  out->bytes = 12345;
  out->nwins = 1;
  snprintf(out->name, sizeof(out->name), "terminal");
  snprintf(out->title, sizeof(out->title), "Terminal");
  return 0;
}
#define K_WM_FORM_WINGMAN 1
#define K_WM_FORM_GRID 2
#define K_WM_FORM_DECK 3
#define K_WM_FORM_BSP 4
#define K_WM_FORM_MONOCLE 5
#endif

static const char* formation_name(unsigned mode) {
  switch (mode) {
    case K_WM_FORM_WINGMAN: return "wingman";
    case K_WM_FORM_GRID: return "grid";
    case K_WM_FORM_DECK: return "deck";
    case K_WM_FORM_BSP: return "bsp";
    case K_WM_FORM_MONOCLE: return "monocle";
    default: return "free";
  }
}

static void render_krec_table(struct kbuf* b, const char* text,
                              unsigned long len) {
  unsigned long pos = 0;
  int row_index = 0;
  kb_add(b, "<table>");
  while (pos < len) {
    unsigned long end = pos;
    unsigned long field;
    int first = 1;
    while (end < len && text[end] != '\n') end++;
    field = pos;
    kb_add(b, "<tr>");
    while (field <= end) {
      unsigned long stop = field;
      const char* cell;
      while (stop < end && text[stop] != '\t') stop++;
      cell = text + field;
      if (row_index == 0 && first && stop - field >= 6 &&
          memcmp(cell, "@krec", 5) == 0) {
        cell += 6;
      }
      kb_add(b, row_index == 0 ? "<th>" : "<td>");
      kb_add_escaped(b, cell, stop - field);
      kb_add(b, row_index == 0 ? "</th>" : "</td>");
      first = 0;
      if (stop >= end) break;
      field = stop + 1;
    }
    kb_add(b, "</tr>");
    row_index++;
    pos = end < len ? end + 1 : end;
  }
  kb_add(b, "</table>");
}

static int render_device_page(struct kbuf* b, const char* name,
                              const char* title, const char* subtitle,
                              char* err, unsigned long errcap) {
  char path[64];
  unsigned long len = 0;
  char* text;
  snprintf(path, sizeof(path), "/dev/%s", name);
  text = read_file_heap(path, &len);
  if (!text) {
    snprintf(err, errcap, "cannot read %s", path);
    return -1;
  }
  kb_addf(b, "<h1>%s</h1><p class=\"sub\">%s</p>", title, subtitle);
  page_nav(b);
  render_krec_table(b, text, len);
  free(text);
  return 0;
}

static void render_cockpit(struct kbuf* b) {
  uint64_t total = 0, free_kb = 0, swap_total = 0, swap_used = 0;
  struct k_cpuinfo cpu;
  struct k_netinfo net;
  struct k_wm_config wm;
  unsigned long up = uptime_ms();
  int have_cpu = cpuinfo(&cpu) == 0;
  int have_net = netinfo(&net) == 0;
  int have_wm = wm_config_get(&wm) == 0;
  meminfo(&total, &free_kb);
  swapinfo(&swap_total, &swap_used);

  kb_add(b, "<h1>KestrelOS Cockpit</h1><p class=\"sub\">Live flight-native "
            "operating-system telemetry and control surfaces.</p>");
  page_nav(b);
  kb_add(b, "<section class=\"grid\">");
  kb_addf(b, "<div class=\"card\">Uptime<div class=\"big\">%lu.%03lu s</div>"
             "</div>", up / 1000, up % 1000);
  kb_addf(b, "<div class=\"card\">RAM<div class=\"big\">%llu / %llu MiB</div>"
             "</div>",
          (unsigned long long)((total - free_kb) / 1024),
          (unsigned long long)(total / 1024));
  kb_addf(b, "<div class=\"card\">Swap<div class=\"big\">%llu / %llu MiB</div>"
             "</div>",
          (unsigned long long)(swap_used / 1024),
          (unsigned long long)(swap_total / 1024));
  kb_addf(b, "<div class=\"card\">CPUs<div class=\"big\">%u online</div>"
             "</div>", have_cpu ? cpu.online : 0);
  kb_addf(b, "<div class=\"card\">Network<div class=\"big\">%s</div></div>",
          have_net && net.up ? "up" : "down");
  kb_addf(b, "<div class=\"card\">WM formation<div class=\"big\">%s</div>"
             "gaps %u/%u px</div>",
          have_wm ? formation_name(wm.default_formation) : "unknown",
          have_wm ? wm.gaps_inner : 0, have_wm ? wm.gaps_outer : 0);
  kb_add(b, "</section><h2>Flight systems</h2><section class=\"grid\">");
  kb_add(b,
    "<a class=\"card\" href=\"kestrel://missions\">Missions"
    "<div class=\"big\">security grants</div></a>"
    "<a class=\"card\" href=\"kestrel://slipstream\">Slipstream"
    "<div class=\"big\">typed IPC</div></a>"
    "<a class=\"card\" href=\"kestrel://flight\">Flight Recorder"
    "<div class=\"big\">black box</div></a>"
    "<a class=\"card\" href=\"kestrel://hangar\">Hangar"
    "<div class=\"big\">parked apps</div></a>"
    "<a class=\"card\" href=\"kestrel://wm\">Window Manager"
    "<div class=\"big\">avionics tiling</div></a>"
    "<a class=\"card\" href=\"kestrel://wasm\">WebAssembly Lab"
    "<div class=\"big\">Rust engine</div></a>"
    "<a class=\"card\" href=\"kestrel://sys/procs\">Processes"
    "<div class=\"big\">live tasks</div></a>"
    "<a class=\"card\" href=\"kestrel://sys/sockets\">Sockets"
    "<div class=\"big\">network endpoints</div></a>"
    "</section>");
}

static void render_hangar(struct kbuf* b) {
  struct k_hangar_info h;
  int i;
  kb_add(b, "<h1>Kestrel Hangar</h1><p class=\"sub\">Parked application "
            "images, ready to resume.</p>");
  page_nav(b);
  kb_add(b, "<table><tr><th>bay</th><th>name</th><th>title</th>"
            "<th>pages</th><th>bytes</th><th>windows</th></tr>");
  for (i = 0; i < 12 && hangar_list(i, &h) == 0; i++) {
    kb_addf(b, "<tr><td>%u</td><td>", h.bay);
    kb_add_escaped(b, h.name, strlen(h.name));
    kb_add(b, "</td><td>");
    kb_add_escaped(b, h.title, strlen(h.title));
    kb_addf(b, "</td><td>%u</td><td>%llu</td><td>%u</td></tr>",
            h.pages, (unsigned long long)h.bytes, h.nwins);
  }
  kb_add(b, "</table>");
}

static void render_wm(struct kbuf* b) {
  struct k_wm_config wm;
  int ok = wm_config_get(&wm) == 0;
  kb_add(b, "<h1>Avionics WM</h1><p class=\"sub\">Live Hyprland/i3/dwm-style "
            "window manager configuration.</p>");
  page_nav(b);
  if (!ok) {
    kb_add(b, "<p class=\"warn\">WM configuration unavailable.</p>");
    return;
  }
  kb_add(b, "<table>");
  kb_addf(b, "<tr><th>formation</th><td>%s</td></tr>",
          formation_name(wm.default_formation));
  kb_addf(b, "<tr><th>gaps_inner</th><td>%u</td></tr>", wm.gaps_inner);
  kb_addf(b, "<tr><th>gaps_outer</th><td>%u</td></tr>", wm.gaps_outer);
  kb_addf(b, "<tr><th>border_width</th><td>%u</td></tr>", wm.border_width);
  kb_addf(b, "<tr><th>corner_radius</th><td>%u</td></tr>", wm.corner_radius);
  kb_addf(b, "<tr><th>master_ratio</th><td>%u%%</td></tr>",
          wm.master_ratio_pct);
  kb_addf(b, "<tr><th>focus_follows_mouse</th><td>%u</td></tr>",
          wm.focus_follows_mouse);
  kb_addf(b, "<tr><th>hide_dock</th><td>%u</td></tr>", wm.hide_dock);
  kb_addf(b, "<tr><th>anim_ms</th><td>%u</td></tr>", wm.anim_ms);
  kb_add(b, "</table><h2>Keybinds and commands</h2><pre>"
    "Alt+Enter terminal       Alt+J/K focus next/previous\n"
    "Alt+H/L master ratio     Alt+Shift+Enter swap master\n"
    "Alt+V toggle floating    Alt+M toggle fullscreen\n"
    "Alt+1..4 workspace       Alt+Shift+1..4 move window\n"
    "Alt+Shift+R reload       Alt+Shift+Q close\n\n"
    "kctl status | kctl form bsp | kctl set gaps_inner 12\n"
    "Perch: :form bsp  :gaps 12  :border 2  :ratio 60\n"
    "       :barless  :bar  :dock  :theme borealis  :reload</pre>");
}

static void append_js_bytes(struct kbuf* b, const uint8_t* bytes,
                            unsigned long len) {
  unsigned long i;
  for (i = 0; i < len; i++)
    kb_addf(b, "%s%u", i ? "," : "", (unsigned)bytes[i]);
}

static void render_wasm_lab(struct kbuf* b) {
  static const uint8_t fib_wasm[] = {
    0x00,0x61,0x73,0x6d,0x01,0x00,0x00,0x00,0x01,0x06,0x01,0x60,
    0x01,0x7f,0x01,0x7f,0x03,0x02,0x01,0x00,0x07,0x07,0x01,0x03,
    0x66,0x69,0x62,0x00,0x00,0x0a,0x2f,0x01,0x2d,0x01,0x03,0x7f,
    0x41,0x01,0x21,0x02,0x02,0x40,0x03,0x40,0x20,0x00,0x45,0x0d,
    0x01,0x20,0x01,0x20,0x02,0x6a,0x21,0x03,0x20,0x02,0x21,0x01,
    0x20,0x03,0x21,0x02,0x20,0x00,0x41,0x01,0x6b,0x21,0x00,0x0c,
    0x00,0x0b,0x0b,0x20,0x01,0x0b
  };
  static const uint8_t mem_wasm[] = {
    0x00,0x61,0x73,0x6d,0x01,0x00,0x00,0x00,0x01,0x06,0x01,0x60,
    0x01,0x7f,0x01,0x7f,0x03,0x02,0x01,0x00,0x05,0x03,0x01,0x00,
    0x01,0x07,0x11,0x02,0x04,0x72,0x65,0x61,0x64,0x00,0x00,0x06,
    0x6d,0x65,0x6d,0x6f,0x72,0x79,0x02,0x00,0x0a,0x09,0x01,0x07,
    0x00,0x20,0x00,0x2d,0x00,0x00,0x0b,0x0b,0x09,0x01,0x00,0x41,
    0x00,0x0b,0x03,0x61,0x62,0x63
  };
  static const uint8_t sqrt_wasm[] = {
    0x00,0x61,0x73,0x6d,0x01,0x00,0x00,0x00,0x01,0x05,0x01,0x60,
    0x00,0x01,0x7c,0x03,0x02,0x01,0x00,0x07,0x08,0x01,0x04,0x63,
    0x61,0x6c,0x63,0x00,0x00,0x0a,0x22,0x01,0x20,0x00,0x44,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x40,0x44,0x00,0x00,0x00,0x00,
    0x00,0x00,0x10,0x40,0xa2,0x44,0x00,0x00,0x00,0x00,0x00,0x00,
    0xf0,0x3f,0xa0,0x9f,0x0b
  };
  kb_add(b, "<h1>Rust WebAssembly 1.0 Lab</h1><p class=\"sub\">Embedded "
            "modules execute inside Kestrel's clean-room Rust Wasm engine."
            "</p>");
  page_nav(b);
  kb_add(b, "<pre id=\"lab\">WASM-LAB running...</pre><script>");
  kb_add(b, "var fibBytes=new Uint8Array([");
  append_js_bytes(b, fib_wasm, sizeof(fib_wasm));
  kb_add(b, "]);var memBytes=new Uint8Array([");
  append_js_bytes(b, mem_wasm, sizeof(mem_wasm));
  kb_add(b, "]);var sqrtBytes=new Uint8Array([");
  append_js_bytes(b, sqrt_wasm, sizeof(sqrt_wasm));
  kb_add(b,
    "]);var fibInst=new WebAssembly.Instance(new WebAssembly.Module(fibBytes),{});"
    "var memInst=new WebAssembly.Instance(new WebAssembly.Module(memBytes),{});"
    "var sqrtInst=new WebAssembly.Instance(new WebAssembly.Module(sqrtBytes),{});"
    "var fib=fibInst.exports.fib(10);"
    "var mem=memInst.exports.memory;var u8=new Uint8Array(mem.buffer);"
    "var memok=String.fromCharCode(u8[0],u8[1],u8[2])==='abc';"
    "u8[0]=120;memok=memok&&memInst.exports.read(0)===120;"
    "var sqrt=sqrtInst.exports.calc();"
    "if(fib===55&&memok&&sqrt===3){"
    "document.getElementById('lab').textContent='WASM-LAB-OK: fib(10)=55 mem=OK sqrt=3';"
    "}else{document.getElementById('lab').textContent='WASM-LAB-FAIL';}"
    "</script>");
}

static int sys_name_allowed(const char* name) {
  static const char* const names[] = {
    "procs", "caps", "parcels", "sockets", "net", "arp", "dns",
    "missions", "slipstream", "flight"
  };
  unsigned long i;
  for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    if (!strcmp(name, names[i])) return 1;
  return 0;
}

static void lower_copy(char* out, unsigned long cap, const char* text) {
  unsigned long i;
  for (i = 0; i + 1 < cap && text[i]; i++) {
    char c = text[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c + 'a' - 'A');
    out[i] = c;
  }
  out[i] = '\0';
}

int kestrel_proto_render(const char* url, char** out_html,
                         unsigned long* out_len, char* err_buf,
                         unsigned long err_cap) {
  struct kbuf b;
  char route[128];
  const char* raw;
  int rc = 0;
  if (!url || !out_html || !out_len) {
    snprintf(err_buf, err_cap, "invalid kestrel protocol arguments");
    return -1;
  }
  *out_html = 0;
  *out_len = 0;
  if (!kestrel_proto_is_url(url)) {
    snprintf(err_buf, err_cap, "not a kestrel URL");
    return -1;
  }
  raw = url + 10;
  lower_copy(route, sizeof(route), raw);
  kb_init(&b);
  page_begin(&b, "KestrelOS System");

  if (!route[0] || !strcmp(route, "home") || !strcmp(route, "cockpit")) {
    render_cockpit(&b);
  } else if (!strcmp(route, "missions")) {
    rc = render_device_page(&b, "missions", "Kestrel Missions",
                            "Live application capability grants.", err_buf,
                            err_cap);
  } else if (!strcmp(route, "slipstream")) {
    rc = render_device_page(&b, "slipstream", "Kestrel Slipstream",
                            "Live typed IPC services, queues and counters.",
                            err_buf, err_cap);
  } else if (!strcmp(route, "flight")) {
    rc = render_device_page(&b, "flight", "Kestrel Flight Recorder",
                            "Black-box operating-system events.", err_buf,
                            err_cap);
  } else if (!strcmp(route, "hangar")) {
    render_hangar(&b);
  } else if (!strcmp(route, "wm")) {
    render_wm(&b);
  } else if (!strcmp(route, "wasm")) {
    render_wasm_lab(&b);
  } else if (!strncmp(route, "sys/", 4) && sys_name_allowed(route + 4)) {
    char title[96];
    snprintf(title, sizeof(title), "Kestrel System: %s", route + 4);
    rc = render_device_page(&b, route + 4, title,
                            "Live @krec operating-system table.", err_buf,
                            err_cap);
  } else {
    kb_addf(&b, "<h1>kestrel://%s not found</h1><p class=\"sub\">Unknown "
                "flight-native route.</p>", route);
    page_nav(&b);
  }
  if (rc == 0) page_end(&b);
  if (rc != 0 || b.failed || !b.data) {
    free(b.data);
    snprintf(err_buf, err_cap, "%s",
             err_buf[0] ? err_buf : "out of memory or device error");
    return -1;
  }
  *out_html = b.data;
  *out_len = b.len;
  return 0;
}
