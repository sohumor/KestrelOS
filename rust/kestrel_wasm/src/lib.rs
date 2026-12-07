//! Kestrel WebAssembly 1.0 core engine and C ABI.

#![cfg_attr(kestrel_nostd, no_std)]
#![forbid(unsafe_op_in_unsafe_fn)]

extern crate alloc;

pub mod float;
pub mod parser;
pub mod types;
pub mod vm;

use alloc::boxed::Box;
use alloc::vec::Vec;
use core::ffi::c_void;
use core::ptr;
use types::{ImportDesc, KwasmHostCall, KwasmVal, Module, Val};
use vm::Instance;

#[cfg(kestrel_nostd)]
struct KestrelAllocator;

#[cfg(kestrel_nostd)]
extern "C" {
    fn malloc(size: usize) -> *mut u8;
    fn free(ptr: *mut u8);
}

#[cfg(kestrel_nostd)]
unsafe impl core::alloc::GlobalAlloc for KestrelAllocator {
    unsafe fn alloc(&self, layout: core::alloc::Layout) -> *mut u8 {
        if layout.align() <= 16 {
            // SAFETY: `malloc` is supplied by the Kestrel libc linker contract.
            return unsafe { malloc(layout.size()) };
        }
        let total = layout
            .size()
            .saturating_add(layout.align())
            .saturating_add(core::mem::size_of::<usize>());
        // SAFETY: `malloc` is supplied by the Kestrel libc linker contract.
        let raw = unsafe { malloc(total) };
        if raw.is_null() {
            return ptr::null_mut();
        }
        let aligned = ((raw as usize) + core::mem::size_of::<usize>() + layout.align() - 1)
            & !(layout.align() - 1);
        // SAFETY: the allocation is large enough for the metadata word and the
        // aligned user allocation computed above.
        unsafe {
            ((aligned - core::mem::size_of::<usize>()) as *mut usize).write(raw as usize);
        }
        aligned as *mut u8
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: core::alloc::Layout) {
        if layout.align() <= 16 {
            // SAFETY: `ptr` came from the matching allocation path above.
            unsafe { free(ptr) };
            return;
        }
        // SAFETY: the over-aligned allocation stores its original malloc
        // pointer immediately before the aligned user pointer.
        let raw = unsafe { ((ptr as usize - core::mem::size_of::<usize>()) as *const usize).read() }
            as *mut u8;
        // SAFETY: `raw` is the exact pointer returned by malloc.
        unsafe { free(raw) };
    }
}

#[cfg(kestrel_nostd)]
#[global_allocator]
static ALLOCATOR: KestrelAllocator = KestrelAllocator;

#[cfg(kestrel_nostd)]
extern "C" {
    fn kestrel_wasm_abort() -> !;
}

#[cfg(kestrel_nostd)]
#[panic_handler]
fn panic(_info: &core::panic::PanicInfo<'_>) -> ! {
    // SAFETY: the embedder supplies this non-returning abort hook.
    unsafe { kestrel_wasm_abort() }
}

fn copy_error(err_buf: *mut i8, err_cap: usize, msg: &str) {
    if err_buf.is_null() || err_cap == 0 {
        return;
    }
    let bytes = msg.as_bytes();
    let n = bytes.len().min(err_cap - 1);
    // SAFETY: the C ABI caller guarantees `err_buf` is writable for `err_cap`
    // bytes; writes are bounded and NUL-terminated.
    unsafe {
        ptr::copy_nonoverlapping(bytes.as_ptr(), err_buf as *mut u8, n);
        *((err_buf as *mut u8).add(n)) = 0;
    }
}

fn copy_cstr(out: *mut i8, cap: usize, text: &str) -> bool {
    if out.is_null() || cap == 0 {
        return false;
    }
    let bytes = text.as_bytes();
    if bytes.len() + 1 > cap {
        // SAFETY: caller guarantees one writable byte at `out` when cap > 0.
        unsafe { *out = 0 };
        return false;
    }
    // SAFETY: caller guarantees `cap` writable bytes and the copy fits.
    unsafe {
        ptr::copy_nonoverlapping(bytes.as_ptr(), out as *mut u8, bytes.len());
        *((out as *mut u8).add(bytes.len())) = 0;
    }
    true
}

fn module_func_type(module: &Module, func_idx: u32) -> Option<types::FuncType> {
    let mut n = 0u32;
    for import in &module.imports {
        if let ImportDesc::Func(ty) = import.desc {
            if n == func_idx {
                return module.types.get(ty as usize).cloned();
            }
            n += 1;
        }
    }
    let local = func_idx.checked_sub(n)? as usize;
    let func = module.funcs.get(local)?;
    module.types.get(func.type_idx as usize).cloned()
}

/// Validates a binary module.
///
/// # Safety
/// `bytes` must point to `len` readable bytes, or be null when `len` is zero.
#[no_mangle]
pub unsafe extern "C" fn kwasm_validate(bytes: *const u8, len: usize) -> i32 {
    if bytes.is_null() && len != 0 {
        return 0;
    }
    let data = if len == 0 {
        &[]
    } else {
        // SAFETY: the caller guarantees the byte slice is readable for `len` bytes.
        unsafe { core::slice::from_raw_parts(bytes, len) }
    };
    i32::from(parser::parse_module(data).is_ok())
}

