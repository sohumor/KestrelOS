//! KestrelOS clean-room HTTP/2 + HPACK client core and C ABI.

#![cfg_attr(kestrel_nostd, no_std)]
#![forbid(unsafe_op_in_unsafe_fn)]

extern crate alloc;

pub mod conn;
pub mod frame;
pub mod hpack;
pub mod huffman;

use alloc::boxed::Box;
use alloc::vec::Vec;
use conn::{ConnError, Connection};
use core::ffi::c_char;
use core::ptr;
use hpack::HeaderRef;

// Rust emits allocation and panic entry points once per crate that defines a
// global allocator / panic handler.  The browser already links kestrel_wasm,
// so OS builds pass `kestrel_h2_shared_rust_runtime` and deliberately reuse
// that crate's equivalent libc-backed shim.  Standalone staticlib builds keep
// the local shim below.

#[cfg(all(kestrel_nostd, not(kestrel_h2_shared_rust_runtime)))]
struct KestrelAllocator;

#[cfg(all(kestrel_nostd, not(kestrel_h2_shared_rust_runtime)))]
extern "C" {
    fn malloc(size: usize) -> *mut u8;
    fn free(ptr: *mut u8);
}

#[cfg(all(kestrel_nostd, not(kestrel_h2_shared_rust_runtime)))]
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

#[cfg(all(kestrel_nostd, not(kestrel_h2_shared_rust_runtime)))]
#[global_allocator]
static ALLOCATOR: KestrelAllocator = KestrelAllocator;

#[cfg(all(kestrel_nostd, not(kestrel_h2_shared_rust_runtime)))]
extern "C" {
    fn kestrel_h2_abort() -> !;
}

#[cfg(all(kestrel_nostd, not(kestrel_h2_shared_rust_runtime)))]
#[panic_handler]
fn panic(_info: &core::panic::PanicInfo<'_>) -> ! {
    // SAFETY: the embedder supplies this non-returning abort hook.
    unsafe { kestrel_h2_abort() }
}

fn error_code(e: ConnError) -> i32 {
    match e {
        ConnError::Invalid(_) => -1,
        ConnError::NoMemory => -2,
        ConnError::Protocol(_) => -3,
        ConnError::Compression(_) => -4,
        ConnError::FlowControl(_) => -5,
        ConnError::FrameSize(_) => -6,
        ConnError::Capacity(_) => -7,
        ConnError::GoAway(_) => -8,
        ConnError::Closed => -9,
    }
}

fn copy_error(err_buf: *mut c_char, err_cap: usize, msg: &str) {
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

fn fail(err_buf: *mut c_char, err_cap: usize, e: ConnError) -> i32 {
    copy_error(err_buf, err_cap, e.message());
    error_code(e)
}

unsafe fn cstr_bytes<'a>(ptr_: *const c_char, max_len: usize) -> Option<&'a [u8]> {
    if ptr_.is_null() {
        return None;
    }
    let mut len = 0usize;
    loop {
        if len >= max_len {
            return None;
        }
        // SAFETY: the caller promises a NUL-terminated string; scanning is
        // additionally bounded by max_len in case that promise is broken.
        let b = unsafe { *ptr_.add(len) };
        if b == 0 {
            break;
        }
        len += 1;
    }
    // SAFETY: the bytes up to the discovered NUL have just been read through
    // this pointer, so they are readable for `len` bytes.
    Some(unsafe { core::slice::from_raw_parts(ptr_ as *const u8, len) })
}

unsafe fn bytes_from_raw<'a>(ptr_: *const u8, len: usize) -> Option<&'a [u8]> {
    if ptr_.is_null() {
        if len == 0 {
            return Some(&[]);
        }
        return None;
    }
    // SAFETY: caller guarantees `len` readable bytes at `ptr_`.
    Some(unsafe { core::slice::from_raw_parts(ptr_, len) })
}

/// Create a connection.
///
/// # Safety
/// The returned pointer must be freed with `kh2_conn_free`.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_new() -> *mut Connection {
    match Connection::new() {
        Ok(c) => Box::into_raw(Box::new(c)),
        Err(_) => ptr::null_mut(),
    }
}

/// Free a connection.
///
/// # Safety
/// `conn` must be null or a live pointer returned by `kh2_conn_new`.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_free(conn: *mut Connection) {
    if conn.is_null() {
        return;
    }
    // SAFETY: caller guarantees exclusive ownership of this connection.
    unsafe { drop(Box::from_raw(conn)) };
}

#[repr(C)]
pub struct Kh2Header {
    pub name: *const u8,
    pub name_len: usize,
    pub value: *const u8,
    pub value_len: usize,
}

