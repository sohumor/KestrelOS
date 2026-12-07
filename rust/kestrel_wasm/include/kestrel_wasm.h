#ifndef RUST_KESTREL_WASM_INCLUDE_KESTREL_WASM_H_
#define RUST_KESTREL_WASM_INCLUDE_KESTREL_WASM_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KWASM_VAL_I32 1U
#define KWASM_VAL_I64 2U
#define KWASM_VAL_F32 3U
#define KWASM_VAL_F64 4U

#define KWASM_EXPORT_FUNC 0U
#define KWASM_EXPORT_TABLE 1U
#define KWASM_EXPORT_MEMORY 2U
#define KWASM_EXPORT_GLOBAL 3U

struct KwasmVal {
  uint32_t kind;
  uint32_t pad;
  uint64_t bits;
};

typedef int32_t (*KwasmHostCall)(void* ctx, uint32_t import_idx,
                                 const struct KwasmVal* args, uint32_t argc,
                                 struct KwasmVal* ret_out,
                                 uint32_t* has_ret_out);

struct KwasmModule;
struct KwasmInstance;

int32_t kwasm_validate(const uint8_t* bytes, size_t len);
struct KwasmModule* kwasm_module_parse(const uint8_t* bytes, size_t len,
                                       char* err_buf, size_t err_cap);
void kwasm_module_free(struct KwasmModule* mod);
uint32_t kwasm_module_import_count(const struct KwasmModule* mod);
int32_t kwasm_module_import_info(const struct KwasmModule* mod, uint32_t idx,
                                 char* mod_out, size_t mod_cap, char* name_out,
                                 size_t name_cap, uint32_t* kind_out,
                                 uint32_t* param_count_out,
                                 uint32_t* result_count_out);
uint32_t kwasm_module_export_count(const struct KwasmModule* mod);
int32_t kwasm_module_export_info(const struct KwasmModule* mod, uint32_t idx,
                                 char* name_out, size_t name_cap,
                                 uint32_t* kind_out, uint32_t* index_out);
int32_t kwasm_module_func_sig(const struct KwasmModule* mod, uint32_t func_idx,
                              uint32_t* params_out, uint32_t max_params,
                              uint32_t* param_count_out,
                              uint32_t* result_type_out,
                              uint32_t* has_result_out);
struct KwasmInstance* kwasm_instance_new(const struct KwasmModule* mod,
                                         KwasmHostCall host_cb, void* host_ctx,
                                         uint64_t fuel_limit, char* err_buf,
                                         size_t err_cap);
void kwasm_instance_free(struct KwasmInstance* inst);
int32_t kwasm_instance_call(struct KwasmInstance* inst, uint32_t func_idx,
                            const struct KwasmVal* args, uint32_t argc,
                            struct KwasmVal* ret_out, uint32_t* has_ret_out,
                            uint64_t fuel_limit, char* err_buf,
                            size_t err_cap);
uint8_t* kwasm_instance_memory_data(struct KwasmInstance* inst,
                                    size_t* len_out);
int32_t kwasm_instance_memory_grow(struct KwasmInstance* inst,
                                   uint32_t delta_pages);
int32_t kwasm_instance_global_get(const struct KwasmInstance* inst,
                                  uint32_t global_idx, struct KwasmVal* out);
int32_t kwasm_instance_global_set(struct KwasmInstance* inst,
                                  uint32_t global_idx,
                                  const struct KwasmVal* val);

#ifdef __cplusplus
}
#endif

#endif  // RUST_KESTREL_WASM_INCLUDE_KESTREL_WASM_H_