/// Parses a binary module and returns an opaque module pointer.
///
/// # Safety
/// `bytes` must be readable for `len` bytes. `err_buf`, when non-null, must be
/// writable for `err_cap` bytes. The returned pointer must be freed with
/// `kwasm_module_free`.
#[no_mangle]
pub unsafe extern "C" fn kwasm_module_parse(
    bytes: *const u8,
    len: usize,
    err_buf: *mut i8,
    err_cap: usize,
) -> *mut Module {
    if bytes.is_null() && len != 0 {
        copy_error(err_buf, err_cap, "null module bytes");
        return ptr::null_mut();
    }
    let data = if len == 0 {
        &[]
    } else {
        // SAFETY: caller guarantees the byte range is readable.
        unsafe { core::slice::from_raw_parts(bytes, len) }
    };
    match parser::parse_module(data) {
        Ok(module) => Box::into_raw(Box::new(module)),
        Err(e) => {
            copy_error(err_buf, err_cap, &e.0);
            ptr::null_mut()
        }
    }
}

/// Frees a module.
///
/// # Safety
/// `mod_` must be null or a pointer returned by `kwasm_module_parse` that has
/// not already been freed.
#[no_mangle]
pub unsafe extern "C" fn kwasm_module_free(mod_: *mut Module) {
    if mod_.is_null() {
        return;
    }
    // SAFETY: caller guarantees exclusive ownership of this module pointer.
    unsafe { drop(Box::from_raw(mod_)) };
}

/// Returns the number of imports.
///
/// # Safety
/// `mod_` must be null or a valid module pointer.
#[no_mangle]
pub unsafe extern "C" fn kwasm_module_import_count(mod_: *const Module) -> u32 {
    if mod_.is_null() {
        return 0;
    }
    // SAFETY: caller guarantees a valid module pointer.
    unsafe { &*mod_ }.imports.len() as u32
}

/// Reads one import descriptor.
///
/// # Safety
/// All non-null output pointers must be writable for their stated capacities;
/// `mod_` must be a valid module pointer.
#[no_mangle]
pub unsafe extern "C" fn kwasm_module_import_info(
    mod_: *const Module,
    idx: u32,
    mod_out: *mut i8,
    mod_cap: usize,
    name_out: *mut i8,
    name_cap: usize,
    kind_out: *mut u32,
    param_count_out: *mut u32,
    result_count_out: *mut u32,
) -> i32 {
    if mod_.is_null() {
        return -1;
    }
    // SAFETY: caller guarantees a valid module pointer.
    let module = unsafe { &*mod_ };
    let Some(import) = module.imports.get(idx as usize) else {
        return -1;
    };
    if !copy_cstr(mod_out, mod_cap, &import.module) || !copy_cstr(name_out, name_cap, &import.name)
    {
        return -1;
    }
    if !kind_out.is_null() {
        // SAFETY: caller guarantees a writable u32.
        unsafe { *kind_out = import.desc.kind() };
    }
    let (params, results) = match import.desc {
        ImportDesc::Func(ty) => module.types.get(ty as usize).map_or((0, 0), |t| {
            (t.params.len() as u32, u32::from(t.result.is_some()))
        }),
        _ => (0, 0),
    };
    if !param_count_out.is_null() {
        // SAFETY: caller guarantees a writable u32.
        unsafe { *param_count_out = params };
    }
    if !result_count_out.is_null() {
        // SAFETY: caller guarantees a writable u32.
        unsafe { *result_count_out = results };
    }
    0
}

/// Returns the number of exports.
///
/// # Safety
/// `mod_` must be null or a valid module pointer.
#[no_mangle]
pub unsafe extern "C" fn kwasm_module_export_count(mod_: *const Module) -> u32 {
    if mod_.is_null() {
        return 0;
    }
    // SAFETY: caller guarantees a valid module pointer.
    unsafe { &*mod_ }.exports.len() as u32
}

/// Reads one export descriptor.
///
/// # Safety
/// All non-null output pointers must be writable; `mod_` must be valid.
#[no_mangle]
pub unsafe extern "C" fn kwasm_module_export_info(
    mod_: *const Module,
    idx: u32,
    name_out: *mut i8,
    name_cap: usize,
    kind_out: *mut u32,
    index_out: *mut u32,
) -> i32 {
    if mod_.is_null() {
        return -1;
    }
    // SAFETY: caller guarantees a valid module pointer.
    let module = unsafe { &*mod_ };
    let Some(export) = module.exports.get(idx as usize) else {
        return -1;
    };
    if !copy_cstr(name_out, name_cap, &export.name) {
        return -1;
    }
    if !kind_out.is_null() {
        // SAFETY: caller guarantees a writable u32.
        unsafe { *kind_out = export.kind.abi() };
    }
    if !index_out.is_null() {
        // SAFETY: caller guarantees a writable u32.
        unsafe { *index_out = export.index };
    }
    0
}

/// Reads a function signature in the module function index space.
///
/// # Safety
/// All non-null output pointers must be writable; `mod_` must be valid.
#[no_mangle]
pub unsafe extern "C" fn kwasm_module_func_sig(
    mod_: *const Module,
    func_idx: u32,
    params_out: *mut u32,
    max_params: u32,
    param_count_out: *mut u32,
    result_type_out: *mut u32,
    has_result_out: *mut u32,
) -> i32 {
    if mod_.is_null() {
        return -1;
    }
    // SAFETY: caller guarantees a valid module pointer.
    let module = unsafe { &*mod_ };
    let Some(ty) = module_func_type(module, func_idx) else {
        return -1;
    };
    if !params_out.is_null() && max_params as usize >= ty.params.len() {
        for (i, param) in ty.params.iter().enumerate() {
            // SAFETY: caller guarantees capacity for max_params entries and
            // max_params covers the parameter count.
            unsafe { *params_out.add(i) = param.abi() };
        }
    }
    if !param_count_out.is_null() {
        // SAFETY: caller guarantees a writable u32.
        unsafe { *param_count_out = ty.params.len() as u32 };
    }
    if !result_type_out.is_null() {
        // SAFETY: caller guarantees a writable u32.
        unsafe { *result_type_out = ty.result.map_or(0, |t| t.abi()) };
    }
    if !has_result_out.is_null() {
        // SAFETY: caller guarantees a writable u32.
        unsafe { *has_result_out = u32::from(ty.result.is_some()) };
    }
    0
}

