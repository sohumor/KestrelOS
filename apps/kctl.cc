// kctl: keyboard-first KestrelOS window manager control utility.

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <kestrel.h>
#include <krec.h>
#include <wmkeys.h>
#include <kxx/core.h>
#include "../libgui/gui.h"

namespace kestrel::kctl {
namespace {

constexpr size_t kConfigFileCap = 2048;
constexpr size_t kTextCap = 96;
constexpr int kMaxClients = 16;

struct ConfigKey {
  const char* name;
  uint32_t k_wm_config::*field;
};

constexpr ConfigKey kKeys[] = {
  {"formation", &k_wm_config::default_formation},
  {"gaps_inner", &k_wm_config::gaps_inner},
  {"gaps_outer", &k_wm_config::gaps_outer},
  {"border_width", &k_wm_config::border_width},
  {"corner_radius", &k_wm_config::corner_radius},
  {"titlebar", &k_wm_config::titlebar_mode},
  {"master_ratio", &k_wm_config::master_ratio_pct},
  {"focus_follows_mouse", &k_wm_config::focus_follows_mouse},
  {"workspace_auto_back_and_forth", &k_wm_config::ws_auto_back_and_forth},
  {"new_window", &k_wm_config::new_window_stack},
  {"hide_dock", &k_wm_config::hide_dock},
  {"top_inset", &k_wm_config::top_inset},
  {"bottom_inset", &k_wm_config::bottom_inset},
  {"anim_ms", &k_wm_config::anim_ms},
  {"border_active", &k_wm_config::border_active_rgb},
  {"border_inactive", &k_wm_config::border_inactive_rgb},
};

const char* FormationName(uint32_t mode) {
  switch (mode) {
    case K_WM_FORM_WINGMAN: return "wingman";
    case K_WM_FORM_GRID: return "grid";
    case K_WM_FORM_DECK: return "deck";
    case K_WM_FORM_BSP: return "bsp";
    case K_WM_FORM_MONOCLE: return "monocle";
    default: return "free";
  }
}

const char* TitlebarName(uint32_t mode) {
  switch (mode) {
    case K_WM_TITLE_COMPACT: return "compact";
    case K_WM_TITLE_NONE: return "none";
    default: return "full";
  }
}

uint32_t FormationFromName(kxx::StringView name) {
  if (name == "wingman") return K_WM_FORM_WINGMAN;
  if (name == "grid") return K_WM_FORM_GRID;
  if (name == "deck") return K_WM_FORM_DECK;
  if (name == "bsp") return K_WM_FORM_BSP;
  if (name == "monocle") return K_WM_FORM_MONOCLE;
  return K_WM_FORM_FREE;
}

uint32_t TitlebarFromName(kxx::StringView name) {
  if (name == "compact") return K_WM_TITLE_COMPACT;
  if (name == "none") return K_WM_TITLE_NONE;
  return K_WM_TITLE_FULL;
}

const char* NewWindowName(uint32_t mode) {
  return mode ? "stack" : "master";
}

uint32_t NewWindowFromName(kxx::StringView name) {
  return name == "stack" ? 1U : 0U;
}

uint32_t ParseU32(kxx::StringView text) {
  uint32_t value = 0;
  uint32_t base = 10;
  size_t pos = 0;
  if (text.size() > 2 && text[0] == '0' &&
      (text[1] == 'x' || text[1] == 'X')) {
    base = 16;
    pos = 2;
  } else if (text.size() > 1 && text[0] == '#') {
    base = 16;
    pos = 1;
  }
  for (; pos < text.size(); pos++) {
    char c = text[pos];
    int digit = -1;
    if (c >= '0' && c <= '9') digit = c - '0';
    if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
    if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
    if (digit < 0 || static_cast<uint32_t>(digit) >= base) break;
    value = value * base + static_cast<uint32_t>(digit);
  }
  return value;
}

void FormatValue(const k_wm_config& cfg, const ConfigKey& key, char* out,
                 size_t size) {
  uint32_t value = cfg.*(key.field);
  if (key.name[0] == 'f' && strcmp(key.name, "formation") == 0) {
    snprintf(out, size, "%s", FormationName(value));
  } else if (strcmp(key.name, "titlebar") == 0) {
    snprintf(out, size, "%s", TitlebarName(value));
  } else if (strcmp(key.name, "new_window") == 0) {
    snprintf(out, size, "%s", NewWindowName(value));
  } else if (strcmp(key.name, "border_active") == 0 ||
             strcmp(key.name, "border_inactive") == 0) {
    snprintf(out, size, "0x%06x", value & 0xFFFFFFU);
  } else {
    snprintf(out, size, "%u", value);
  }
}

const ConfigKey* FindKey(const char* name) {
  for (const ConfigKey& key : kKeys)
    if (strcmp(key.name, name) == 0) return &key;
  return nullptr;
}

void SetKeyValue(k_wm_config* cfg, const char* key, const char* value) {
  const ConfigKey* spec = FindKey(key);
  if (spec == nullptr) return;
  if (strcmp(key, "formation") == 0) {
    cfg->*(spec->field) = FormationFromName(value);
  } else if (strcmp(key, "titlebar") == 0) {
    cfg->*(spec->field) = TitlebarFromName(value);
  } else if (strcmp(key, "new_window") == 0) {
    cfg->*(spec->field) = NewWindowFromName(value);
  } else {
    cfg->*(spec->field) = ParseU32(value);
  }
}

void Trim(char* text) {
  char* start = text;
  size_t len;
  while (*start == ' ' || *start == '\t') start++;
  if (start != text) memmove(text, start, strlen(start) + 1);
  len = strlen(text);
  while (len != 0 &&
         (text[len - 1] == ' ' || text[len - 1] == '\t' ||
          text[len - 1] == '\r' || text[len - 1] == '\n')) {
    text[--len] = '\0';
  }
}

void ParseConfigText(char* text, k_wm_config* cfg) {
  for (char* line = strtok(text, "\n"); line != nullptr;
       line = strtok(nullptr, "\n")) {
    Trim(line);
    if (line[0] == '\0' || line[0] == '#') continue;
    char* eq = strchr(line, '=');
    if (eq == nullptr) continue;
    *eq = '\0';
    char* key = line;
    char* value = eq + 1;
    Trim(key);
    Trim(value);
    SetKeyValue(cfg, key, value);
  }
}

void ParseConfigFile(const char* path, k_wm_config* cfg) {
  char text[kConfigFileCap];
  kxx::ScopedFd fd(open(path, 0));
  if (!fd) return;
  long n = read(fd.get(), text, sizeof(text) - 1);
  if (n <= 0) return;
  text[n] = '\0';
  ParseConfigText(text, cfg);
}

int SplitPasswdFields(char* line, char* fields[6]) {
  int count = 1;
  fields[0] = line;
  for (char* p = line; *p != '\0' && count < 6; p++) {
    if (*p == ':') {
      *p = '\0';
      fields[count++] = p + 1;
    }
  }
  return count;
}

void UserConfigPath(char* out, size_t size) {
  char buf[2048];
  uint32_t uid = getuid_();
  snprintf(out, size, "/home/kestrel/.wm.conf");
  kxx::ScopedFd fd(open("/etc/passwd", 0));
  if (!fd) return;
  long n = read(fd.get(), buf, sizeof(buf) - 1);
  if (n <= 0) return;
  buf[n] = '\0';
  for (char* line = buf; *line != '\0';) {
    char* end = strchr(line, '\n');
    char* fields[6];
    if (end != nullptr) *end = '\0';
    if (*line != '\0' && *line != '#' &&
        SplitPasswdFields(line, fields) == 6 &&
        ParseU32(fields[1]) == uid && fields[4][0] == '/') {
      if (fields[4][1] != '\0')
        snprintf(out, size, "%s/.wm.conf", fields[4]);
      else
        snprintf(out, size, "/.wm.conf");
      return;
    }
    if (end == nullptr) break;
    line = end + 1;
  }
}

int LoadConfigFiles(k_wm_config* cfg) {
  if (wm_config_get(cfg) != 0) return -1;
  char user_conf[96];
  UserConfigPath(user_conf, sizeof(user_conf));
  ParseConfigFile("/etc/wm.conf", cfg);
  ParseConfigFile(user_conf, cfg);
  return 0;
}

uint32_t ActiveWorkspace() {
  k_winsummary win;
  for (int i = 0; i < kMaxClients; i++) {
    if (gui_window_list(i, &win) != 0) break;
    return (win.state >> K_WIN_STATE_ACTIVE_WS_SHIFT) & K_WIN_STATE_WS_MASK;
  }
  return 0;
}

int SendDesktop(const char* verb, const char* payload) {
  int handle = slip_connect("svc://desktop");
  if (handle < 0) return -1;
  long rc = slip_send(handle, K_SLIP_TEXT, verb, payload,
                      static_cast<uint32_t>(strlen(payload)));
  slip_close(handle);
  return rc < 0 ? -1 : 0;
}

int CommandNotify(const char* message) {
  if (SendDesktop("notify", message) != 0) {
    printf("kctl: desktop notification service unavailable\n");
    return 1;
  }
  return 0;
}

int CommandTheme(const char* theme) {
  if (SendDesktop("theme", theme) != 0) {
    printf("kctl: desktop theme service unavailable\n");
    return 1;
  }
  printf("kctl: theme = %s\n", theme);
  return 0;
}

int CommandStatus(bool record) {
  k_wm_config cfg;
  if (wm_config_get(&cfg) != 0) {
    printf("kctl: wm_config_get failed\n");
    return 1;
  }
  if (record) {
    krec_col cols[] = {{"key", KREC_STR}, {"value", KREC_STR}};
    krec_begin(1, cols, 2);
  }
  for (const ConfigKey& key : kKeys) {
    char value[kTextCap];
    FormatValue(cfg, key, value, sizeof(value));
    if (record) {
      krec_row(1, 2, key.name, value);
    } else {
      printf("%-20s %s\n", key.name, value);
    }
  }
  return 0;
}

int CommandReload() {
  k_wm_config cfg;

  /* Keybinding and window-rule state belongs to the desktop, so prefer the
   * desktop service. The direct scalar-config update remains the fallback
   * for a serial console with no compositor. */
  int desktop = slip_connect("svc://desktop");
  if (desktop >= 0) {
    char reply[512];
    k_slip_msg meta;
    long n = slip_call(desktop, K_SLIP_TEXT, "reload", "reload", 6,
                       reply, sizeof(reply) - 1, 1500, &meta);
    slip_close(desktop);
    if (n < 0) {
      printf("kctl: desktop reload query failed\n");
      return 1;
    }
    reply[n] = '\0';
    if (strncmp(reply, "ok ", 3) == 0 || strcmp(reply, "ok") == 0) {
      printf("kctl: reloaded wm.conf (%s)\n", reply);
      return 0;
    }
    printf("kctl: desktop reload failed (%s)\n", reply);
    return 1;
  }
  if (LoadConfigFiles(&cfg) != 0 || wm_config_set(&cfg) != 0) {
    printf("kctl: reload failed\n");
    return 1;
  }
  printf("kctl: reloaded wm.conf\n");
  return 0;
}

int CommandSet(const char* key, const char* value) {
  k_wm_config cfg;
  if (FindKey(key) == nullptr) {
    printf("kctl: unknown key '%s'\n", key);
    return 2;
  }
  if (wm_config_get(&cfg) != 0) return 1;
  SetKeyValue(&cfg, key, value);
  if (wm_config_set(&cfg) != 0) {
    printf("kctl: set %s denied\n", key);
    return 1;
  }
  printf("kctl: %s = %s\n", key, value);
  return 0;
}

int CommandForm(const char* mode) {
  k_wm_config cfg;
  uint32_t formation = K_WM_FORM_FREE;
  int action = K_WIN_CTL_CYCLE_FORMATION;

  if (strcmp(mode, "cycle") != 0) {
    formation = FormationFromName(mode);
    action = K_WIN_CTL_SET_FORMATION | (static_cast<int>(formation) << 8);
  }
  if (gui_window_control(ActiveWorkspace(), action) == 0) {
    printf("kctl: formation = %s\n",
           strcmp(mode, "cycle") == 0 ? "cycle" : FormationName(formation));
    return 0;
  }

  if (wm_config_get(&cfg) != 0) return 1;
  if (strcmp(mode, "cycle") == 0) {
    cfg.default_formation =
        (cfg.default_formation + 1U) % K_WM_FORM_COUNT;
  } else {
    cfg.default_formation = formation;
  }
  if (wm_config_set(&cfg) != 0) {
    printf("kctl: formation change denied\n");
    return 1;
  }
  printf("kctl: formation = %s\n", FormationName(cfg.default_formation));
  return 0;
}

int CommandWorkspaceInfo() {
  struct k_wm_ws_info info;
  if (wm_workspaces_get(&info) != 0) {
    printf("kctl: wm_workspaces_get failed\n");
    return 1;
  }
  printf("workspace = %u\n", info.active + 1U);
  printf("previous = %u\n", info.previous + 1U);
  for (uint32_t i = 0; i < K_WM_MAX_WORKSPACES; i++) {
    printf("%u %s %u windows%s\n", i + 1U, FormationName(info.formation[i]),
           info.windows[i], i == info.active ? " *" : "");
  }
  return 0;
}

int CommandFocus(const char* text) {
  int dir = wm_bind_dir_from_name(text);
  int action;
  uint32_t wid;

  if (dir >= 0) {
    action = K_WIN_CTL_FOCUS_SPATIAL;
    wid = static_cast<uint32_t>(dir);
  } else if (strcmp(text, "next") == 0) {
    action = K_WIN_CTL_FOCUS_DIR;
    wid = 1;
  } else if (strcmp(text, "prev") == 0) {
    action = K_WIN_CTL_FOCUS_DIR;
    wid = 0;
  } else {
    printf("kctl: direction must be left|right|up|down|next|prev\n");
    return 2;
  }
  if (gui_window_control(wid, action) != 0) {
    printf("kctl: focus failed\n");
    return 1;
  }
  printf("kctl: focus %s\n", text);
  return 0;
}

int CommandMove(const char* text) {
  int dir = wm_bind_dir_from_name(text);

  if (dir < 0) {
    printf("kctl: direction must be left|right|up|down\n");
    return 2;
  }
  if (gui_window_control(static_cast<uint32_t>(dir),
                         K_WIN_CTL_MOVE_SPATIAL) != 0) {
    printf("kctl: move failed\n");
    return 1;
  }
  printf("kctl: move %s\n", text);
  return 0;
}

int CommandWorkspace(const char* text) {
  uint32_t wid;
  struct k_wm_ws_info info;

  if (!strcmp(text, "back")) {
    wid = K_WIN_WS_BACK;
  } else if (!strcmp(text, "next")) {
    wid = K_WIN_WS_NEXT;
  } else if (!strcmp(text, "prev")) {
    wid = K_WIN_WS_PREV;
  } else {
    uint32_t ws = ParseU32(text);
    if (ws < 1 || ws > K_WM_MAX_WORKSPACES) {
      printf("kctl: workspace must be 1..%u, back, next or prev\n",
             K_WM_MAX_WORKSPACES);
      return 2;
    }
    wid = ws - 1U;
  }
  if (gui_window_control(wid, K_WIN_CTL_SWITCH_WS) != 0) {
    printf("kctl: workspace switch failed\n");
    return 1;
  }
  /* The request may resolve to a different workspace than requested
   * (back-and-forth, or a no-op), so report the real result. */
  if (wm_workspaces_get(&info) != 0) {
    printf("kctl: wm_workspaces_get failed\n");
    return 1;
  }
  printf("kctl: workspace = %u\n", info.active + 1U);
  return 0;
}

int CommandClients(bool record) {
  if (record) {
    krec_col cols[] = {
      {"wid", KREC_INT}, {"pid", KREC_INT}, {"x", KREC_INT},
      {"y", KREC_INT}, {"width", KREC_INT}, {"height", KREC_INT},
      {"state", KREC_HEX}, {"marks", KREC_STR}, {"title", KREC_STR},
    };
    krec_begin(1, cols, 9);
  } else {
    printf("%-4s %-5s %-6s %-6s %-8s %-16s %s\n", "WID", "PID", "POS",
           "SIZE", "STATE", "MARKS", "TITLE");
  }
  for (int i = 0; i < kMaxClients; i++) {
    k_winsummary win;
    char pos[32], size[32], state[24], wid[16], pid[16], x[16], y[16];
    char width[16], height[16], marks[24];
    if (gui_window_list(i, &win) != 0) break;
    snprintf(pos, sizeof(pos), "%d,%d", win.x, win.y);
    snprintf(size, sizeof(size), "%ux%u", win.width, win.height);
    snprintf(state, sizeof(state), "0x%x", win.state);
    if ((win.state & K_WIN_STATE_SCRATCHPAD) != 0) {
      snprintf(marks, sizeof(marks), "scratchpad-%s",
               (win.state & K_WIN_STATE_SCRATCHPAD_SHOWN) != 0
                   ? "shown" : "hidden");
    } else {
      snprintf(marks, sizeof(marks), "-");
    }
    if (record) {
      snprintf(wid, sizeof(wid), "%u", win.wid);
      snprintf(pid, sizeof(pid), "%d", win.pid);
      snprintf(x, sizeof(x), "%d", win.x);
      snprintf(y, sizeof(y), "%d", win.y);
      snprintf(width, sizeof(width), "%u", win.width);
      snprintf(height, sizeof(height), "%u", win.height);
      krec_row(1, 9, wid, pid, x, y, width, height, state, marks,
               win.title);
    } else {
      printf("%-4u %-5d %-6s %-6s %-8s %-16s %s\n", win.wid, win.pid,
             pos, size, state, marks, win.title);
    }
  }
  return 0;
}

int CommandSelftest() {
  k_wm_config original;
  k_wm_config test;
  k_wm_config verify;
  char conf[] = "formation = monocle\ngaps_inner = 17\n"
                "titlebar = compact\nmaster_ratio = 71\n";

  if (wm_config_get(&original) != 0) {
    printf("kctl selftest: wm_config_get failed\n");
    return 1;
  }
  test = original;
  test.master_ratio_pct = 200;
  if (wm_config_set(&test) != 0 || wm_config_get(&verify) != 0 ||
      verify.master_ratio_pct != 80) {
    printf("kctl selftest: clamp verification failed\n");
    wm_config_set(&original);
    return 1;
  }
  ParseConfigText(conf, &test);
  if (test.default_formation != K_WM_FORM_MONOCLE ||
      test.gaps_inner != 17 || test.titlebar_mode != K_WM_TITLE_COMPACT ||
      test.master_ratio_pct != 71) {
    printf("kctl selftest: config parse failed\n");
    wm_config_set(&original);
    return 1;
  }
  if (wm_config_set(&original) != 0) {
    printf("kctl selftest: restore failed\n");
    return 1;
  }
  printf("KCTL SELFTEST OK\n");
  return 0;
}

int CommandBinds() {
  k_wm_bind_table table;
  if (wm_bindings_get(&table) != 0) {
    printf("kctl: wm_bindings_get failed\n");
    return 1;
  }
  printf("%-3s %-22s %-18s %s\n", "IDX", "CHORD", "ACTION", "ARGS");
  for (uint32_t i = 0; i < table.count; i++) {
    const k_wm_bind& bind = table.entries[i];
    char chord[48];
    const char* action = wm_bind_action_name(bind.action);
    char args[32] = "";

    wm_bind_format_chord(bind.mods, bind.key, chord, sizeof(chord));
    if (bind.action == K_WM_BIND_ACT_FORMATION_SET) {
      snprintf(args, sizeof(args), "%s", FormationName(bind.arg));
    } else if (bind.action == K_WM_BIND_ACT_WORKSPACE_SWITCH ||
               bind.action == K_WM_BIND_ACT_WORKSPACE_MOVE) {
      snprintf(args, sizeof(args), "%u", bind.arg + 1U);
    } else if (bind.action == K_WM_BIND_ACT_FOCUS_DIR ||
               bind.action == K_WM_BIND_ACT_MOVE_DIR) {
      snprintf(args, sizeof(args), "%s", wm_bind_dir_name(bind.arg));
    }
    printf("%-3u %-22s %-18s %s\n", i, chord, action, args);
  }
  return 0;
}

int CommandRules() {
  int handle = slip_connect("svc://desktop");
  if (handle < 0) {
    printf("kctl: desktop service unavailable\n");
    return 1;
  }
  char reply[K_SLIP_MAX_PAYLOAD + 1];
  k_slip_msg meta;
  long n = slip_call(handle, K_SLIP_TEXT, "rules", "", 0, reply,
                     K_SLIP_MAX_PAYLOAD, 1000, &meta);
  slip_close(handle);
  if (n < 0) {
    printf("kctl: desktop rules query failed\n");
    return 1;
  }
  reply[n] = '\0';
  printf("%s", reply);
  return 0;
}

void Usage() {
  printf("usage: kctl <command> [args]\n"
         "  status [-r]\n"
         "  reload\n"
         "  set <key> <value>\n"
         "  form <free|wingman|grid|deck|bsp|monocle|cycle>\n"
         "  ws [<1..4>|back|next|prev]\n"
         "  focus <left|right|up|down|next|prev>\n"
         "  move <left|right|up|down>\n"
         "  clients [-r]\n"
         "  binds\n"
         "  rules\n"
         "  selftest\n");
}

int Main(int argc, char** argv) {
  const char* cwd_arg = nullptr;
  argc = krec_strip_cwd(argc, argv, &cwd_arg);
  if (argc < 2) {
    Usage();
    return 2;
  }
  if (strcmp(argv[1], "status") == 0)
    return CommandStatus(argc > 2 && strcmp(argv[2], "-r") == 0);
  if (strcmp(argv[1], "reload") == 0) return CommandReload();
  if (strcmp(argv[1], "notify") == 0 && argc >= 3) {
    char message[256];
    size_t used = 0;
    message[0] = '\0';
    for (int i = 2; i < argc; i++) {
      int n = snprintf(message + used, sizeof(message) - used, "%s%s",
                       i == 2 ? "" : " ", argv[i]);
      if (n < 0 || static_cast<size_t>(n) >= sizeof(message) - used) break;
      used += static_cast<size_t>(n);
    }
    return CommandNotify(message);
  }
  if (strcmp(argv[1], "theme") == 0 && argc == 3)
    return CommandTheme(argv[2]);
  if (strcmp(argv[1], "set") == 0 && argc == 4)
    return CommandSet(argv[2], argv[3]);
  if (strcmp(argv[1], "form") == 0 && argc == 3)
    return CommandForm(argv[2]);
  if (strcmp(argv[1], "ws") == 0 && argc == 2)
    return CommandWorkspaceInfo();
  if (strcmp(argv[1], "ws") == 0 && argc == 3)
    return CommandWorkspace(argv[2]);
  if (strcmp(argv[1], "focus") == 0 && argc == 3)
    return CommandFocus(argv[2]);
  if (strcmp(argv[1], "move") == 0 && argc == 3)
    return CommandMove(argv[2]);
  if (strcmp(argv[1], "clients") == 0)
    return CommandClients(argc > 2 && strcmp(argv[2], "-r") == 0);
  if (strcmp(argv[1], "binds") == 0) return CommandBinds();
  if (strcmp(argv[1], "rules") == 0) return CommandRules();
  if (strcmp(argv[1], "selftest") == 0) return CommandSelftest();
  Usage();
  return 2;
}

}  // namespace
}  // namespace kestrel::kctl

extern "C" int main(int argc, char** argv) {
  return kestrel::kctl::Main(argc, argv);
}
