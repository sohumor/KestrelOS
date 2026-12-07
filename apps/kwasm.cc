// kwasm: standalone KestrelOS WebAssembly 1.0 runtime.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kestrel.h>
#include <kestrel_wasm.h>
#include <krec.h>
#include <kxx/core.h>

namespace kestrel::kwasm {
namespace {

constexpr size_t kMaxWasmBytes = 2U * 1024U * 1024U;
constexpr uint64_t kDefaultFuel = 2000000ULL;
constexpr int kMaxArgs = 32;
constexpr int kTextCap = 256;

constexpr uint8_t kFibWasm[] = {
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x06, 0x01, 0x60,
  0x01, 0x7f, 0x01, 0x7f, 0x03, 0x02, 0x01, 0x00, 0x07, 0x07, 0x01, 0x03,
  0x66, 0x69, 0x62, 0x00, 0x00, 0x0a, 0x2f, 0x01, 0x2d, 0x01, 0x03, 0x7f,
  0x41, 0x01, 0x21, 0x02, 0x02, 0x40, 0x03, 0x40, 0x20, 0x00, 0x45, 0x0d,
  0x01, 0x20, 0x01, 0x20, 0x02, 0x6a, 0x21, 0x03, 0x20, 0x02, 0x21, 0x01,
  0x20, 0x03, 0x21, 0x02, 0x20, 0x00, 0x41, 0x01, 0x6b, 0x21, 0x00, 0x0c,
  0x00, 0x0b, 0x0b, 0x20, 0x01, 0x0b,
};

constexpr uint8_t kHostWasm[] = {
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x0a, 0x02, 0x60,
  0x02, 0x7f, 0x7f, 0x00, 0x60, 0x00, 0x01, 0x7f, 0x02, 0x11, 0x01, 0x03,
  0x65, 0x6e, 0x76, 0x09, 0x70, 0x72, 0x69, 0x6e, 0x74, 0x5f, 0x73, 0x74,
  0x72, 0x00, 0x00, 0x03, 0x02, 0x01, 0x01, 0x05, 0x03, 0x01, 0x00, 0x01,
  0x07, 0x10, 0x02, 0x03, 0x73, 0x61, 0x79, 0x00, 0x01, 0x06, 0x6d, 0x65,
  0x6d, 0x6f, 0x72, 0x79, 0x02, 0x00, 0x0a, 0x0c, 0x01, 0x0a, 0x00, 0x41,
  0x00, 0x41, 0x0e, 0x10, 0x00, 0x41, 0x00, 0x0b, 0x0b, 0x14, 0x01, 0x00,
  0x41, 0x00, 0x0b, 0x0e, 0x4b, 0x57, 0x41, 0x53, 0x4d, 0x20, 0x48, 0x4f,
  0x53, 0x54, 0x20, 0x4f, 0x4b, 0x0a,
};

constexpr uint8_t kF64Wasm[] = {
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05, 0x01, 0x60,
  0x00, 0x01, 0x7c, 0x03, 0x02, 0x01, 0x00, 0x07, 0x08, 0x01, 0x04, 0x63,
  0x61, 0x6c, 0x63, 0x00, 0x00, 0x0a, 0x22, 0x01, 0x20, 0x00, 0x44, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x44, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x40, 0xa2, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x14, 0x40, 0xa0, 0x9f, 0x0b,
};

constexpr uint8_t kSpinWasm[] = {
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60,
  0x00, 0x00, 0x03, 0x02, 0x01, 0x00, 0x07, 0x08, 0x01, 0x04, 0x73, 0x70,
  0x69, 0x6e, 0x00, 0x00, 0x0a, 0x09, 0x01, 0x07, 0x00, 0x03, 0x40, 0x0c,
  0x00, 0x0b, 0x0b,
};

struct HostContext {
  KwasmModule* module;
  KwasmInstance* instance;
};

struct ModuleOwner {
  KwasmModule* module;