/// Creates a module instance. The module is cloned internally, so module and
/// instance destruction order is unrestricted.
///
/// # Safety
/// `mod_` must be a valid module pointer. `host_cb` and `host_ctx` must form a
/// valid callback pair for every imported function. `err_buf` must obey the
/// usual error-buffer contract.
#[no_mangle]
pub unsafe extern "C" fn kwasm_instance_new(
    mod_: *const Module,
    host_cb: Option<KwasmHostCall>,
    host_ctx: *mut c_void,
    fuel_limit: u64,
    err_buf: *mut i8,
    err_cap: usize,
) -> *mut Instance {
    if mod_.is_null() {
        copy_error(err_buf, err_cap, "null module");
        return ptr::null_mut();
    }
    // SAFETY: caller guarantees a valid module pointer.
    let module = unsafe { &*mod_ };
    match Instance::new(module, host_cb, host_ctx, fuel_limit) {
        Ok(instance) => Box::into_raw(Box::new(instance)),
        Err(e) => {
            copy_error(err_buf, err_cap, &e.0);
            ptr::null_mut()
        }
    }
}

/// Frees an instance.
///
/// # Safety
/// `inst` must be null or an unfreed pointer returned by `kwasm_instance_new`.
#[no_mangle]
pub unsafe extern "C" fn kwasm_instance_free(inst: *mut Instance) {
    if inst.is_null() {
        return;
    }
    // SAFETY: caller guarantees exclusive ownership of this instance pointer.
    unsafe { drop(Box::from_raw(inst)) };
}

/// Calls a function in an instance.
///
/// # Safety
/// `inst` must be valid, `args` must describe `argc` readable entries, and
/// output/error pointers must be writable when non-null.
#[no_mangle]
pub unsafe extern "C" fn kwasm_instance_call(
    inst: *mut Instance,
    func_idx: u32,
    args: *const KwasmVal,
    argc: u32,
    ret_out: *mut KwasmVal,
    has_ret_out: *mut u32,
    fuel_limit: u64,
    err_buf: *mut i8,
    err_cap: usize,
) -> i32 {
    if inst.is_null() {
        copy_error(err_buf, err_cap, "null instance");
        return -1;
    }
    if args.is_null() && argc != 0 {
        copy_error(err_buf, err_cap, "null arguments");
        return -1;
    }
    let abi_args = if argc == 0 {
        &[]
    } else {
        // SAFETY: caller guarantees the argument array is readable.
        unsafe { core::slice::from_raw_parts(args, argc as usize) }
    };
    let mut values = Vec::new();
    for arg in abi_args.iter().copied() {
        let Some(v) = Val::from_abi(arg) else {
            copy_error(err_buf, err_cap, "invalid argument type");
            return -1;
        };
        values.push(v);
    }
    // SAFETY: caller guarantees a valid instance pointer.
    let instance = unsafe { &mut *inst };
    match instance.execute(func_idx, &values, fuel_limit) {
        Ok(result) => {
            if !has_ret_out.is_null() {
                // SAFETY: caller guarantees a writable u32.
                unsafe { *has_ret_out = u32::from(result.is_some()) };
            }
            if let Some(v) = result {
                if ret_out.is_null() {
                    copy_error(err_buf, err_cap, "missing result output");
                    return -1;
                }
                // SAFETY: caller guarantees a writable KwasmVal.
                unsafe { *ret_out = v.to_abi() };
            }
            0
        }
        Err(e) => {
            copy_error(err_buf, err_cap, &e.0);
            -1
        }
    }
}

/// Returns the instance linear memory pointer and length.
///
/// # Safety
/// `inst` must be valid. The returned pointer is invalidated by memory growth
/// or instance destruction.
#[no_mangle]
pub unsafe extern "C" fn kwasm_instance_memory_data(
    inst: *mut Instance,
    len_out: *mut usize,
) -> *mut u8 {
    if inst.is_null() {
        return ptr::null_mut();
    }
    // SAFETY: caller guarantees a valid instance pointer.
    let instance = unsafe { &mut *inst };
    if !len_out.is_null() {
        // SAFETY: caller guarantees a writable usize.
        unsafe { *len_out = instance.memory.len() };
    }
    instance.memory.as_mut_ptr()
}

/// Grows instance memory, returning the previous page count or -1.
///
/// # Safety
/// `inst` must be valid.
#[no_mangle]
pub unsafe extern "C" fn kwasm_instance_memory_grow(inst: *mut Instance, delta_pages: u32) -> i32 {
    if inst.is_null() {
        return -1;
    }
    // SAFETY: caller guarantees a valid instance pointer.
    unsafe { &mut *inst }.grow_memory(delta_pages)
}

/// Reads a global.
///
/// # Safety
/// `inst` must be valid and `out` must be writable.
#[no_mangle]
pub unsafe extern "C" fn kwasm_instance_global_get(
    inst: *const Instance,
    global_idx: u32,
    out: *mut KwasmVal,
) -> i32 {
    if inst.is_null() || out.is_null() {
        return -1;
    }
    // SAFETY: caller guarantees a valid instance pointer.
    let instance = unsafe { &*inst };
    let Some(global) = instance.globals.get(global_idx as usize) else {
        return -1;
    };
    // SAFETY: caller guarantees a writable KwasmVal.
    unsafe { *out = global.value.to_abi() };
    0
}