/// Start a request.
///
/// # Safety
/// All pointers must obey the C header contract; Rust copies/encodes every
/// header before returning.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_start_request(
    conn: *mut Connection,
    method: *const c_char,
    scheme: *const c_char,
    authority: *const c_char,
    path: *const c_char,
    headers: *const Kh2Header,
    header_count: usize,
    body: *const u8,
    body_len: usize,
    stream_out: *mut u32,
    err_buf: *mut c_char,
    err_cap: usize,
) -> i32 {
    if conn.is_null() || stream_out.is_null() {
        return fail(
            err_buf,
            err_cap,
            ConnError::Invalid("null connection or stream output"),
        );
    }
    let (Some(method), Some(scheme), Some(authority), Some(path)) = (
        unsafe { cstr_bytes(method, 64) },
        unsafe { cstr_bytes(scheme, 16) },
        unsafe { cstr_bytes(authority, 512) },
        unsafe { cstr_bytes(path, 4096) },
    ) else {
        return fail(
            err_buf,
            err_cap,
            ConnError::Invalid("bad request pseudo-header string"),
        );
    };
    let Some(body) = (unsafe { bytes_from_raw(body, body_len) }) else {
        return fail(
            err_buf,
            err_cap,
            ConnError::Invalid("bad request body pointer"),
        );
    };
    if header_count > 48 || (header_count != 0 && headers.is_null()) {
        return fail(err_buf, err_cap, ConnError::Invalid("bad header array"));
    }
    let raw_headers = if header_count == 0 {
        &[]
    } else {
        // SAFETY: caller guarantees header_count readable Kh2Header entries.
        unsafe { core::slice::from_raw_parts(headers, header_count) }
    };
    let mut hdrs = Vec::new();
    if hdrs.try_reserve_exact(header_count).is_err() {
        return fail(err_buf, err_cap, ConnError::NoMemory);
    }
    for h in raw_headers {
        let (Some(n), Some(v)) = (unsafe { bytes_from_raw(h.name, h.name_len) }, unsafe {
            bytes_from_raw(h.value, h.value_len)
        }) else {
            return fail(err_buf, err_cap, ConnError::Invalid("bad header slice"));
        };
        hdrs.push(HeaderRef::new(n, v));
    }

    // SAFETY: caller guarantees a live connection pointer.
    let c = unsafe { &mut *conn };
    match c.start_request(method, scheme, authority, path, &hdrs, body) {
        Ok(id) => {
            // SAFETY: stream_out was checked and the caller guarantees it writable.
            unsafe { *stream_out = id };
            0
        }
        Err(e) => fail(err_buf, err_cap, e),
    }
}

/// Feed transport input.
///
/// # Safety
/// `data` must be readable for `len` bytes and `conn` must be live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_input(
    conn: *mut Connection,
    data: *const u8,
    len: usize,
    err_buf: *mut c_char,
    err_cap: usize,
) -> i32 {
    if conn.is_null() {
        return fail(err_buf, err_cap, ConnError::Invalid("null connection"));
    }
    let Some(bytes) = (unsafe { bytes_from_raw(data, len) }) else {
        return fail(err_buf, err_cap, ConnError::Invalid("bad input pointer"));
    };
    // SAFETY: caller guarantees a live connection pointer.
    let c = unsafe { &mut *conn };
    match c.input(bytes) {
        Ok(()) => 0,
        Err(e) => fail(err_buf, err_cap, e),
    }
}

/// Drain outbound bytes.
///
/// # Safety
/// `out` must be writable for `cap` bytes and `conn` must be live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_output(conn: *mut Connection, out: *mut u8, cap: usize) -> i32 {
    if conn.is_null() || (out.is_null() && cap != 0) {
        return error_code(ConnError::Invalid("bad output buffer"));
    }
    if cap > i32::MAX as usize {
        return error_code(ConnError::Invalid("output buffer is implausibly large"));
    }
    let buf = if cap == 0 {
        &mut []
    } else {
        // SAFETY: caller guarantees `cap` writable bytes.
        unsafe { core::slice::from_raw_parts_mut(out, cap) }
    };
    // SAFETY: caller guarantees a live connection pointer.
    let c = unsafe { &mut *conn };
    match c.write_output(buf) {
        Ok(n) => n as i32,
        Err(e) => error_code(e),
    }
}

/// Return queued outbound bytes.
///
/// # Safety
/// `conn` must be null or live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_output_pending(conn: *mut Connection) -> i32 {
    if conn.is_null() {
        return -1;
    }
    // SAFETY: caller guarantees a live connection pointer.
    let n = unsafe { &mut *conn }.output_pending();
    n.min(i32::MAX as usize) as i32
}

/// Return whether the connection is reusable.
///
/// # Safety
/// `conn` must be null or live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_can_reuse(conn: *const Connection) -> i32 {
    if conn.is_null() {
        return 0;
    }
    // SAFETY: caller guarantees a live connection pointer.
    i32::from(unsafe { &*conn }.can_reuse())
}