  explicit ModuleOwner(KwasmModule* module) : module(module) {}
  ModuleOwner(const ModuleOwner&) = delete;
  ModuleOwner& operator=(const ModuleOwner&) = delete;
  ~ModuleOwner() {
    if (module != nullptr) kwasm_module_free(module);
  }
};

struct InstanceOwner {
  KwasmInstance* instance;

  explicit InstanceOwner(KwasmInstance* instance) : instance(instance) {}
  InstanceOwner(const InstanceOwner&) = delete;
  InstanceOwner& operator=(const InstanceOwner&) = delete;
  ~InstanceOwner() {
    if (instance != nullptr) kwasm_instance_free(instance);
  }
};

const char* KindName(uint32_t kind) {
  switch (kind) {
    case KWASM_EXPORT_FUNC:
      return "func";
    case KWASM_EXPORT_TABLE:
      return "table";
    case KWASM_EXPORT_MEMORY:
      return "memory";
    case KWASM_EXPORT_GLOBAL:
      return "global";
    default:
      return "unknown";
  }
}

void PrintValue(const KwasmVal& value) {
  switch (value.kind) {
    case KWASM_VAL_I32:
      printf("%d\n", static_cast<int32_t>(static_cast<uint32_t>(value.bits)));
      break;
    case KWASM_VAL_I64:
      printf("%lld\n", static_cast<long long>(value.bits));
      break;
    case KWASM_VAL_F32: {
      uint32_t bits = static_cast<uint32_t>(value.bits);
      float f = 0.0F;
      memcpy(&f, &bits, sizeof(f));
      printf("%g\n", static_cast<double>(f));
      break;
    }
    case KWASM_VAL_F64: {
      double d = 0.0;
      memcpy(&d, &value.bits, sizeof(d));
      printf("%g\n", d);
      break;
    }
    default:
      printf("<invalid>\n");
      break;
  }
}

uint8_t* LoadFile(const char* path, size_t* len_out) {
  kxx::ScopedFd fd(open(path, 0));
  if (!fd) return nullptr;
  uint8_t* data = static_cast<uint8_t*>(malloc(kMaxWasmBytes + 1));
  if (data == nullptr) return nullptr;
  size_t total = 0;
  while (total < kMaxWasmBytes) {
    long n = read(fd.get(), data + total, kMaxWasmBytes - total);
    if (n <= 0) break;
    total += static_cast<size_t>(n);
  }
  *len_out = total;
  return data;
}

int32_t HostCall(void* user, uint32_t import_idx, const KwasmVal* args,
                 uint32_t argc, KwasmVal* ret_out, uint32_t* has_ret_out) {
  HostContext* host = static_cast<HostContext*>(user);
  char module_name[kTextCap];
  char field_name[kTextCap];
  uint32_t kind = 0;
  uint32_t params = 0;
  uint32_t results = 0;
  *has_ret_out = 0;

  if (host == nullptr || host->module == nullptr ||
      kwasm_module_import_info(host->module, import_idx, module_name,
                               sizeof(module_name), field_name,
                               sizeof(field_name), &kind, &params,
                               &results) != 0) {
    return -1;
  }
  if (strcmp(module_name, "env") != 0) return -1;
  if (strcmp(field_name, "print_i32") == 0) {
    if (argc < 1 || args[0].kind != KWASM_VAL_I32) return -1;
    printf("%d\n", static_cast<int32_t>(static_cast<uint32_t>(args[0].bits)));
    return 0;
  }
  if (strcmp(field_name, "print_str") == 0) {
    size_t memory_len = 0;
    uint8_t* memory = host->instance == nullptr
                          ? nullptr
                          : kwasm_instance_memory_data(host->instance,
                                                       &memory_len);
    if (argc < 2 || memory == nullptr || args[0].kind != KWASM_VAL_I32 ||
        args[1].kind != KWASM_VAL_I32) {
      return -1;
    }
    uint64_t ptr = args[0].bits;
    uint64_t len = args[1].bits;
    if (ptr > memory_len || len > memory_len - ptr) return -1;
    size_t written = 0;
    while (written < len) {
      long n = write(1, memory + ptr + written,
                     static_cast<size_t>(len) - written);
      if (n <= 0) return -1;
      written += static_cast<size_t>(n);
    }
    return 0;
  }
  if (strcmp(field_name, "uptime_ms") == 0) {
    if (ret_out == nullptr) return -1;
    ret_out->kind = KWASM_VAL_I32;
    ret_out->pad = 0;
    ret_out->bits = static_cast<uint32_t>(uptime_ms());
    *has_ret_out = 1;
    return 0;
  }
  return -1;
}

int Inspect(const char* path, bool records) {
  size_t len = 0;
  uint8_t* bytes = LoadFile(path, &len);
  if (bytes == nullptr) {
    printf("kwasm: cannot read %s\n", path);
    return 1;
  }
  char err[kTextCap] = {0};
  KwasmModule* raw = kwasm_module_parse(bytes, len, err, sizeof(err));
  free(bytes);
  if (raw == nullptr) {
    printf("kwasm: %s\n", err[0] != 0 ? err : "invalid module");
    return 1;
  }
  ModuleOwner module(raw);
  static const krec_col kInspectCols[] = {
    {"section", KREC_STR},
    {"index", KREC_INT},
    {"kind", KREC_STR},
    {"name", KREC_STR},
    {"detail", KREC_STR},
  };
  if (records && krec_begin(1, kInspectCols, 5) < 0) return 1;
  uint32_t imports = kwasm_module_import_count(module.module);
  for (uint32_t i = 0; i < imports; i++) {
    char mod_name[kTextCap];
    char field_name[kTextCap];
    uint32_t kind = 0;
    uint32_t params = 0;
    uint32_t results = 0;
    if (kwasm_module_import_info(module.module, i, mod_name, sizeof(mod_name),
                                 field_name, sizeof(field_name), &kind,
                                 &params, &results) != 0) {
      continue;
    }
    if (records) {
      char index_text[16];
      char name[2 * kTextCap];
      char detail[64];
      snprintf(index_text, sizeof(index_text), "%u", i);
      snprintf(name, sizeof(name), "%s.%s", mod_name, field_name);
      snprintf(detail, sizeof(detail), "params=%u results=%u", params,
               results);
      krec_row(1, 5, "import", index_text, KindName(kind), name, detail);
    } else {
      printf("import %u: %s.%s %s params=%u results=%u\n", i, mod_name,
             field_name, KindName(kind), params, results);
    }
  }
  uint32_t exports = kwasm_module_export_count(module.module);
  for (uint32_t i = 0; i < exports; i++) {
    char name[kTextCap];
    uint32_t kind = 0;
    uint32_t index = 0;
    if (kwasm_module_export_info(module.module, i, name, sizeof(name), &kind,
                                 &index) != 0) {
      continue;
    }
    if (records) {
      char index_text[16];
      char detail[32];
      snprintf(index_text, sizeof(index_text), "%u", i);
      snprintf(detail, sizeof(detail), "index=%u", index);
      krec_row(1, 5, "export", index_text, KindName(kind), name, detail);
    } else {
      printf("export %u: %s %s index=%u\n", i, KindName(kind), name, index);
    }
  }
  return 0;
}

int FindExport(KwasmModule* module, const char* wanted, uint32_t* index_out) {
  uint32_t count = kwasm_module_export_count(module);
  for (uint32_t i = 0; i < count; i++) {
    char name[kTextCap];
    uint32_t kind = 0;
    uint32_t index = 0;
    if (kwasm_module_export_info(module, i, name, sizeof(name), &kind,
                                 &index) == 0 &&
        kind == KWASM_EXPORT_FUNC && strcmp(name, wanted) == 0) {
      *index_out = index;
      return 0;
    }
  }
  return -1;
}

int CallExport(KwasmModule* module, KwasmInstance* instance,
               const char* export_name, int argc, char** argv,
               bool print_result) {
  uint32_t func = 0;
  if (FindExport(module, export_name, &func) != 0) {
    printf("kwasm: exported function not found: %s\n", export_name);
    return 1;
  }
  uint32_t types[kMaxArgs];
  uint32_t param_count = 0;
  uint32_t result_type = 0;
  uint32_t has_result = 0;
  if (kwasm_module_func_sig(module, func, types, kMaxArgs, &param_count,
                            &result_type, &has_result) != 0) {
    printf("kwasm: invalid exported function\n");
    return 1;
  }
  if (param_count > static_cast<uint32_t>(argc)) {
    printf("kwasm: export needs %u i32 arguments\n", param_count);
    return 1;
  }
  KwasmVal args[kMaxArgs];
  memset(args, 0, sizeof(args));
  for (uint32_t i = 0; i < param_count; i++) {
    if (types[i] != KWASM_VAL_I32) {
      printf("kwasm: command-line arguments support i32 only\n");
      return 1;
    }
    args[i].kind = KWASM_VAL_I32;
    args[i].bits = static_cast<uint32_t>(atoi(argv[i]));
  }
  KwasmVal result;
  uint32_t has_ret = 0;
  char err[kTextCap] = {0};
  memset(&result, 0, sizeof(result));
  if (kwasm_instance_call(instance, func, args, param_count, &result,
                          &has_ret, kDefaultFuel, err, sizeof(err)) != 0) {
    printf("kwasm: %s\n", err[0] != 0 ? err : "execution trapped");
    return 1;
  }
  if (print_result && has_result != 0 && has_ret != 0) PrintValue(result);
  return 0;
}

struct Runtime {
  KwasmModule* module = nullptr;
  KwasmInstance* instance = nullptr;
  HostContext host = {nullptr, nullptr};