/// Writes a mutable global.
///
/// # Safety
/// `inst` and `val` must be valid readable pointers.
#[no_mangle]
pub unsafe extern "C" fn kwasm_instance_global_set(
    inst: *mut Instance,
    global_idx: u32,
    val: *const KwasmVal,
) -> i32 {
    if inst.is_null() || val.is_null() {
        return -1;
    }
    // SAFETY: caller guarantees a readable KwasmVal.
    let Some(v) = Val::from_abi(unsafe { *val }) else {
        return -1;
    };
    // SAFETY: caller guarantees a valid instance pointer.
    let instance = unsafe { &mut *inst };
    let Some(global) = instance.globals.get_mut(global_idx as usize) else {
        return -1;
    };
    if !global.mutable || global.value.ty() != v.ty() {
        return -1;
    }
    global.value = v;
    0
}

#[cfg(test)]
mod tests {
    use super::*;
    use alloc::vec;
    use alloc::vec::Vec;

    fn u(v: u32) -> Vec<u8> {
        let mut x = v;
        let mut out = Vec::new();
        loop {
            let mut b = (x & 0x7f) as u8;
            x >>= 7;
            if x != 0 {
                b |= 0x80;
            }
            out.push(b);
            if x == 0 {
                return out;
            }
        }
    }

    fn i(mut value: i32) -> Vec<u8> {
        let mut out = Vec::new();
        loop {
            let b = (value & 0x7f) as u8;
            value >>= 7;
            let done = (value == 0 && b & 0x40 == 0) || (value == -1 && b & 0x40 != 0);
            out.push(if done { b } else { b | 0x80 });
            if done {
                return out;
            }
        }
    }

    fn sec(id: u8, payload: Vec<u8>) -> Vec<u8> {
        let mut out = vec![id];
        out.extend(u(payload.len() as u32));
        out.extend(payload);
        out
    }

    fn name(s: &str) -> Vec<u8> {
        let mut out = u(s.len() as u32);
        out.extend(s.as_bytes());
        out
    }

    fn type_sec(types: &[(&[u8], Option<u8>)]) -> Vec<u8> {
        let mut p = u(types.len() as u32);
        for (params, result) in types {
            p.push(0x60);
            p.extend(u(params.len() as u32));
            p.extend(*params);
            if let Some(r) = result {
                p.extend([1, *r]);
            } else {
                p.push(0);
            }
        }
        sec(1, p)
    }

    fn func_sec(types: &[u32]) -> Vec<u8> {
        let mut p = u(types.len() as u32);
        for t in types {
            p.extend(u(*t));
        }
        sec(3, p)
    }

    fn export_sec(exports: &[(&str, u8, u32)]) -> Vec<u8> {
        let mut p = u(exports.len() as u32);
        for (n, k, x) in exports {
            p.extend(name(n));
            p.push(*k);
            p.extend(u(*x));
        }
        sec(7, p)
    }

    fn code_sec(bodies: &[Vec<u8>]) -> Vec<u8> {
        let mut p = u(bodies.len() as u32);
        for body in bodies {
            p.extend(u(body.len() as u32));
            p.extend(body);
        }
        sec(10, p)
    }

    fn body(locals: &[(u32, u8)], mut ops: Vec<u8>) -> Vec<u8> {
        let mut out = u(locals.len() as u32);
        for (count, ty) in locals {
            out.extend(u(*count));
            out.push(*ty);
        }
        out.append(&mut ops);
        out.push(0x0b);
        out
    }

    fn module(parts: &[Vec<u8>]) -> Vec<u8> {
        let mut out = b"\0asm\x01\0\0\0".to_vec();
        for part in parts {
            out.extend(part);
        }
        out
    }

    fn instantiate(bytes: &[u8]) -> Instance {
        let module = parser::parse_module(bytes).unwrap();
        Instance::new(&module, None, core::ptr::null_mut(), 1_000_000).unwrap()
    }

    fn invoke(inst: &mut Instance, func: u32, args: &[Val]) -> Option<Val> {
        inst.execute(func, args, 1_000_000).unwrap()
    }

    fn memory_sec(min: u32, max: Option<u32>) -> Vec<u8> {
        let p = if let Some(max) = max {
            let mut x = vec![1, 1];
            x.extend(u(min));
            x.extend(u(max));
            x
        } else {
            let mut x = vec![1, 0];
            x.extend(u(min));
            x
        };
        sec(5, p)
    }

    fn table_sec(min: u32) -> Vec<u8> {
        let mut p = vec![1, 0x70, 0];
        p.extend(u(min));
        sec(4, p)
    }

    fn global_sec(globals: &[(u8, bool, Vec<u8>)]) -> Vec<u8> {
        let mut p = u(globals.len() as u32);
        for (ty, mutable, init) in globals {
            p.push(*ty);
            p.push(u8::from(*mutable));
            p.extend(init);
            p.push(0x0b);
        }
        sec(6, p)
    }

    fn start_sec(idx: u32) -> Vec<u8> {
        let mut p = Vec::new();
        p.extend(u(idx));
        sec(8, p)
    }

    fn elem_sec(offset: i32, funcs: &[u32]) -> Vec<u8> {
        let mut p = vec![1, 0, 0x41];
        p.extend(i(offset));
        p.push(0x0b);
        p.extend(u(funcs.len() as u32));
        for f in funcs {
            p.extend(u(*f));
        }
        sec(9, p)
    }

    fn data_sec(offset: i32, bytes: &[u8]) -> Vec<u8> {
        let mut p = vec![1, 0, 0x41];
        p.extend(i(offset));
        p.push(0x0b);
        p.extend(u(bytes.len() as u32));
        p.extend(bytes);
        sec(11, p)
    }

