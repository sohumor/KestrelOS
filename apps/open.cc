// open: route files, directories, and URLs to the right KestrelOS handler.

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <kestrel.h>
#include <kestrel_cwd.h>

namespace kestrel::open_cmd {
namespace {

bool StartsWith(const char* text, const char* prefix) {
  return strncmp(text, prefix, strlen(prefix)) == 0;
}

bool EndsWith(const char* text, const char* suffix) {
  size_t text_len = strlen(text);
  size_t suffix_len = strlen(suffix);
  return text_len >= suffix_len &&
         strcmp(text + text_len - suffix_len, suffix) == 0;
}

char LowerAscii(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool EndsWithCaseInsensitive(const char* text, const char* suffix) {
  size_t text_len = strlen(text);
  size_t suffix_len = strlen(suffix);
  if (text_len < suffix_len) return false;
  text += text_len - suffix_len;
  for (size_t i = 0; i < suffix_len; i++) {
    if (LowerAscii(text[i]) != LowerAscii(suffix[i])) return false;
  }
  return true;
}

bool IsImagePath(const char* target) {
  return EndsWithCaseInsensitive(target, ".png") ||
         EndsWithCaseInsensitive(target, ".jpg") ||
         EndsWithCaseInsensitive(target, ".jpeg") ||
         EndsWithCaseInsensitive(target, ".gif") ||
         EndsWithCaseInsensitive(target, ".bmp") ||
         EndsWithCaseInsensitive(target, ".ico");
}

bool IsUrl(const char* target) {
  return StartsWith(target, "http://") || StartsWith(target, "https://") ||
         StartsWith(target, "kestrel://") || StartsWith(target, "view-source:");
}

const char* RouteTarget(const char* target) {
  struct k_stat st;
  if (IsUrl(target) || EndsWith(target, ".html") || EndsWith(target, ".htm"))
    return "browser";
  if (EndsWith(target, ".wasm")) return "kwasm";
  if (EndsWith(target, ".js")) return "kjs";
  if (EndsWith(target, ".wav") || EndsWith(target, ".pcm")) return "play";
  if (IsImagePath(target)) return "gview";
  if (EndsWith(target, ".kpx")) return "gpaint";
  if (stat_(target, &st) == 0 && st.is_dir) return "gfiles";
  return "edit";
}

void HandlerPath(const char* handler, char* out, size_t out_size) {
  snprintf(out, out_size, "/bin/%s", handler);
}

int RunRouted(const char* handler, const char* target, const char* cwd) {
  char path[64];
  HandlerPath(handler, path, sizeof(path));

  if (strcmp(handler, "browser") == 0) {
    int service = slip_connect("svc://browser");
    if (service >= 0) {
      long sent = slip_send(service, K_SLIP_TEXT, "open", target,
                            static_cast<uint32_t>(strlen(target)));
      slip_close(service);
      if (sent >= 0) return 0;
    }
  }

  char arg0[64];
  char cwd_arg[256];
  snprintf(arg0, sizeof(arg0), "%s", handler);
  char* argv[6] = {arg0, nullptr, nullptr, nullptr, nullptr, nullptr};
  int argc = 1;

  if (strcmp(handler, "kwasm") == 0) {
    argv[argc++] = const_cast<char*>("run");
  }
  argv[argc++] = const_cast<char*>(target);
  // kwasm treats every argument after the module as an export/name argument
  // and does not yet understand the shell's trailing --cwd convention.
  if (cwd != nullptr && cwd[0] != '\0' && strcmp(handler, "kwasm") != 0) {
    snprintf(cwd_arg, sizeof(cwd_arg), "--cwd=%s", cwd);
    argv[argc++] = cwd_arg;
  }
  argv[argc] = nullptr;

  int pid = spawn(path, argv);
  if (pid < 0) {
    printf("open: cannot launch %s\n", path);
    return 1;
  }
  return 0;
}

int Usage() {
  puts("usage: open [--dry-run] <target>");
  return 1;
}

}  // namespace

int Main(int argc, char** argv) {
  bool dry_run = false;
  const char* target = nullptr;
  const char* cwd = kestrel_startup_cwd();
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--dry-run") == 0) {
      dry_run = true;
    } else if (strncmp(argv[i], "--cwd=", 6) == 0) {
      cwd = argv[i] + 6;
    } else if (argv[i][0] == '\0') {
      continue;
    } else if (target == nullptr) {
      target = argv[i];
    } else {
      return Usage();
    }
  }
  if (target == nullptr) return Usage();

  const char* handler = RouteTarget(target);
  if (dry_run) {
    printf("route: %s %s\n", handler, target);
    return 0;
  }
  return RunRouted(handler, target, cwd);
}

}  // namespace kestrel::open_cmd

extern "C" int main(int argc, char** argv) {
  return kestrel::open_cmd::Main(argc, argv);
}