  Runtime() = default;
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;
  ~Runtime() {
    if (instance != nullptr) kwasm_instance_free(instance);
    if (module != nullptr) kwasm_module_free(module);
  }

  bool Load(const uint8_t* bytes, size_t len, uint64_t fuel, char* err,
            size_t err_cap) {
    module = kwasm_module_parse(bytes, len, err, err_cap);
    if (module == nullptr) return false;
    host.module = module;
    host.instance = nullptr;
    instance = kwasm_instance_new(module, HostCall, &host, fuel, err, err_cap);
    if (instance == nullptr) return false;
    host.instance = instance;
    return true;
  }
};

int RunBytes(const uint8_t* bytes, size_t len, const char* export_name,
             int argc, char** argv, bool print_result) {
  char err[kTextCap] = {0};
  Runtime runtime;
  if (!runtime.Load(bytes, len, kDefaultFuel, err, sizeof(err))) {
    printf("kwasm: %s\n", err[0] != 0 ? err : "invalid module");
    return 1;
  }
  return CallExport(runtime.module, runtime.instance, export_name, argc, argv,
                    print_result);
}

int RunFile(const char* path, const char* export_name, int argc,
            char** argv) {
  size_t len = 0;
  uint8_t* bytes = LoadFile(path, &len);
  if (bytes == nullptr) {
    printf("kwasm: cannot read %s\n", path);
    return 1;
  }
  int rc = 1;
  if (export_name != nullptr) {
    rc = RunBytes(bytes, len, export_name, argc, argv, true);
  } else {
    char err[kTextCap] = {0};
    Runtime runtime;
    if (!runtime.Load(bytes, len, kDefaultFuel, err, sizeof(err))) {
      printf("kwasm: %s\n", err[0] != 0 ? err : "invalid module");
    } else {
      uint32_t index = 0;
      const char* name = nullptr;
      if (FindExport(runtime.module, "_start", &index) == 0) {
        name = "_start";
      } else if (FindExport(runtime.module, "main", &index) == 0) {
        name = "main";
      }
      if (name == nullptr) {
        printf("kwasm: no _start or main export\n");
      } else {
        rc = CallExport(runtime.module, runtime.instance, name, argc, argv,
                        true);
      }
    }
  }
  free(bytes);
  return rc;
}

int Selftest() {
  char err[kTextCap] = {0};

  Runtime fib;
  if (!fib.Load(kFibWasm, sizeof(kFibWasm), kDefaultFuel, err, sizeof(err)))
    return 1;
  uint32_t fib_index = 0;
  if (FindExport(fib.module, "fib", &fib_index) != 0) return 1;
  KwasmVal fib_arg;
  KwasmVal fib_out;
  uint32_t fib_has_ret = 0;
  memset(&fib_arg, 0, sizeof(fib_arg));
  memset(&fib_out, 0, sizeof(fib_out));
  fib_arg.kind = KWASM_VAL_I32;
  fib_arg.bits = 10;
  if (kwasm_instance_call(fib.instance, fib_index, &fib_arg, 1, &fib_out,
                          &fib_has_ret, kDefaultFuel, err, sizeof(err)) != 0 ||
      fib_has_ret == 0 || fib_out.bits != 55) {
    printf("kwasm selftest: fib failed\n");
    return 1;
  }

  Runtime host;
  if (!host.Load(kHostWasm, sizeof(kHostWasm), kDefaultFuel, err,
                 sizeof(err))) {
    return 1;
  }
  if (CallExport(host.module, host.instance, "say", 0, nullptr, false) != 0)
    return 1;

  Runtime f64test;
  if (!f64test.Load(kF64Wasm, sizeof(kF64Wasm), kDefaultFuel, err,
                    sizeof(err))) {
    return 1;
  }
  uint32_t calc_index = 0;
  if (FindExport(f64test.module, "calc", &calc_index) != 0) return 1;
  KwasmVal calc_out;
  uint32_t calc_has_ret = 0;
  memset(&calc_out, 0, sizeof(calc_out));
  if (kwasm_instance_call(f64test.instance, calc_index, nullptr, 0, &calc_out,
                          &calc_has_ret, kDefaultFuel, err,
                          sizeof(err)) != 0) {
    return 1;
  }
  double calc_value = 0.0;
  memcpy(&calc_value, &calc_out.bits, sizeof(calc_value));
  if (calc_has_ret == 0 || calc_value != 3.0) {
    printf("kwasm selftest: f64 failed\n");
    return 1;
  }

  Runtime spin;
  if (!spin.Load(kSpinWasm, sizeof(kSpinWasm), 128, err, sizeof(err)))
    return 1;
  uint32_t spin_index = 0;
  if (FindExport(spin.module, "spin", &spin_index) != 0) return 1;
  KwasmVal spin_out;
  uint32_t spin_has_ret = 0;
  memset(&spin_out, 0, sizeof(spin_out));
  err[0] = 0;
  if (kwasm_instance_call(spin.instance, spin_index, nullptr, 0, &spin_out,
                          &spin_has_ret, 128, err, sizeof(err)) == 0 ||
      strstr(err, "fuel") == nullptr) {
    printf("kwasm selftest: fuel trap failed\n");
    return 1;
  }

  printf("KWASM SELFTEST OK\n");
  return 0;
}

void Usage() {
  printf("usage:\n"
         "  kwasm inspect [-r] <file.wasm>\n"
         "  kwasm run <file.wasm> [export_name] [i32_args...]\n"
         "  kwasm selftest\n");
}

int Main(int argc, char** argv) {
  if (argc < 2) {
    Usage();
    return 1;
  }
  if (strcmp(argv[1], "selftest") == 0) return Selftest();
  if (strcmp(argv[1], "inspect") == 0) {
    bool records = false;
    int argi = 2;
    if (argi < argc && strcmp(argv[argi], "-r") == 0) {
      records = true;
      argi++;
    }
    if (argi >= argc) {
      Usage();
      return 1;
    }
    return Inspect(argv[argi], records);
  }
  if (strcmp(argv[1], "run") == 0) {
    if (argc < 3) {
      Usage();
      return 1;
    }
    const char* export_name = argc >= 4 ? argv[3] : nullptr;
    int arg_count = argc >= 4 ? argc - 4 : 0;
    if (arg_count > kMaxArgs) arg_count = kMaxArgs;
    return RunFile(argv[2], export_name, arg_count, argv + 4);
  }
  Usage();
  return 1;
}

}  // namespace
}  // namespace kestrel::kwasm

extern "C" int main(int argc, char** argv) {
  return kestrel::kwasm::Main(argc, argv);
}