    fn import_sec() -> Vec<u8> {
        let mut p = u(1);
        p.extend(name("env"));
        p.extend(name("add1"));
        p.push(0);
        p.extend(u(0));
        sec(2, p)
    }

    #[test]
    fn validate_rejects_bad_binaries() {
        assert!(!parser::parse_module(b"").is_ok());
        assert!(parser::parse_module(b"\0asm\x01\0\0\0").is_ok());
        assert!(!parser::parse_module(b"xxxx\x01\0\0\0").is_ok());
        assert!(!parser::parse_module(b"\0asm\x02\0\0\0").is_ok());
    }

    #[test]
    fn iterative_fibonacci_loop() {
        let ops = vec![
            0x41, 0x01, 0x21, 0x02, // b = 1
            0x02, 0x40, // block
            0x03, 0x40, // loop
            0x20, 0x00, 0x45, 0x0d, 0x01, // if n == 0 exit block
            0x20, 0x01, 0x20, 0x02, 0x6a, 0x21, 0x03, 0x20, 0x02, 0x21, 0x01, 0x20, 0x03, 0x21,
            0x02, 0x20, 0x00, 0x41, 0x01, 0x6b, 0x21, 0x00, 0x0c, 0x00, 0x0b, 0x0b, 0x20, 0x01,
        ];
        let wasm = module(&[
            type_sec(&[(&[0x7f], Some(0x7f))]),
            func_sec(&[0]),
            code_sec(&[body(&[(3, 0x7f)], ops)]),
        ]);
        let mut inst = instantiate(&wasm);
        assert_eq!(invoke(&mut inst, 0, &[Val::I32(10)]), Some(Val::I32(55)));
    }

    #[test]
    fn recursive_fibonacci_and_depth_limit() {
        let ops = vec![
            0x20, 0x00, 0x41, 0x02, 0x48, 0x04, 0x7f, 0x20, 0x00, 0x05, 0x20, 0x00, 0x41, 0x01,
            0x6b, 0x10, 0x00, 0x20, 0x00, 0x41, 0x02, 0x6b, 0x10, 0x00, 0x6a, 0x0b,
        ];
        let wasm = module(&[
            type_sec(&[(&[0x7f], Some(0x7f))]),
            func_sec(&[0]),
            code_sec(&[body(&[], ops)]),
        ]);
        let mut inst = instantiate(&wasm);
        assert_eq!(invoke(&mut inst, 0, &[Val::I32(10)]), Some(Val::I32(55)));
        let err = inst.execute(0, &[Val::I32(90)], 1_000_000).unwrap_err();
        assert!(err.0.contains("call depth") || err.0.contains("fuel"));
    }
    #[test]
    fn br_table_switch_dispatch() {
        let ops = vec![
            0x02, 0x40, // outer block
            0x02, 0x40, // inner block
            0x20, 0x00, 0x0e, 0x01, 0x00, 0x01, // br_table [0], default 1
            0x0b, 0x41, 0xe4, 0x00, 0x0f, // inner target: return 100
            0x0b, 0x41, 0xc8, 0x01, 0x0f, // outer target: return 200
        ];
        let wasm = module(&[
            type_sec(&[(&[0x7f], Some(0x7f))]),
            func_sec(&[0]),
            code_sec(&[body(&[], ops)]),
        ]);
        let mut inst = instantiate(&wasm);
        assert_eq!(invoke(&mut inst, 0, &[Val::I32(0)]), Some(Val::I32(100)));
        assert_eq!(invoke(&mut inst, 0, &[Val::I32(1)]), Some(Val::I32(200)));
        assert_eq!(invoke(&mut inst, 0, &[Val::I32(9)]), Some(Val::I32(200)));
    }

    #[test]
    fn linear_memory_data_grow_and_bounds() {
        let mut store_load = vec![0x20, 0x00, 0x41];
        store_load.extend(i(0x1234_5678));
        store_load.extend([0x36, 0x02, 0x00, 0x20, 0x00, 0x28, 0x02, 0x00]);
        let grow = vec![0x20, 0x00, 0x40, 0x00];
        let read_data = vec![0x41, 0x10, 0x2d, 0x00, 0x00];
        let wasm = module(&[
            type_sec(&[(&[0x7f], Some(0x7f))]),
            func_sec(&[0, 0, 0]),
            memory_sec(1, Some(2)),
            code_sec(&[body(&[], store_load), body(&[], grow), body(&[], read_data)]),
            data_sec(16, b"K"),
        ]);
        let mut inst = instantiate(&wasm);
        assert_eq!(
            invoke(&mut inst, 0, &[Val::I32(32)]),
            Some(Val::I32(0x1234_5678))
        );
        assert_eq!(
            invoke(&mut inst, 2, &[Val::I32(0)]),
            Some(Val::I32(b'K' as i32))
        );
        assert_eq!(invoke(&mut inst, 1, &[Val::I32(1)]), Some(Val::I32(1)));
        assert_eq!(invoke(&mut inst, 1, &[Val::I32(1)]), Some(Val::I32(-1)));
        assert!(inst.execute(0, &[Val::I32(-1)], 1000).is_err());
    }

