// Aerie Atlas: live KestrelOS topology inspector and visualizer.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <gui.h>
#include <kestrel.h>
#include <kxx/core.h>
#include <kxx/gui.h>
#include <mission.h>

namespace kestrel::atlas {
namespace {

constexpr int kMaxNodes = 160;
constexpr int kMaxEdges = 256;
constexpr int kFileCap = 16384;
constexpr int kLabelCap = 48;
constexpr int kDetailCap = 96;
constexpr int kEdgeLabelCap = 20;

constexpr uint32_t kMissionColor = 0xA855F7U;
constexpr uint32_t kProcColor = 0x38BDF8U;
constexpr uint32_t kSlipColor = 0x22C55EU;
constexpr uint32_t kSocketColor = 0xF59E0BU;
constexpr uint32_t kHangarColor = 0x94A3B8U;

enum class NodeKind { kMission, kProc, kSlip, kSocket, kHangar };

struct Node {
  NodeKind kind;
  int id;
  int pid;
  uint32_t uid;
  char label[kLabelCap];
  char detail[kDetailCap];
  int metric0;
  int metric1;
  uint32_t color;
};

struct Edge {
  int from;
  int to;
  char label[kEdgeLabelCap];
};

class TopologyGraph {
 public:
  TopologyGraph() = default;
  TopologyGraph(const TopologyGraph&) = delete;
  TopologyGraph& operator=(const TopologyGraph&) = delete;

  bool AddNode(const Node& node) { return nodes_.PushBack(node); }

  bool AddEdge(int from, int to, const char* label) {
    if (from < 0 || to < 0 || from >= static_cast<int>(nodes_.size()) ||
        to >= static_cast<int>(nodes_.size())) {
      return false;
    }
    for (int i = 0; i < static_cast<int>(edges_.size()); i++) {
      const Edge& existing = edges_[i];
      if (existing.from == from && existing.to == to &&
          strcmp(existing.label, label) == 0) {
        return true;
      }
    }
    Edge edge;
    edge.from = from;
    edge.to = to;
    CopyString(edge.label, sizeof(edge.label), label);
    return edges_.PushBack(edge);
  }

  void Clear() {
    nodes_.Clear();
    edges_.Clear();
  }

  int node_count() const { return static_cast<int>(nodes_.size()); }
  int edge_count() const { return static_cast<int>(edges_.size()); }
  const Node& node(int index) const { return nodes_[index]; }
  const Edge& edge(int index) const { return edges_[index]; }

  int FindNode(NodeKind kind, int id) const {
    for (int i = 0; i < node_count(); i++) {
      const Node& n = nodes_[i];
      if (n.kind == kind && n.id == id) return i;
    }
    return -1;
  }

  int CountKind(NodeKind kind) const {
    int count = 0;
    for (int i = 0; i < node_count(); i++)
      if (nodes_[i].kind == kind) count++;
    return count;
  }

 private:
  static void CopyString(char* out, size_t cap, const char* in) {
    if (cap == 0) return;
    size_t i = 0;
    if (in != nullptr) {
      for (; i + 1 < cap && in[i] != 0; i++) out[i] = in[i];
    }
    out[i] = 0;
  }