/// Return whether a local connection error occurred.
///
/// # Safety
/// `conn` must be null or live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_fatal(conn: *const Connection) -> i32 {
    if conn.is_null() {
        return 1;
    }
    // SAFETY: caller guarantees a live connection pointer.
    i32::from(unsafe { &*conn }.fatal_error().is_some())
}

/// Copy the connection error string.
///
/// # Safety
/// `err_buf` must obey the C header contract.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_error(
    conn: *const Connection,
    err_buf: *mut c_char,
    err_cap: usize,
) {
    if conn.is_null() {
        copy_error(err_buf, err_cap, "null HTTP/2 connection");
        return;
    }
    // SAFETY: caller guarantees a live connection pointer.
    copy_error(err_buf, err_cap, unsafe { &*conn }.error_message());
}

unsafe fn conn_ref<'a>(conn: *const Connection) -> Option<&'a Connection> {
    if conn.is_null() {
        None
    } else {
        // SAFETY: caller guarantees a live connection pointer.
        Some(unsafe { &*conn })
    }
}

/// Return stream flags.
///
/// # Safety
/// `conn` must be null or live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_stream_flags(conn: *const Connection, stream_id: u32) -> u32 {
    unsafe { conn_ref(conn) }.map_or(0, |c| c.stream_flags(stream_id))
}

/// Return the response status, or -1 when unavailable.
///
/// # Safety
/// `conn` must be null or live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_stream_status(conn: *const Connection, stream_id: u32) -> i32 {
    unsafe { conn_ref(conn) }
        .and_then(|c| c.stream_status(stream_id))
        .map_or(-1, i32::from)
}

/// Return the HTTP/2 stream/reset error code, or zero.
///
/// # Safety
/// `conn` must be null or live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_stream_error_code(
    conn: *const Connection,
    stream_id: u32,
) -> u32 {
    unsafe { conn_ref(conn) }
        .and_then(|c| c.stream_error(stream_id))
        .map_or(0, |(code, _)| code)
}

/// Copy the stream error string.
///
/// # Safety
/// `err_buf` must obey the C header contract.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_stream_error(
    conn: *const Connection,
    stream_id: u32,
    err_buf: *mut c_char,
    err_cap: usize,
) {
    let msg = unsafe { conn_ref(conn) }
        .and_then(|c| c.stream_error(stream_id))
        .map_or("", |(_, msg)| msg);
    copy_error(err_buf, err_cap, msg);
}

/// Return serialized response header length, or -1.
///
/// # Safety
/// `conn` must be null or live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_stream_headers_len(
    conn: *const Connection,
    stream_id: u32,
) -> i32 {
    unsafe { conn_ref(conn) }
        .and_then(|c| c.stream_headers(stream_id))
        .map_or(-1, |h| h.len() as i32)
}

/// Copy serialized response headers.
///
/// # Safety
/// `out` must be writable for `cap` bytes.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_stream_headers_copy(
    conn: *const Connection,
    stream_id: u32,
    out: *mut u8,
    cap: usize,
) -> i32 {
    let Some(headers) = (unsafe { conn_ref(conn) }).and_then(|c| c.stream_headers(stream_id))
    else {
        return -1;
    };
    if cap < headers.len() || (out.is_null() && cap != 0) {
        return -1;
    }
    if !headers.is_empty() {
        // SAFETY: caller guarantees `cap` writable bytes and cap is sufficient.
        unsafe { ptr::copy_nonoverlapping(headers.as_ptr(), out, headers.len()) };
    }
    headers.len() as i32
}

/// Consume body bytes.
///
/// # Safety
/// `out` must be writable for `cap` bytes and `conn` must be live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_stream_body_read(
    conn: *mut Connection,
    stream_id: u32,
    out: *mut u8,
    cap: usize,
) -> i32 {
    if conn.is_null() || (out.is_null() && cap != 0) || cap > i32::MAX as usize {
        return error_code(ConnError::Invalid("bad body output buffer"));
    }
    let buf = if cap == 0 {
        &mut []
    } else {
        // SAFETY: caller guarantees `cap` writable bytes.
        unsafe { core::slice::from_raw_parts_mut(out, cap) }
    };
    // SAFETY: caller guarantees a live connection pointer.
    match unsafe { &mut *conn }.stream_body_read(stream_id, buf) {
        Ok(n) => n as i32,
        Err(e) => error_code(e),
    }
}

/// Release stream state.
///
/// # Safety
/// `conn` must be null or live.
#[no_mangle]
pub unsafe extern "C" fn kh2_conn_stream_release(conn: *mut Connection, stream_id: u32) {
    if conn.is_null() {
        return;
    }
    // SAFETY: caller guarantees a live connection pointer.
    unsafe { &mut *conn }.release_stream(stream_id);
}