    #[test]
    fn numeric_float_conversion_and_sign_extension() {
        let sqrt_add = {
            let mut x = vec![0x44];
            x.extend(9.0f64.to_le_bytes());
            x.push(0x9f); // f64.sqrt
            x.extend([0x44]);
            x.extend(2.0f64.to_le_bytes());
            x.push(0xa0); // f64.add
            x
        };
        let signext = vec![0x41, 0xff, 0x01, 0xc0];
        let convert = {
            let mut x = vec![0x44];
            x.extend((-2.75f64).to_le_bytes());
            x.push(0xaa); // i32.trunc_f64_s
            x
        };
        let i64mul = vec![0x42, 0x11, 0x42, 0x03, 0x7e];
        let wasm = module(&[
            type_sec(&[(&[], Some(0x7c)), (&[], Some(0x7f)), (&[], Some(0x7e))]),
            func_sec(&[0, 1, 1, 2]),
            code_sec(&[
                body(&[], sqrt_add),
                body(&[], signext),
                body(&[], convert),
                body(&[], i64mul),
            ]),
        ]);
        let mut inst = instantiate(&wasm);
        assert_eq!(invoke(&mut inst, 0, &[]), Some(Val::F64(5.0)));
        assert_eq!(invoke(&mut inst, 1, &[]), Some(Val::I32(-1)));
        assert_eq!(invoke(&mut inst, 2, &[]), Some(Val::I32(-2)));
        assert_eq!(invoke(&mut inst, 3, &[]), Some(Val::I64(51)));
    }

    #[test]
    fn float_rounding_helpers() {
        assert_eq!(float::floor64(2.75), 2.0);
        assert_eq!(float::ceil64(2.25), 3.0);
        assert_eq!(float::trunc64(-2.75), -2.0);
        assert_eq!(float::nearest64(2.5), 2.0);
        assert_eq!(float::nearest64(3.5), 4.0);
        assert_eq!(float::sqrt64(9.0), 3.0);
        assert!(float::sqrt64(-1.0).is_nan());
    }

    #[test]
    fn globals_and_start_function() {
        let setter = vec![0x41, 0x0d, 0x24, 0x00];
        let getter = vec![0x23, 0x00];
        let wasm = module(&[
            type_sec(&[(&[], None), (&[], Some(0x7f))]),
            func_sec(&[0, 1]),
            global_sec(&[(0x7f, true, vec![0x41, 0x07])]),
            start_sec(0),
            code_sec(&[body(&[], setter), body(&[], getter)]),
        ]);
        let mut inst = instantiate(&wasm);
        assert_eq!(invoke(&mut inst, 1, &[]), Some(Val::I32(13)));
        assert_eq!(inst.globals[0].value, Val::I32(13));
    }

    #[test]
    fn table_elements_and_call_indirect() {
        let f42 = vec![0x41, 0x2a];
        let f7 = vec![0x41, 0x07];
        let dispatch = vec![0x20, 0x00, 0x11, 0x00, 0x00];
        let wasm = module(&[
            type_sec(&[(&[], Some(0x7f)), (&[0x7f], Some(0x7f))]),
            func_sec(&[0, 0, 1]),
            table_sec(2),
            elem_sec(0, &[0, 1]),
            code_sec(&[body(&[], f42), body(&[], f7), body(&[], dispatch)]),
        ]);
        let mut inst = instantiate(&wasm);
        assert_eq!(invoke(&mut inst, 2, &[Val::I32(0)]), Some(Val::I32(42)));
        assert_eq!(invoke(&mut inst, 2, &[Val::I32(1)]), Some(Val::I32(7)));
        assert!(inst.execute(2, &[Val::I32(2)], 1000).is_err());
    }

    unsafe extern "C" fn host_add1(
        _ctx: *mut core::ffi::c_void,
        import_idx: u32,
        args: *const KwasmVal,
        argc: u32,
        ret_out: *mut KwasmVal,
        has_ret_out: *mut u32,
    ) -> i32 {
        if import_idx != 0
            || argc != 1
            || args.is_null()
            || ret_out.is_null()
            || has_ret_out.is_null()
        {
            return 1;
        }
        // SAFETY: the VM ABI passes exactly `argc` readable values and valid
        // output pointers, checked immediately above.
        unsafe {
            let x = (*args).bits as u32 as i32;
            *ret_out = Val::I32(x + 1).to_abi();
            *has_ret_out = 1;
        }
        0
    }

    #[test]
    fn host_function_import_callback() {
        let call_host = vec![0x20, 0x00, 0x10, 0x00];
        let wasm = module(&[
            type_sec(&[(&[0x7f], Some(0x7f))]),
            import_sec(),
            func_sec(&[0]),
            code_sec(&[body(&[], call_host)]),
        ]);
        let module = parser::parse_module(&wasm).unwrap();
        let mut inst =
            Instance::new(&module, Some(host_add1), core::ptr::null_mut(), 1000).unwrap();
        assert_eq!(invoke(&mut inst, 1, &[Val::I32(41)]), Some(Val::I32(42)));
    }

    #[test]
    fn traps_and_fuel_exhaustion() {
        let divzero = vec![0x41, 0x01, 0x41, 0x00, 0x6d];
        let overflow = {
            let mut x = vec![0x41];
            x.extend(i(i32::MIN));
            x.extend([0x41, 0x7f, 0x6d]); // -1 encoded as one-byte negative LEB
            x
        };
        let unreachable_ops = vec![0x00];
        let infinite = vec![0x03, 0x40, 0x0c, 0x00, 0x0b];
        let wasm = module(&[
            type_sec(&[(&[], Some(0x7f)), (&[], None)]),
            func_sec(&[0, 0, 0, 1]),
            code_sec(&[
                body(&[], divzero),
                body(&[], overflow),
                body(&[], unreachable_ops),
                body(&[], infinite),
            ]),
        ]);
        let mut inst = instantiate(&wasm);
        assert!(inst
            .execute(0, &[], 1000)
            .unwrap_err()
            .0
            .contains("divide by zero"));
        assert!(inst
            .execute(1, &[], 1000)
            .unwrap_err()
            .0
            .contains("overflow"));
        assert!(inst
            .execute(2, &[], 1000)
            .unwrap_err()
            .0
            .contains("unreachable"));
        assert!(inst
            .execute(3, &[], 100)
            .unwrap_err()
            .0
            .contains("fuel exhausted"));
    }