  kxx::FixedVec<Node, kMaxNodes> nodes_;
  kxx::FixedVec<Edge, kMaxEdges> edges_;
};

struct LayoutPoint {
  int x;
  int y;
  int w;
  int h;
  bool visible;
};

const char* KindName(NodeKind kind) {
  switch (kind) {
    case NodeKind::kMission:
      return "mission";
    case NodeKind::kProc:
      return "proc";
    case NodeKind::kSlip:
      return "slip";
    case NodeKind::kSocket:
      return "socket";
    case NodeKind::kHangar:
      return "hangar";
  }
  return "unknown";
}

unsigned KindFilterBit(NodeKind kind) {
  return 1U << static_cast<unsigned>(kind);
}

int UiSmallH() {
  return font_get_ui(FONT_SMALL, FONT_REGULAR, FONT_ROMAN)->h;
}

int UiBodyH() { return gui_ui_font_h(); }

int UiHeaderH() {
  return UiBodyH() + UiSmallH() + 26;  // 54 px at the normal tier.
}

int UiButtonH() { return UiSmallH() + 18; }  // 30 px at the normal tier.

int MeasureSmall(const char* label, bool bold) {
  return gui_measure_text_aa(label, FONT_SMALL,
                             bold ? FONT_BOLD : FONT_REGULAR, FONT_ROMAN,
                             nullptr);
}

int ButtonWidth(const char* label, int minimum) {
  int width = MeasureSmall(label, true) + 24;
  return width > minimum ? width : minimum;
}

int RefreshWidth() { return ButtonWidth("REF", 58); }

int ChipWidth() {
  int width = ButtonWidth("MI", 38);
  static const char* const names[] = {"PR", "SL", "SO", "HA"};
  for (int i = 0; i < 4; i++) {
    int other = ButtonWidth(names[i], 38);
    if (other > width) width = other;
  }
  return width;
}

gui_rc TopRefreshRect(int width) {
  return gui_mkrc(width - 12 - RefreshWidth(), 12, RefreshWidth(),
                  UiButtonH());
}

gui_rc FilterChipRect(int width, int index) {
  int chip_w = ChipWidth();
  int refresh_x = width - 12 - RefreshWidth();
  int right_x = refresh_x - 8 - chip_w;
  return gui_mkrc(right_x - (4 - index) * (chip_w + 4), 12, chip_w,
                  UiButtonH());
}

void TextFit(kxx::Window* window, int x, int y, const char* text, int size,
             int weight, uint32_t color, int max_w) {
  if (max_w <= 0) return;
  gui_draw_text_aa_run(window->Raw(), x, y, text, -1, size, weight, FONT_ROMAN,
                       color, GUI_TRANSPARENT, max_w, 1);
}

void CopyString(char* out, size_t cap, const char* in) {
  if (cap == 0) return;
  size_t i = 0;
  if (in != nullptr) {
    for (; i + 1 < cap && in[i] != '\0'; i++) out[i] = in[i];
  }
  out[i] = '\0';
}

void Sanitize(char* s) {
  for (; *s != '\0'; s++) {
    if (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') *s = '_';
  }
}

bool NextField(const char** cursor, char* out, size_t cap) {
  const char* p = *cursor;
  size_t n = 0;
  while (*p == '\t' || *p == '\r') p++;
  if (*p == '\0' || *p == '\n') {
    *cursor = p;
    return false;
  }
  while (*p != '\0' && *p != '\n' && *p != '\t' && *p != '\r') {
    if (n + 1 < cap) out[n++] = *p;
    p++;
  }
  out[n] = '\0';
  *cursor = p;
  return true;
}

int ParseInt(const char* s) {
  int value = 0;
  int sign = 1;
  if (*s == '-') {
    sign = -1;
    s++;
  }
  while (*s >= '0' && *s <= '9') {
    value = value * 10 + (*s - '0');
    s++;
  }
  return sign * value;
}

uint32_t ParseHex(const char* s) {
  uint32_t value = 0;
  if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
  for (;; s++) {
    int digit;
    if (*s >= '0' && *s <= '9') {
      digit = *s - '0';
    } else if (*s >= 'a' && *s <= 'f') {
      digit = *s - 'a' + 10;
    } else if (*s >= 'A' && *s <= 'F') {
      digit = *s - 'A' + 10;
    } else {
      break;
    }
    value = (value << 4) | static_cast<uint32_t>(digit);
  }
  return value;
}

int ReadTextFile(const char* path, char* out, size_t cap) {
  if (cap == 0) return -1;
  kxx::ScopedFd fd(open(path, 0));
  if (!fd) return -1;
  size_t total = 0;
  while (total + 1 < cap) {
    long n = read(fd.get(), out + total, cap - total - 1);
    if (n <= 0) break;
    total += static_cast<size_t>(n);
  }
  out[total] = '\0';
  return static_cast<int>(total);
}

void AddNode(TopologyGraph* graph, NodeKind kind, int id, int pid, uint32_t uid,
             const char* label, const char* detail, int metric0, int metric1,
             uint32_t color) {
  Node node;
  node.kind = kind;
  node.id = id;
  node.pid = pid;
  node.uid = uid;
  CopyString(node.label, sizeof(node.label), label);
  CopyString(node.detail, sizeof(node.detail), detail);
  node.metric0 = metric0;
  node.metric1 = metric1;
  node.color = color;
  graph->AddNode(node);
}

int WindowCountForPid(int pid) {
  struct k_winsummary info;
  int count = 0;
  for (int index = 0; index < 64 && gui_window_list(index, &info) == 0;
       index++) {
    if (info.pid == pid) count++;
  }
  return count;
}

int CollectProcs(TopologyGraph* graph) {
  static char text[kFileCap];
  int before = graph->CountKind(NodeKind::kProc);
  int bytes = ReadTextFile("/dev/procs", text, sizeof(text));
  if (bytes > 0) {
    const char* line = text;
    bool first = true;
    while (*line != '\0') {
      const char* end = strchr(line, '\n');
      size_t len =
          end == nullptr ? strlen(line) : static_cast<size_t>(end - line);
      char row[256];
      if (len >= sizeof(row)) len = sizeof(row) - 1;
      memcpy(row, line, len);
      row[len] = '\0';
      if (first) {
        first = false;
      } else if (row[0] != '\0') {
        const char* cursor = row;
        char pid_s[16], ppid_s[16], uid_s[16], cpu_s[16], state[24];
        char name[32], caps_s[24];
        if (NextField(&cursor, pid_s, sizeof(pid_s)) &&
            NextField(&cursor, ppid_s, sizeof(ppid_s)) &&
            NextField(&cursor, uid_s, sizeof(uid_s)) &&
            NextField(&cursor, cpu_s, sizeof(cpu_s)) &&
            NextField(&cursor, state, sizeof(state)) &&
            NextField(&cursor, name, sizeof(name)) &&
            NextField(&cursor, caps_s, sizeof(caps_s))) {
          int pid = ParseInt(pid_s);
          char detail[96];
          snprintf(detail, sizeof(detail), "state:%s ppid:%s cpu:%s wins:%d",
                   state, ppid_s, cpu_s, WindowCountForPid(pid));
          AddNode(graph, NodeKind::kProc, pid, pid,
                  static_cast<uint32_t>(ParseInt(uid_s)), name, detail,
                  ParseInt(ppid_s), 0, kProcColor);
        }
      }
      if (end == nullptr) break;
      line = end + 1;
    }
  }

  if (graph->CountKind(NodeKind::kProc) == before) {
    struct k_psinfo info;
    for (int index = 0; psinfo(index, &info) == 0; index++) {
      char detail[96];
      snprintf(detail, sizeof(detail), "state:%d ppid:%d wins:%d", info.state,
               info.ppid, WindowCountForPid(info.pid));
      AddNode(graph, NodeKind::kProc, info.pid, info.pid, info.uid, info.name,
              detail, info.ppid, 0, kProcColor);
    }
  }
  return graph->CountKind(NodeKind::kProc) - before;
}

uint32_t MissionOwnerUid(uint32_t id) {
  struct k_mission_info info;
  for (unsigned index = 0; mission_info(index, &info) == 0; index++) {
    if (info.id == id) return info.owner_uid;
  }
  return 0;
}

int CollectMissions(TopologyGraph* graph) {
  int before = graph->CountKind(NodeKind::kMission);
  static char text[kFileCap];
  if (ReadTextFile("/dev/missions", text, sizeof(text)) > 0) {
    const char* line = text;
    bool first = true;
    while (*line != '\0') {
      const char* end = strchr(line, '\n');
      size_t len =
          end == nullptr ? strlen(line) : static_cast<size_t>(end - line);
      char row[384];
      if (len >= sizeof(row)) len = sizeof(row) - 1;
      memcpy(row, line, len);
      row[len] = '\0';
      if (first) {
        first = false;
      } else if (row[0] != '\0') {
        const char* cursor = row;
        char id_s[16], pid_s[16], app[48], title[96], granted[24];
        char revoked[24], uses_s[16], denies_s[16], last_deny[48];
        if (NextField(&cursor, id_s, sizeof(id_s)) &&
            NextField(&cursor, pid_s, sizeof(pid_s)) &&
            NextField(&cursor, app, sizeof(app)) &&
            NextField(&cursor, title, sizeof(title)) &&
            NextField(&cursor, granted, sizeof(granted)) &&
            NextField(&cursor, revoked, sizeof(revoked)) &&
            NextField(&cursor, uses_s, sizeof(uses_s)) &&
            NextField(&cursor, denies_s, sizeof(denies_s)) &&
            NextField(&cursor, last_deny, sizeof(last_deny))) {
          int id = ParseInt(id_s);
          int pid = ParseInt(pid_s);
          char detail[112];
          snprintf(detail, sizeof(detail), "uses:%s denies:%s %s", uses_s,
                   denies_s, title);
          AddNode(graph, NodeKind::kMission, id, pid, MissionOwnerUid(id), app,
                  detail, ParseInt(uses_s), ParseInt(denies_s), kMissionColor);
          int mission_node = graph->FindNode(NodeKind::kMission, id);
          int proc_node = graph->FindNode(NodeKind::kProc, pid);
          if (proc_node >= 0) graph->AddEdge(mission_node, proc_node, "runs");
        }
      }
      if (end == nullptr) break;
      line = end + 1;
    }
  }

  struct k_mission_info info;
  for (unsigned index = 0; mission_info(index, &info) == 0; index++) {
    int id = static_cast<int>(info.id);
    int mission_node = graph->FindNode(NodeKind::kMission, id);
    if (mission_node < 0) {
      char detail[96];
      const char* label =
          info.grant.app[0] != '\0' ? info.grant.app : "mission";
      snprintf(detail, sizeof(detail), "tasks:%u uid:%u", info.task_count,
               info.owner_uid);
      AddNode(graph, NodeKind::kMission, id, -1, info.owner_uid, label, detail,
              static_cast<int>(info.task_count),
              static_cast<int>(info.pid_count), kMissionColor);
      mission_node = graph->FindNode(NodeKind::kMission, id);
    }
    for (uint32_t i = 0; i < info.pid_count && i < K_MISSION_PIDS; i++) {
      int proc_node = graph->FindNode(NodeKind::kProc, info.pids[i]);
      if (proc_node >= 0) graph->AddEdge(mission_node, proc_node, "runs");
    }
  }
  return graph->CountKind(NodeKind::kMission) - before;
}

int CollectSlipstream(TopologyGraph* graph) {
  static char text[kFileCap];
  int before = graph->CountKind(NodeKind::kSlip);
  if (ReadTextFile("/dev/slipstream", text, sizeof(text)) <= 0) return 0;

  const char* line = text;
  bool first = true;
  while (*line != '\0') {
    const char* end = strchr(line, '\n');
    size_t len =
        end == nullptr ? strlen(line) : static_cast<size_t>(end - line);
    char row[256];
    if (len >= sizeof(row)) len = sizeof(row) - 1;
    memcpy(row, line, len);
    row[len] = '\0';
    if (first) {
      first = false;
    } else if (row[0] != '\0') {
      const char* cursor = row;
      char handle_s[20], name[48], schema[48], pid_s[16], uid_s[16];
      char queued_s[16], rx_s[16], tx_s[16], drops_s[16];
      if (NextField(&cursor, handle_s, sizeof(handle_s)) &&
          NextField(&cursor, name, sizeof(name)) &&
          NextField(&cursor, schema, sizeof(schema)) &&
          NextField(&cursor, pid_s, sizeof(pid_s)) &&
          NextField(&cursor, uid_s, sizeof(uid_s)) &&
          NextField(&cursor, queued_s, sizeof(queued_s)) &&
          NextField(&cursor, rx_s, sizeof(rx_s)) &&
          NextField(&cursor, tx_s, sizeof(tx_s)) &&
          NextField(&cursor, drops_s, sizeof(drops_s))) {
        int handle = static_cast<int>(ParseHex(handle_s));
        int owner_pid = ParseInt(pid_s);
        char detail[112];
        snprintf(detail, sizeof(detail), "schema:%s q:%s rx:%s tx:%s", schema,
                 queued_s, rx_s, tx_s);
        AddNode(graph, NodeKind::kSlip, handle, owner_pid,
                static_cast<uint32_t>(ParseInt(uid_s)), name, detail,
                ParseInt(queued_s), ParseInt(drops_s), kSlipColor);
        int slip_node = graph->FindNode(NodeKind::kSlip, handle);
        int proc_node = graph->FindNode(NodeKind::kProc, owner_pid);
        if (proc_node >= 0) graph->AddEdge(proc_node, slip_node, "binds");
      }
    }
    if (end == nullptr) break;
    line = end + 1;
  }
  return graph->CountKind(NodeKind::kSlip) - before;
}

int CollectSockets(TopologyGraph* graph) {
  static char text[kFileCap];
  int before = graph->CountKind(NodeKind::kSocket);
  if (ReadTextFile("/dev/sockets", text, sizeof(text)) <= 0) return 0;

  const char* line = text;
  bool first = true;
  while (*line != '\0') {
    const char* end = strchr(line, '\n');
    size_t len =
        end == nullptr ? strlen(line) : static_cast<size_t>(end - line);
    char row[256];
    if (len >= sizeof(row)) len = sizeof(row) - 1;
    memcpy(row, line, len);
    row[len] = '\0';
    if (first) {
      first = false;
    } else if (row[0] != '\0') {
      const char* cursor = row;
      char slot_s[16], pid_s[16], state[24], local_s[16], peer_ip[40];
      char peer_port_s[16], rx_s[20], tx_s[20];
      if (NextField(&cursor, slot_s, sizeof(slot_s)) &&
          NextField(&cursor, pid_s, sizeof(pid_s)) &&
          NextField(&cursor, state, sizeof(state)) &&
          NextField(&cursor, local_s, sizeof(local_s)) &&
          NextField(&cursor, peer_ip, sizeof(peer_ip)) &&
          NextField(&cursor, peer_port_s, sizeof(peer_port_s)) &&
          NextField(&cursor, rx_s, sizeof(rx_s)) &&
          NextField(&cursor, tx_s, sizeof(tx_s))) {
        int slot = ParseInt(slot_s);
        int pid = ParseInt(pid_s);
        char label[48];
        char detail[112];
        snprintf(label, sizeof(label), "tcp/%s", local_s);
        snprintf(detail, sizeof(detail), "%s %s:%s rx:%s tx:%s", state, peer_ip,
                 peer_port_s, rx_s, tx_s);
        AddNode(graph, NodeKind::kSocket, slot, pid, 0, label, detail,
                ParseInt(rx_s), ParseInt(tx_s), kSocketColor);
        int socket_node = graph->FindNode(NodeKind::kSocket, slot);
        int proc_node = graph->FindNode(NodeKind::kProc, pid);
        if (proc_node >= 0) graph->AddEdge(proc_node, socket_node, "tcp");
      }
    }
    if (end == nullptr) break;
    line = end + 1;
  }
  return graph->CountKind(NodeKind::kSocket) - before;
}

int CollectHangar(TopologyGraph* graph) {
  int before = graph->CountKind(NodeKind::kHangar);
  struct k_hangar_info info;
  for (int index = 0; hangar_list(index, &info) == 0; index++) {
    char detail[112];
    const char* label = info.name[0] != '\0' ? info.name : info.title;
    if (label[0] == '\0') label = "hangar";
    snprintf(detail, sizeof(detail), "bay:%u bytes:%lu pages:%u", info.bay,
             static_cast<unsigned long>(info.bytes), info.pages);
    AddNode(graph, NodeKind::kHangar, static_cast<int>(info.bay), info.orig_pid,
            info.uid, label, detail, static_cast<int>(info.pages),
            static_cast<int>(info.nwins), kHangarColor);
    int hangar_node =
        graph->FindNode(NodeKind::kHangar, static_cast<int>(info.bay));
    int proc_node = graph->FindNode(NodeKind::kProc, info.orig_pid);
    if (proc_node >= 0) graph->AddEdge(proc_node, hangar_node, "parked");
  }
  return graph->CountKind(NodeKind::kHangar) - before;
}

void CollectTopology(TopologyGraph* graph) {
  graph->Clear();
  CollectProcs(graph);
  CollectMissions(graph);
  CollectSlipstream(graph);
  CollectSockets(graph);
  CollectHangar(graph);
}

int DumpTopology(const TopologyGraph& graph, bool raw) {
  if (raw) {
    puts("@krec kind:str id:int pid:int label:str detail:str");
    for (int i = 0; i < graph.node_count(); i++) {
      const Node& n = graph.node(i);
      char label[kLabelCap];
      char detail[kDetailCap];
      CopyString(label, sizeof(label), n.label);
      CopyString(detail, sizeof(detail), n.detail);
      Sanitize(label);
      Sanitize(detail);
      printf("%s\t%d\t%d\t%s\t%s\n", KindName(n.kind), n.id, n.pid, label,
             detail);
    }
    return 0;
  }

  printf("ATLAS TOPOLOGY: %d nodes, %d edges\n", graph.node_count(),
         graph.edge_count());
  printf("missions:%d processes:%d slipstream:%d sockets:%d hangar:%d\n",
         graph.CountKind(NodeKind::kMission), graph.CountKind(NodeKind::kProc),
         graph.CountKind(NodeKind::kSlip), graph.CountKind(NodeKind::kSocket),
         graph.CountKind(NodeKind::kHangar));
  for (int i = 0; i < graph.node_count(); i++) {
    const Node& n = graph.node(i);
    printf("%s id=%d pid=%d uid=%u %s - %s\n", KindName(n.kind), n.id, n.pid,
           n.uid, n.label, n.detail);
  }
  for (int i = 0; i < graph.edge_count(); i++) {
    const Edge& e = graph.edge(i);
    printf("edge %s %s:%d -> %s:%d\n", e.label,
           KindName(graph.node(e.from).kind), graph.node(e.from).id,
           KindName(graph.node(e.to).kind), graph.node(e.to).id);
  }
  return 0;
}

LayoutPoint NodeLayout(const TopologyGraph& graph, int index, int width,
                       int height, unsigned filter_mask) {
  const Node& node = graph.node(index);
  int column = 0;
  if (node.kind == NodeKind::kProc) column = 1;
  if (node.kind == NodeKind::kSlip) column = 2;
  if (node.kind == NodeKind::kSocket || node.kind == NodeKind::kHangar)
    column = 3;

  LayoutPoint point = {0, 0, 0, 0, false};
  if ((filter_mask & KindFilterBit(node.kind)) == 0) return point;

  int ordinal = 0;
  for (int i = 0; i < index; i++) {
    NodeKind kind = graph.node(i).kind;
    if ((filter_mask & KindFilterBit(kind)) == 0) continue;
    int other_column = 0;
    if (kind == NodeKind::kProc) other_column = 1;
    if (kind == NodeKind::kSlip) other_column = 2;
    if (kind == NodeKind::kSocket || kind == NodeKind::kHangar)
      other_column = 3;
    if (other_column == column) ordinal++;
  }

  int col_w = width / 4;
  if (col_w < 170) col_w = 170;
  point.w = col_w - 28;
  if (point.w > 178) point.w = 178;
  point.h = UiSmallH() * 2 + 16;
  if (point.h < 48) point.h = 48;      /* exact 48 px normally */
  point.x = column * col_w + 14;
  point.y = UiHeaderH() + 28 + ordinal * (point.h + 8);
  point.visible = point.y + point.h < height - (UiButtonH() + 48);
  return point;
}

void DrawNode(kxx::Window* window, const TopologyGraph& graph, int index,
              int selected, unsigned filter_mask) {
  LayoutPoint p =
      NodeLayout(graph, index, window->w(), window->h(), filter_mask);
  if (!p.visible) return;
  const Node& n = graph.node(index);
  uint32_t fill = index == selected ? gui_mix(n.color, GUI_BLACK, 110)
                                    : gui_mix(GUI_SURFACE, GUI_BLACK, 20);
  window->RoundRect(gui_mkrc(p.x, p.y, p.w, p.h), 8, fill);
  window->StrokeRoundRect(gui_mkrc(p.x, p.y, p.w, p.h), 8, 1,
                          index == selected ? n.color : GUI_BORDER);
  window->FillCircle(p.x + 14, p.y + 15, 5, n.color);
  char clipped[kLabelCap];
  CopyString(clipped, sizeof(clipped), n.label);
  TextFit(window, p.x + 26, p.y + 7, clipped, FONT_SMALL, FONT_BOLD, GUI_TEXT,
          p.w - 34);
  char meta[72];
  snprintf(meta, sizeof(meta), "%s #%d pid %d", KindName(n.kind), n.id, n.pid);
  TextFit(window, p.x + 10, p.y + p.h - UiSmallH() - 8, meta, FONT_SMALL,
          FONT_REGULAR, GUI_TEXT_DIM, p.w - 20);
}

void DrawButton(kxx::Window* window, gui_rc rc, const char* label,
                bool enabled) {
  window->RoundRect(rc, 7, enabled ? GUI_ACCENT_DARK : GUI_SUNKEN);
  window->StrokeRoundRect(rc, 7, 1, enabled ? GUI_ACCENT : GUI_BORDER);
  int text_w = MeasureSmall(label, true);
  int tx = rc.x + (rc.w - text_w) / 2;
  int ty = rc.y + 6 + (UiSmallH() - 12) / 2;
  if (tx < rc.x + 3) tx = rc.x + 3;
  TextFit(window, tx, ty, label, FONT_SMALL, FONT_BOLD,
          enabled ? GUI_WHITE : GUI_TEXT_DIM, rc.w - 6);
}

bool Hit(gui_rc rc, int x, int y) {
  return x >= rc.x && y >= rc.y && x < rc.x + rc.w && y < rc.y + rc.h;
}

gui_rc BottomButtonRect(int height, int index) {
  int widths[3] = {ButtonWidth("Park to Hangar", 112),
                   ButtonWidth("End Mission", 104),
                   ButtonWidth("Refresh", 82)};
  int x = 12;
  for (int i = 0; i < index; i++) x += widths[i] + 8;
  return gui_mkrc(x, height - 12 - UiButtonH(), widths[index], UiButtonH());
}

void DrawTopology(kxx::Window* window, const TopologyGraph& graph, int selected,
                  unsigned filter_mask) {
  window->Clear(gui_mix(GUI_DESK_TOP, GUI_BLACK, 35));
  char summary[160];
  snprintf(
      summary, sizeof(summary),
      "ATLAS  nodes:%d edges:%d   missions:%d proc:%d slip:%d io:%d",
      graph.node_count(), graph.edge_count(),
      graph.CountKind(NodeKind::kMission), graph.CountKind(NodeKind::kProc),
      graph.CountKind(NodeKind::kSlip),
      graph.CountKind(NodeKind::kSocket) + graph.CountKind(NodeKind::kHangar));
  int header_h = UiHeaderH();
  int header_text_w = FilterChipRect(window->w(), 0).x - 24;
  window->Rect(0, 0, window->w(), header_h, gui_mix(GUI_PANEL, GUI_BLACK, 24));
  TextFit(window, 14, 10, summary, FONT_BODY, FONT_BOLD, GUI_TEXT,
          header_text_w);
  TextFit(window, 14, header_h - UiSmallH() - 8,
          "MISSIONS        PROCESSES        SLIPSTREAM       SOCKETS & HANGAR",
          FONT_SMALL, FONT_REGULAR, GUI_TEXT_DIM, header_text_w);
  static const char* const chip_names[] = {"MI", "PR", "SL", "SO", "HA"};
  for (int i = 0; i < 5; i++) {
    gui_rc chip = FilterChipRect(window->w(), i);
    bool enabled = (filter_mask & (1U << i)) != 0;
    window->RoundRect(chip, 7, enabled ? GUI_ACCENT_DARK : GUI_SUNKEN);
    window->StrokeRoundRect(chip, 7, 1, enabled ? GUI_ACCENT : GUI_BORDER);
    int tx = chip.x + (chip.w - gui_text_w(chip_names[i])) / 2;
    window->TextAA(tx, chip.y + 8, chip_names[i], FONT_SMALL, FONT_BOLD,
                   FONT_ROMAN, enabled ? GUI_WHITE : GUI_TEXT_DIM,
                   GUI_TRANSPARENT);
  }
  DrawButton(window, TopRefreshRect(window->w()), "REF", true);
  window->Rect(0, header_h - 1, window->w(), 1, GUI_EDGE);

  for (int i = 0; i < graph.edge_count(); i++) {
    const Edge& e = graph.edge(i);
    LayoutPoint a =
        NodeLayout(graph, e.from, window->w(), window->h(), filter_mask);
    LayoutPoint b =
        NodeLayout(graph, e.to, window->w(), window->h(), filter_mask);
    if (!a.visible || !b.visible) continue;
    window->LineAA(a.x + a.w, a.y + a.h / 2, b.x, b.y + b.h / 2,
                   gui_mix(GUI_ACCENT, GUI_WHITE, 40));
  }
  for (int i = 0; i < graph.node_count(); i++)
    DrawNode(window, graph, i, selected, filter_mask);

  int inspector_h = UiButtonH() + 42;   /* 72 px normally */
  int inspector_y = window->h() - inspector_h;
  int detail_w = window->w() - 24;
  window->Rect(0, inspector_y, window->w(), inspector_h,
               gui_mix(GUI_PANEL, GUI_BLACK, 20));
  window->Rect(0, inspector_y, window->w(), 1, GUI_EDGE);
  if (selected >= 0 && selected < graph.node_count()) {
    const Node& n = graph.node(selected);
    char line1[160];
    char line2[160];
    snprintf(line1, sizeof(line1), "%s  id:%d pid:%d uid:%u  %s",
             KindName(n.kind), n.id, n.pid, n.uid, n.label);
    snprintf(line2, sizeof(line2), "%s  metrics:%d/%d", n.detail, n.metric0,
             n.metric1);
    TextFit(window, 12, inspector_y + 8, line1, FONT_SMALL, FONT_BOLD,
            GUI_TEXT, detail_w);
    TextFit(window, 12, inspector_y + 8 + UiSmallH() + 7, line2, FONT_SMALL,
            FONT_REGULAR, GUI_TEXT_DIM, detail_w);
  } else {
    TextFit(window, 12, inspector_y + 16 + (UiSmallH() - 12) / 2,
            "Select a node for live details", FONT_SMALL, FONT_REGULAR,
            GUI_TEXT_DIM, detail_w);
  }

  bool proc_selected = selected >= 0 && selected < graph.node_count() &&
                       graph.node(selected).kind == NodeKind::kProc;
  bool mission_selected = selected >= 0 && selected < graph.node_count() &&
                          graph.node(selected).kind == NodeKind::kMission;
  DrawButton(window, BottomButtonRect(window->h(), 0), "Park to Hangar",
             proc_selected);
  DrawButton(window, BottomButtonRect(window->h(), 1), "End Mission",
             mission_selected);
  DrawButton(window, BottomButtonRect(window->h(), 2), "Refresh", true);
  window->Flush();
}

void ServiceSlipstream(int handle, const TopologyGraph& graph) {
  if (handle < 0) return;
  for (;;) {
    char request[256];
    struct k_slip_msg meta;
    long n = slip_recv(handle, request, sizeof(request) - 1, 0, &meta);
    if (n < 0) return;
    request[n] = '\0';
    if ((strcmp(meta.verb, "status") == 0 ||
         strcmp(meta.verb, "summary") == 0) &&
        meta.reply_handle != 0) {
      char reply[160];
      int len =
          snprintf(reply, sizeof(reply),
                   "nodes:%d edges:%d missions:%d procs:%d", graph.node_count(),
                   graph.edge_count(), graph.CountKind(NodeKind::kMission),
                   graph.CountKind(NodeKind::kProc));
      slip_send(static_cast<int>(meta.reply_handle), K_SLIP_REPLY, "ok", reply,
                static_cast<uint32_t>(len));
    }
  }
}

void RefreshGraph(TopologyGraph** graph) {
  (*graph)->Clear();
  CollectTopology(*graph);
}

int RunGraphical() {
  int sw = 0;
  int sh = 0;
  if (gui_screen(&sw, &sh) < 0) {
    puts("atlas: graphical framebuffer unavailable");
    return 1;
  }

  kxx::Window window;
  int win_h = 580 + (UiSmallH() - 12) * 4;
  int x = sw > 940 ? (sw - 920) / 2 : 4;
  int y = sh > win_h + 40 ? (sh - win_h) / 2 : 38;
  if (!window.Open("Aerie Atlas", x, y, 920, win_h, 0)) {
    puts("atlas: cannot open compositor window");
    return 1;
  }

  TopologyGraph* graph = new TopologyGraph();
  if (graph == nullptr) {
    puts("atlas: out of memory");
    return 1;
  }
  CollectTopology(graph);
  kxx::ScopedSlip slip(
      slip_bind("svc://atlas", "@krec cmd:str", K_SLIP_FLAG_PUBLIC));
  int selected = -1;
  unsigned filter_mask = 31;
  bool running = true;
  bool dirty = true;

  while (running && window.Valid()) {
    struct k_event ev;
    int rc = gui_next_event(window.Raw(), &ev, 50);
    if (rc < 0) break;
    if (rc > 0) {
      if (ev.type == KEV_CLOSE) {
        running = false;
      } else if (ev.type == KEV_KEY) {
        if (ev.key == 'q' || ev.key == 27) running = false;
        if (ev.key == 'r') {
          RefreshGraph(&graph);
          dirty = true;
        }
      } else if (ev.type == KEV_RESIZE || ev.type == KEV_THEME) {
        dirty = true;
      } else if (ev.type == KEV_MOUSE_DOWN &&
                 (ev.buttons & K_MOUSE_LEFT) != 0) {
        bool chrome_clicked = false;
        if (Hit(TopRefreshRect(window.w()), ev.x, ev.y)) {
          RefreshGraph(&graph);
          chrome_clicked = true;
        } else {
          for (int i = 0; i < 5; i++) {
            if (Hit(FilterChipRect(window.w(), i), ev.x, ev.y)) {
              filter_mask ^= 1U << i;
              if ((filter_mask & (1U << i)) == 0 && selected >= 0 &&
                  static_cast<unsigned>(graph->node(selected).kind) ==
                      static_cast<unsigned>(i)) {
                selected = -1;
              }
              chrome_clicked = true;
              break;
            }
          }
        }

        if (!chrome_clicked) {
          gui_rc park = BottomButtonRect(window.h(), 0);
          gui_rc end = BottomButtonRect(window.h(), 1);
          gui_rc refresh = BottomButtonRect(window.h(), 2);
          char reason[K_HANGAR_REASON_MAX];
          bool action_clicked = false;
          if (Hit(refresh, ev.x, ev.y)) {
            RefreshGraph(&graph);
            action_clicked = true;
          } else if (Hit(park, ev.x, ev.y) && selected >= 0 &&
                     graph->node(selected).kind == NodeKind::kProc) {
            memset(reason, 0, sizeof(reason));
            hangar_park(graph->node(selected).pid, reason);
            RefreshGraph(&graph);
            action_clicked = true;
          } else if (Hit(end, ev.x, ev.y) && selected >= 0 &&
                     graph->node(selected).kind == NodeKind::kMission) {
            mission_ctl(static_cast<uint32_t>(graph->node(selected).id),
                        K_MISSION_END, 0);
            RefreshGraph(&graph);
            action_clicked = true;
          }
          if (!action_clicked) {
            selected = -1;
            for (int i = 0; i < graph->node_count(); i++) {
              LayoutPoint p =
                  NodeLayout(*graph, i, window.w(), window.h(), filter_mask);
              if (p.visible && Hit(gui_mkrc(p.x, p.y, p.w, p.h), ev.x, ev.y))
                selected = i;
            }
          }
        }
        dirty = true;
      }
    }
    ServiceSlipstream(slip.get(), *graph);
    if (dirty) {
      DrawTopology(&window, *graph, selected, filter_mask);
      dirty = false;
    }
  }
  delete graph;
  return 0;
}

}  // namespace
}  // namespace kestrel::atlas

extern "C" int main(int argc, char* argv[]) {
  bool dump = false;
  bool raw = false;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--dump") == 0) dump = true;
    if (strcmp(argv[i], "-r") == 0) raw = true;
  }
  if (dump) {
    kestrel::atlas::TopologyGraph* graph = new kestrel::atlas::TopologyGraph();
    if (graph == nullptr) return 1;
    kestrel::atlas::CollectTopology(graph);
    int rc = kestrel::atlas::DumpTopology(*graph, raw);
    delete graph;
    return rc;
  }
  return kestrel::atlas::RunGraphical();
}