    #[test]
    fn validation_rejects_unknown_opcode_and_bad_branch() {
        let bad_op = module(&[
            type_sec(&[(&[], None)]),
            func_sec(&[0]),
            code_sec(&[body(&[], vec![0xfe])]),
        ]);
        assert!(parser::parse_module(&bad_op).is_err());
        let bad_branch = module(&[
            type_sec(&[(&[], None)]),
            func_sec(&[0]),
            code_sec(&[body(&[], vec![0x0c, 0x01])]),
        ]);
        assert!(parser::parse_module(&bad_branch).is_err());
    }

    #[test]
    fn c_abi_round_trip() {
        let answer = vec![0x41, 0x2a];
        let wasm = module(&[
            type_sec(&[(&[], Some(0x7f))]),
            func_sec(&[0]),
            memory_sec(1, None),
            global_sec(&[(0x7f, true, vec![0x41, 0x05])]),
            export_sec(&[("answer", 0, 0), ("memory", 2, 0), ("global", 3, 0)]),
            code_sec(&[body(&[], answer)]),
        ]);
        let mut err = [0i8; 128];
        // SAFETY: the byte slice and error buffer are valid for the call.
        let module =
            unsafe { kwasm_module_parse(wasm.as_ptr(), wasm.len(), err.as_mut_ptr(), err.len()) };
        assert!(!module.is_null());
        // SAFETY: `module` was returned by the successful parse above.
        assert_eq!(unsafe { kwasm_module_export_count(module) }, 3);
        // SAFETY: `module` is valid and output pointers are writable.
        let instance = unsafe {
            kwasm_instance_new(
                module,
                None,
                core::ptr::null_mut(),
                1000,
                err.as_mut_ptr(),
                err.len(),
            )
        };
        assert!(!instance.is_null());
        let mut ret = KwasmVal::default();
        let mut has_ret = 0u32;
        // SAFETY: instance and output/error pointers are valid.
        let rc = unsafe {
            kwasm_instance_call(
                instance,
                0,
                core::ptr::null(),
                0,
                &mut ret,
                &mut has_ret,
                1000,
                err.as_mut_ptr(),
                err.len(),
            )
        };
        assert_eq!(rc, 0);
        assert_eq!(has_ret, 1);
        assert_eq!(Val::from_abi(ret), Some(Val::I32(42)));
        let mut len = 0usize;
        // SAFETY: instance and len pointer are valid.
        let memory = unsafe { kwasm_instance_memory_data(instance, &mut len) };
        assert!(!memory.is_null());
        assert_eq!(len, 65536);
        // SAFETY: instance is valid.
        assert_eq!(unsafe { kwasm_instance_memory_grow(instance, 1) }, 1);
        let new_global = Val::I32(9).to_abi();
        let mut got = KwasmVal::default();
        // SAFETY: instance, input, and output global values are valid.
        unsafe {
            assert_eq!(kwasm_instance_global_set(instance, 0, &new_global), 0);
            assert_eq!(kwasm_instance_global_get(instance, 0, &mut got), 0);
        }
        assert_eq!(Val::from_abi(got), Some(Val::I32(9)));
        // SAFETY: each object is freed exactly once. The instance clones the
        // module, so this destruction order is valid.
        unsafe {
            kwasm_module_free(module);
            kwasm_instance_free(instance);
        }
    }

    #[test]
    fn memory_signed_unsigned_widths() {
        fn width_body(store_op: u8, value: i32, load_op: u8, wide: bool) -> Vec<u8> {
            let mut x = vec![0x41, 0x00, if wide { 0x42 } else { 0x41 }];
            x.extend(i(value));
            x.extend([store_op, 0x00, 0x00, 0x41, 0x00, load_op, 0x00, 0x00]);
            x
        }
        let wasm = module(&[
            type_sec(&[(&[], Some(0x7f)), (&[], Some(0x7e))]),
            func_sec(&[0, 0, 0, 0, 1, 1, 1]),
            memory_sec(1, None),
            code_sec(&[
                body(&[], width_body(0x3a, -1, 0x2c, false)),
                body(&[], width_body(0x3a, -1, 0x2d, false)),
                body(&[], width_body(0x3b, -2, 0x2e, false)),
                body(&[], width_body(0x3b, -2, 0x2f, false)),
                body(&[], width_body(0x3e, -3, 0x34, true)),
                body(&[], width_body(0x3e, -3, 0x35, true)),
                body(&[], width_body(0x37, 42, 0x29, true)),
            ]),
        ]);
        let mut inst = instantiate(&wasm);
        assert_eq!(invoke(&mut inst, 0, &[]), Some(Val::I32(-1)));
        assert_eq!(invoke(&mut inst, 1, &[]), Some(Val::I32(255)));
        assert_eq!(invoke(&mut inst, 2, &[]), Some(Val::I32(-2)));
        assert_eq!(invoke(&mut inst, 3, &[]), Some(Val::I32(65534)));
        assert_eq!(invoke(&mut inst, 4, &[]), Some(Val::I64(-3)));
        assert_eq!(invoke(&mut inst, 5, &[]), Some(Val::I64(4_294_967_293)));
        assert_eq!(invoke(&mut inst, 6, &[]), Some(Val::I64(42)));
    }

    #[test]
    fn call_indirect_type_mismatch_traps() {
        let target = vec![0x41, 0x2a];
        let dispatch = vec![0x20, 0x00, 0x11, 0x01, 0x00];
        let wasm = module(&[
            type_sec(&[(&[], Some(0x7f)), (&[0x7f], Some(0x7f))]),
            func_sec(&[0, 1]),
            table_sec(1),
            elem_sec(0, &[0]),
            code_sec(&[body(&[], target), body(&[], dispatch)]),
        ]);
        let mut inst = instantiate(&wasm);
        let err = inst.execute(1, &[Val::I32(0)], 1000).unwrap_err();
        assert!(err.0.contains("type mismatch"));
    }

    #[test]
    fn immutable_global_assignment_traps() {
        let setter = vec![0x41, 0x01, 0x24, 0x00];
        let wasm = module(&[
            type_sec(&[(&[], None)]),
            func_sec(&[0]),
            global_sec(&[(0x7f, false, vec![0x41, 0x00])]),
            code_sec(&[body(&[], setter)]),
        ]);
        let mut inst = instantiate(&wasm);
        assert!(inst
            .execute(0, &[], 1000)
            .unwrap_err()
            .0
            .contains("immutable"));
    }
    #[test]
    fn validation_rejects_invalid_local_index() {
        let wasm = module(&[
            type_sec(&[(&[], None)]),
            func_sec(&[0]),
            code_sec(&[body(&[], vec![0x20, 0x00, 0x1a])]),
        ]);
        let err = parser::parse_module(&wasm).unwrap_err();
        assert!(err.0.contains("invalid local"));
    }
    #[test]
    fn c_abi_import_export_and_signature_introspection() {
        let call_host = vec![0x20, 0x00, 0x10, 0x00];
        let wasm = module(&[
            type_sec(&[(&[0x7f], Some(0x7f))]),
            import_sec(),
            func_sec(&[0]),
            export_sec(&[("run", 0, 1)]),
            code_sec(&[body(&[], call_host)]),
        ]);
        // SAFETY: the module byte slice is valid for the parse call.
        let module =
            unsafe { kwasm_module_parse(wasm.as_ptr(), wasm.len(), core::ptr::null_mut(), 0) };
        assert!(!module.is_null());
        let mut mod_buf = [0i8; 16];
        let mut name_buf = [0i8; 16];
        let mut kind = 0u32;
        let mut params = 0u32;
        let mut results = 0u32;
        // SAFETY: module and all output buffers are valid.
        unsafe {
            assert_eq!(kwasm_module_import_count(module), 1);
            assert_eq!(
                kwasm_module_import_info(
                    module,
                    0,
                    mod_buf.as_mut_ptr(),
                    mod_buf.len(),
                    name_buf.as_mut_ptr(),
                    name_buf.len(),
                    &mut kind,
                    &mut params,
                    &mut results,
                ),
                0
            );
        }
        // SAFETY: both buffers were NUL-terminated by the successful ABI call.
        unsafe {
            assert_eq!(
                core::ffi::CStr::from_ptr(mod_buf.as_ptr())
                    .to_str()
                    .unwrap(),
                "env"
            );
            assert_eq!(
                core::ffi::CStr::from_ptr(name_buf.as_ptr())
                    .to_str()
                    .unwrap(),
                "add1"
            );
        }
        assert_eq!((kind, params, results), (0, 1, 1));
        let mut sig_params = [0u32; 2];
        let mut count = 0u32;
        let mut result_type = 0u32;
        let mut has_result = 0u32;
        // SAFETY: module and signature output pointers are valid.
        unsafe {
            assert_eq!(
                kwasm_module_func_sig(
                    module,
                    1,
                    sig_params.as_mut_ptr(),
                    2,
                    &mut count,
                    &mut result_type,
                    &mut has_result
                ),
                0
            );
            assert_eq!(kwasm_module_export_count(module), 1);
        }
        assert_eq!(
            (sig_params[0], count, result_type, has_result),
            (1, 1, 1, 1)
        );
        let mut export_name = [0i8; 16];
        // SAFETY: module and export output buffers are valid.
        unsafe {
            assert_eq!(
                kwasm_module_export_info(
                    module,
                    0,
                    export_name.as_mut_ptr(),
                    export_name.len(),
                    &mut kind,
                    &mut count
                ),
                0
            );
            assert_eq!(
                core::ffi::CStr::from_ptr(export_name.as_ptr())
                    .to_str()
                    .unwrap(),
                "run"
            );
            kwasm_module_free(module);
        }
        assert_eq!((kind, count), (0, 1));
    }
    #[test]
    fn branch_to_implicit_function_label_returns() {
        let br_ops = vec![0x41, 0x2a, 0x0c, 0x00, 0x00];
        let br_if_ops = vec![0x41, 0x2a, 0x41, 0x01, 0x0d, 0x00, 0x00];
        let wasm = module(&[
            type_sec(&[(&[], Some(0x7f))]),
            func_sec(&[0, 0]),
            code_sec(&[body(&[], br_ops), body(&[], br_if_ops)]),
        ]);
        let mut inst = instantiate(&wasm);
        assert_eq!(invoke(&mut inst, 0, &[]), Some(Val::I32(42)));
        assert_eq!(invoke(&mut inst, 1, &[]), Some(Val::I32(42)));
    }

    #[test]
    fn validation_rejects_else_in_block() {
        let wasm = module(&[
            type_sec(&[(&[], None)]),
            func_sec(&[0]),
            code_sec(&[body(&[], vec![0x02, 0x40, 0x05, 0x0b])]),
        ]);
        let err = parser::parse_module(&wasm).unwrap_err();
        assert!(err.0.contains("invalid else"));
    }
}
