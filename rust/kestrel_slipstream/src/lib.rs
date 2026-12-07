//! Kernel-side Slipstream typed capability message bus.
//!
//! The crate is freestanding when built for `x86_64-unknown-none` and exposes
//! a small C ABI consumed by the Kestrel kernel. Host tests use `std` only
//! through Rust's normal test harness.

#![cfg_attr(all(not(test), target_os = "none"), no_std)]
#![forbid(unsafe_op_in_unsafe_fn)]

#[cfg(all(not(test), target_os = "none"))]
use core::panic::PanicInfo;

#[cfg(all(not(test), target_os = "none"))]
extern "C" {
    fn kestrel_rust_panic(msg: *const u8, len: usize) -> !;
}

#[cfg(all(not(test), target_os = "none"))]
#[panic_handler]
fn panic(info: &PanicInfo) -> ! {
    let msg = b"rust slipstream panic";
    let _ = info;
    // SAFETY: `msg` points to the static byte string for `msg.len()` bytes,
    // and the kernel panic entry point never returns.
    unsafe { kestrel_rust_panic(msg.as_ptr(), msg.len()) }
}

/// Maximum number of simultaneously active ports.
pub const K_SLIP_MAX_PORTS: usize = 24;
/// Number of queued messages retained per port.
pub const K_SLIP_QUEUE_DEPTH: usize = 16;
/// Maximum payload bytes carried by one message.
pub const K_SLIP_MAX_PAYLOAD: usize = 2048;
/// Maximum bytes in a NUL-terminated port name field.
pub const K_SLIP_NAME_MAX: usize = 48;
/// Maximum bytes in a NUL-terminated schema field.
pub const K_SLIP_SCHEMA_MAX: usize = 48;
/// Maximum bytes in a NUL-terminated verb field.
pub const K_SLIP_VERB_MAX: usize = 24;

/// Open operation that creates a new port.
pub const K_SLIP_OP_BIND: u32 = 1;
/// Open operation that connects to an existing port.
pub const K_SLIP_OP_CONNECT: u32 = 2;
/// Visibility flag restricting access to the owner UID.
pub const K_SLIP_FLAG_SAME_UID: u32 = 0;
/// Visibility flag allowing access by any UID.
pub const K_SLIP_FLAG_PUBLIC: u32 = 1;

/// Message kind for plain text payloads.
pub const K_SLIP_TEXT: u32 = 1;
/// Message kind for `@krec` payloads.
pub const K_SLIP_KREC: u32 = 2;
/// Message kind for JSON payloads.
pub const K_SLIP_JSON: u32 = 3;
/// Message kind for binary payloads.
pub const K_SLIP_BIN: u32 = 4;
/// Message kind for command requests.
pub const K_SLIP_CMD: u32 = 5;
/// Message kind for command replies.
pub const K_SLIP_REPLY: u32 = 6;

#[repr(C)]
#[derive(Clone, Copy)]
/// C ABI request passed to `slip_rs_open`.
pub struct SlipOpenReq {
    /// Operation selector (`K_SLIP_OP_BIND` or `K_SLIP_OP_CONNECT`).
    pub op: u32,
    /// Visibility flag bits.
    pub flags: u32,
    /// NUL-terminated port name bytes.
    pub name: [u8; K_SLIP_NAME_MAX],
    /// NUL-terminated schema bytes.
    pub schema: [u8; K_SLIP_SCHEMA_MAX],
}

const _: () = assert!(core::mem::size_of::<SlipOpenReq>() == 104);

#[repr(C)]
#[derive(Clone, Copy)]
/// C ABI request passed to `slip_rs_send`.
pub struct SlipSendReq {
    /// Message kind discriminator.
    pub kind: u32,
    /// Optional handle of the sender-owned reply port.
    pub reply_handle: u32,
    /// Payload size in bytes.
    pub size: u32,
    pub _pad: u32,
    /// User address of the payload bytes.
    pub data: u64,
    /// NUL-terminated message verb bytes.
    pub verb: [u8; K_SLIP_VERB_MAX],
}

const _: () = assert!(core::mem::size_of::<SlipSendReq>() == 48);

#[repr(C)]
#[derive(Clone, Copy)]
/// C ABI metadata header returned for a received message.
pub struct SlipMsgHdr {
    /// Monotonically increasing bus sequence number.
    pub seq: u64,
    /// Monotonically increasing message identifier.
    pub msg_id: u32,
    /// Optional handle of the sender-owned reply port.
    pub reply_handle: u32,
    /// Sending process identifier.
    pub sender_pid: i32,
    /// Sending user identifier.
    pub sender_uid: u32,
    /// Message kind discriminator.
    pub kind: u32,
    /// Payload size in bytes.
    pub size: u32,
    /// NUL-terminated message verb bytes.
    pub verb: [u8; K_SLIP_VERB_MAX],
}

const _: () = assert!(core::mem::size_of::<SlipMsgHdr>() == 56);

#[repr(C)]
#[derive(Clone, Copy)]
/// C ABI snapshot information for one active port.
pub struct SlipPortInfo {
    /// Generation-protected public port handle.
    pub handle: u32,
    /// Owning process identifier.
    pub owner_pid: i32,
    /// Owning user identifier.
    pub owner_uid: u32,
    /// Visibility flag bits.
    pub flags: u32,
    /// Number of currently queued messages.
    pub queued: u32,
    /// Count of messages received by the owner.
    pub rx_msgs: u32,
    /// Count of messages accepted into the queue.
    pub tx_msgs: u32,
    /// Count of messages dropped because the queue was full.
    pub drops: u32,
    /// NUL-terminated port name bytes.
    pub name: [u8; K_SLIP_NAME_MAX],
    /// NUL-terminated schema bytes.
    pub schema: [u8; K_SLIP_SCHEMA_MAX],
}

const _: () = assert!(core::mem::size_of::<SlipPortInfo>() == 128);

#[derive(Clone, Copy)]
struct MessageSlot {
    hdr: SlipMsgHdr,
    payload: [u8; K_SLIP_MAX_PAYLOAD],
}

const EMPTY_MESSAGE: MessageSlot = MessageSlot {
    hdr: SlipMsgHdr {
        seq: 0,
        msg_id: 0,
        reply_handle: 0,
        sender_pid: 0,
        sender_uid: 0,
        kind: 0,
        size: 0,
        verb: [0; K_SLIP_VERB_MAX],
    },
    payload: [0; K_SLIP_MAX_PAYLOAD],
};

#[derive(Clone, Copy)]
struct Port {
    active: bool,
    gen: u32,
    owner_pid: i32,
    owner_uid: u32,
    flags: u32,
    name: [u8; K_SLIP_NAME_MAX],
    schema: [u8; K_SLIP_SCHEMA_MAX],
    queue: [MessageSlot; K_SLIP_QUEUE_DEPTH],
    head: usize,
    tail: usize,
    count: usize,
    rx_msgs: u32,
    tx_msgs: u32,
    drops: u32,
}

#[allow(clippy::large_const_arrays)]
const EMPTY_PORT: Port = Port {
    active: false,
    gen: 0,
    owner_pid: 0,
    owner_uid: 0,
    flags: 0,
    name: [0; K_SLIP_NAME_MAX],
    schema: [0; K_SLIP_SCHEMA_MAX],
    queue: [EMPTY_MESSAGE; K_SLIP_QUEUE_DEPTH],
    head: 0,
    tail: 0,
    count: 0,
    rx_msgs: 0,
    tx_msgs: 0,
    drops: 0,
};

/// In-kernel Slipstream port table and queue state.
pub struct SlipstreamBus {
    ports: [Port; K_SLIP_MAX_PORTS],
    next_seq: u64,
    next_msg_id: u32,
    next_anon_id: u32,
}

impl SlipstreamBus {
    pub const fn new() -> Self {
        // Zero-initializable: putting generations or sequence numbers in the
        // static initializer would turn the large queue array into kernel data.
        // slip_rs_init() seeds them in-place before the bus is used.
        Self {
            ports: [EMPTY_PORT; K_SLIP_MAX_PORTS],
            next_seq: 0,
            next_msg_id: 0,
            next_anon_id: 0,
        }
    }

    fn reset(&mut self) {
        for port in self.ports.iter_mut() {
            port.active = false;
            port.gen = 1;
            port.owner_pid = 0;
            port.owner_uid = 0;
            port.flags = 0;
            port.name = [0; K_SLIP_NAME_MAX];
            port.schema = [0; K_SLIP_SCHEMA_MAX];
            port.head = 0;
            port.tail = 0;
            port.count = 0;
            port.rx_msgs = 0;
            port.tx_msgs = 0;
            port.drops = 0;
        }
        self.next_seq = 1;
        self.next_msg_id = 1;
        self.next_anon_id = 1;
    }
}

impl Default for SlipstreamBus {
    fn default() -> Self {
        Self::new()
    }
}

struct BusCell(core::cell::UnsafeCell<SlipstreamBus>);
unsafe impl Sync for BusCell {}

static BUS: BusCell = BusCell(core::cell::UnsafeCell::new(SlipstreamBus::new()));

fn bus() -> &'static mut SlipstreamBus {
    // SAFETY: the kernel serializes every exported bus operation with the
    // Slipstream spinlock, and tests serialize access with TEST_LOCK, so the
    // UnsafeCell never has overlapping live references.
    unsafe { &mut *BUS.0.get() }
}

fn encode_handle(gen: u32, slot: usize) -> u32 {
    ((gen & 0x00ff_ffff) << 8) | slot as u32
}

fn bump_gen(gen: u32) -> u32 {
    let next = gen.wrapping_add(1) & 0x00ff_ffff;
    if next == 0 {
        1
    } else {
        next
    }
}

fn bump_id(v: u32) -> u32 {
    let next = v.wrapping_add(1);
    if next == 0 {
        1
    } else {
        next
    }
}

fn field_bytes<const N: usize>(field: &[u8; N]) -> Result<&[u8], ()> {
    let end = field.iter().position(|&c| c == 0).ok_or(())?;
    Ok(&field[..end])
}

fn valid_name_bytes(s: &[u8]) -> bool {
    !s.is_empty()
        && s.len() < K_SLIP_NAME_MAX
        && s.iter()
            .all(|&c| c.is_ascii_alphanumeric() || matches!(c, b'.' | b'_' | b':' | b'/' | b'-'))
}

fn valid_schema_bytes(s: &[u8]) -> bool {
    s.len() < K_SLIP_SCHEMA_MAX && s.iter().all(|&c| (0x20..=0x7e).contains(&c))
}

fn store_field<const N: usize>(dst: &mut [u8; N], src: &[u8]) {
    *dst = [0; N];
    dst[..src.len()].copy_from_slice(src);
}

fn visible(port: &Port, uid: u32) -> bool {
    uid == 0 || uid == port.owner_uid || (port.flags & K_SLIP_FLAG_PUBLIC) != 0
}

fn resolve(bus: &SlipstreamBus, handle: u32) -> Option<usize> {
    let slot = (handle & 0xff) as usize;
    if slot >= K_SLIP_MAX_PORTS || !bus.ports[slot].active {
        return None;
    }
    if encode_handle(bus.ports[slot].gen, slot) != handle {
        return None;
    }
    Some(slot)
}

fn write_u32(out: *mut u32, v: u32) {
    if !out.is_null() {
        // SAFETY: all exported functions pass either null or a valid mutable
        // u32 output pointer supplied by the kernel glue.
        unsafe { *out = v };
    }
}

fn write_u64_dec(out: &mut [u8], pos: &mut usize, mut v: u64) {
    let mut tmp = [0u8; 20];
    let mut n = 0;
    if v == 0 {
        tmp[n] = b'0';
        n += 1;
    } else {
        while v != 0 {
            tmp[n] = b'0' + (v % 10) as u8;
            n += 1;
            v /= 10;
        }
    }
    while n != 0 {
        n -= 1;
        write_byte(out, pos, tmp[n]);
    }
}

fn write_i64_dec(out: &mut [u8], pos: &mut usize, v: i64) {
    if v < 0 {
        write_byte(out, pos, b'-');
        write_u64_dec(out, pos, v.wrapping_neg() as u64);
    } else {
        write_u64_dec(out, pos, v as u64);
    }
}

fn write_hex(out: &mut [u8], pos: &mut usize, mut v: u64) {
    write_bytes(out, pos, b"0x");
    if v == 0 {
        write_byte(out, pos, b'0');
        return;
    }
    let mut tmp = [0u8; 16];
    let mut n = 0;
    while v != 0 {
        tmp[n] = b"0123456789abcdef"[(v & 15) as usize];
        n += 1;
        v >>= 4;
    }
    while n != 0 {
        n -= 1;
        write_byte(out, pos, tmp[n]);
    }
}

fn write_byte(out: &mut [u8], pos: &mut usize, c: u8) {
    if *pos < out.len() {
        out[*pos] = c;
        *pos += 1;
    }
}

fn write_bytes(out: &mut [u8], pos: &mut usize, s: &[u8]) {
    for &c in s {
        write_byte(out, pos, c);
    }
}

fn write_sanitized(out: &mut [u8], pos: &mut usize, s: &[u8]) {
    for &c in s {
        write_byte(out, pos, if c.is_ascii_whitespace() { b'_' } else { c });
    }
}

fn cstr_or_empty<const N: usize>(field: &[u8; N]) -> &[u8] {
    match field.iter().position(|&c| c == 0) {
        Some(end) => &field[..end],
        None => &field[..],
    }
}

impl SlipstreamBus {
    fn open_port(&mut self, req: &SlipOpenReq, pid: i32, uid: u32, slot_out: *mut u32) -> i64 {
        if req.flags & !K_SLIP_FLAG_PUBLIC != 0 {
            return -1;
        }
        let name = match field_bytes(&req.name) {
            Ok(v) => v,
            Err(()) => return -1,
        };
        let schema = match field_bytes(&req.schema) {
            Ok(v) => v,
            Err(()) => return -1,
        };
        if !valid_schema_bytes(schema) {
            return -1;
        }

        match req.op {
            K_SLIP_OP_BIND => {
                let mut generated = [0u8; K_SLIP_NAME_MAX];
                let chosen: &[u8] = if name.is_empty() {
                    let mut pos = 0;
                    write_bytes(&mut generated, &mut pos, b"anon/");
                    write_u64_dec(&mut generated, &mut pos, pid as u64);
                    write_byte(&mut generated, &mut pos, b'/');
                    write_u64_dec(&mut generated, &mut pos, self.next_anon_id as u64);
                    self.next_anon_id = bump_id(self.next_anon_id);
                    &generated[..pos]
                } else {
                    name
                };
                if !valid_name_bytes(chosen) {
                    return -1;
                }
                for port in self.ports.iter() {
                    if port.active && cstr_or_empty(&port.name) == chosen {
                        return -1;
                    }
                }
                let mut slot = None;
                for (i, port) in self.ports.iter().enumerate() {
                    if !port.active {
                        slot = Some(i);
                        break;
                    }
                }
                let slot = match slot {
                    Some(v) => v,
                    None => return -1,
                };
                let port = &mut self.ports[slot];
                port.active = true;
                port.owner_pid = pid;
                port.owner_uid = uid;
                port.flags = req.flags;
                store_field(&mut port.name, chosen);
                store_field(&mut port.schema, schema);
                port.head = 0;
                port.tail = 0;
                port.count = 0;
                port.rx_msgs = 0;
                port.tx_msgs = 0;
                port.drops = 0;
                write_u32(slot_out, slot as u32);
                encode_handle(port.gen, slot) as i64
            }
            K_SLIP_OP_CONNECT => {
                if name.is_empty() || !valid_name_bytes(name) {
                    return -1;
                }
                for (slot, port) in self.ports.iter().enumerate() {
                    if port.active && cstr_or_empty(&port.name) == name {
                        if !visible(port, uid) {
                            return -1;
                        }
                        write_u32(slot_out, slot as u32);
                        return encode_handle(port.gen, slot) as i64;
                    }
                }
                -1
            }
            _ => -1,
        }
    }

    fn send_msg(
        &mut self,
        handle: u32,
        req: &SlipSendReq,
        data: *const u8,
        pid: i32,
        uid: u32,
        slot_out: *mut u32,
    ) -> i64 {
        if req.kind < K_SLIP_TEXT
            || req.kind > K_SLIP_REPLY
            || req.size as usize > K_SLIP_MAX_PAYLOAD
        {
            return -1;
        }
        if req.size != 0 && data.is_null() {
            return -1;
        }
        let verb = match field_bytes(&req.verb) {
            Ok(v) => v,
            Err(()) => return -1,
        };
        if verb.len() >= K_SLIP_VERB_MAX {
            return -1;
        }
        if req.reply_handle != 0 {
            let reply_slot = match resolve(self, req.reply_handle) {
                Some(v) => v,
                None => return -1,
            };
            if self.ports[reply_slot].owner_pid != pid {
                return -1;
            }
        }
        let slot = match resolve(self, handle) {
            Some(v) => v,
            None => return -1,
        };
        write_u32(slot_out, slot as u32);
        if !visible(&self.ports[slot], uid) {
            return -1;
        }
        let port = &mut self.ports[slot];
        if port.count == K_SLIP_QUEUE_DEPTH {
            port.drops = port.drops.wrapping_add(1);
            return -2;
        }

        let qpos = port.tail;
        let msg = &mut port.queue[qpos];
        msg.hdr.seq = self.next_seq;
        self.next_seq = self.next_seq.wrapping_add(1);
        if self.next_seq == 0 {
            self.next_seq = 1;
        }
        msg.hdr.msg_id = self.next_msg_id;
        self.next_msg_id = bump_id(self.next_msg_id);
        msg.hdr.reply_handle = req.reply_handle;
        msg.hdr.sender_pid = pid;
        msg.hdr.sender_uid = uid;
        msg.hdr.kind = req.kind;
        msg.hdr.size = req.size;
        msg.hdr.verb = [0; K_SLIP_VERB_MAX];
        msg.hdr.verb[..verb.len()].copy_from_slice(verb);
        if req.size != 0 {
            // SAFETY: the C ABI contract requires `data` to be readable for
            // `req.size` bytes, the payload destination is valid for 2048
            // bytes, `req.size <= 2048` was checked above, and the ranges do
            // not overlap because one side is kernel-owned queue storage.
            unsafe {
                core::ptr::copy_nonoverlapping(data, msg.payload.as_mut_ptr(), req.size as usize);
            }
        }
        port.tail = (port.tail + 1) % K_SLIP_QUEUE_DEPTH;
        port.count += 1;
        port.tx_msgs = port.tx_msgs.wrapping_add(1);
        msg.hdr.msg_id as i64
    }

    fn try_recv_msg(
        &mut self,
        handle: u32,
        buf: *mut u8,
        bufsz: u32,
        hdr_out: *mut SlipMsgHdr,
        pid: i32,
        slot_out: *mut u32,
    ) -> i64 {
        let slot = match resolve(self, handle) {
            Some(v) => v,
            None => return -1,
        };
        write_u32(slot_out, slot as u32);
        let port = &mut self.ports[slot];
        if port.owner_pid != pid {
            return -1;
        }
        if port.count == 0 {
            return -2;
        }
        if bufsz != 0 && buf.is_null() {
            return -1;
        }
        let qpos = port.head;
        let msg = &port.queue[qpos];
        let hdr = msg.hdr;
        let copied = core::cmp::min(hdr.size, bufsz) as usize;
        if copied != 0 {
            // SAFETY: `copied <= bufsz`, the ABI contract requires `buf` to be
            // writable for `bufsz` bytes, and the payload source is valid queue
            // storage that does not overlap the caller-provided destination.
            unsafe { core::ptr::copy_nonoverlapping(msg.payload.as_ptr(), buf, copied) };
        }
        if !hdr_out.is_null() {
            // SAFETY: the ABI contract requires `hdr_out` to be null or valid for
            // one SlipMsgHdr; this branch is only taken when it is non-null.
            unsafe { *hdr_out = hdr };
        }
        port.head = (port.head + 1) % K_SLIP_QUEUE_DEPTH;
        port.count -= 1;
        port.rx_msgs = port.rx_msgs.wrapping_add(1);
        copied as i64
    }

    fn close_port(&mut self, handle: u32, pid: i32, uid: u32, slot_out: *mut u32) -> i64 {
        let slot = match resolve(self, handle) {
            Some(v) => v,
            None => return -1,
        };
        write_u32(slot_out, slot as u32);
        let port = &mut self.ports[slot];
        if port.owner_pid == pid {
            deactivate(port);
            return 1;
        }
        if visible(port, uid) {
            0
        } else {
            -1
        }
    }

    fn list_port(&self, index: u32, uid: u32, out: *mut SlipPortInfo) -> i64 {
        if out.is_null() {
            return -1;
        }
        let mut seen = 0u32;
        for (slot, port) in self.ports.iter().enumerate() {
            if !port.active || !visible(port, uid) {
                continue;
            }
            if seen == index {
                let info = SlipPortInfo {
                    handle: encode_handle(port.gen, slot),
                    owner_pid: port.owner_pid,
                    owner_uid: port.owner_uid,
                    flags: port.flags,
                    queued: port.count as u32,
                    rx_msgs: port.rx_msgs,
                    tx_msgs: port.tx_msgs,
                    drops: port.drops,
                    name: port.name,
                    schema: port.schema,
                };
                // SAFETY: slip_rs_list returns before here when `out` is null,
                // and the ABI contract requires it to point to one writable
                // SlipPortInfo.
                unsafe { *out = info };
                return 0;
            }
            seen += 1;
        }
        -1
    }

    fn cleanup_pid(&mut self, pid: i32, closed_out: *mut u32, max_out: usize) -> i64 {
        let mut count = 0i64;
        for (slot, port) in self.ports.iter_mut().enumerate() {
            if !port.active || port.owner_pid != pid {
                continue;
            }
            deactivate(port);
            if !closed_out.is_null() && (count as usize) < max_out {
                // SAFETY: the ABI contract requires `closed_out` to be valid
                // for `max_out` u32 entries when non-null, and this write is
                // bounded by `max_out`.
                unsafe { *closed_out.add(count as usize) = slot as u32 };
            }
            count += 1;
        }
        count
    }

    fn snapshot_krec(&self, out: &mut [u8], uid: u32) -> usize {
        let mut pos = 0usize;
        write_bytes(out, &mut pos,
                    b"@krec handle:hex name:str schema:str owner_pid:int uid:int queued:int rx:int tx:int drops:int\n");
        for (slot, port) in self.ports.iter().enumerate() {
            if !port.active || !visible(port, uid) {
                continue;
            }
            write_hex(out, &mut pos, encode_handle(port.gen, slot) as u64);
            write_byte(out, &mut pos, b'\t');
            write_sanitized(out, &mut pos, cstr_or_empty(&port.name));
            write_byte(out, &mut pos, b'\t');
            let schema = cstr_or_empty(&port.schema);
            if schema.is_empty() {
                write_byte(out, &mut pos, b'-');
            } else {
                write_sanitized(out, &mut pos, schema);
            }
            write_byte(out, &mut pos, b'\t');
            write_i64_dec(out, &mut pos, port.owner_pid as i64);
            write_byte(out, &mut pos, b'\t');
            write_u64_dec(out, &mut pos, port.owner_uid as u64);
            write_byte(out, &mut pos, b'\t');
            write_u64_dec(out, &mut pos, port.count as u64);
            write_byte(out, &mut pos, b'\t');
            write_u64_dec(out, &mut pos, port.rx_msgs as u64);
            write_byte(out, &mut pos, b'\t');
            write_u64_dec(out, &mut pos, port.tx_msgs as u64);
            write_byte(out, &mut pos, b'\t');
            write_u64_dec(out, &mut pos, port.drops as u64);
            write_byte(out, &mut pos, b'\n');
        }
        if !out.is_empty() {
            let end = core::cmp::min(pos, out.len() - 1);
            out[end] = 0;
            end
        } else {
            0
        }
    }
}

fn deactivate(port: &mut Port) {
    port.active = false;
    port.owner_pid = 0;
    port.owner_uid = 0;
    port.flags = 0;
    port.name = [0; K_SLIP_NAME_MAX];
    port.schema = [0; K_SLIP_SCHEMA_MAX];
    port.head = 0;
    port.tail = 0;
    port.count = 0;
    port.rx_msgs = 0;
    port.tx_msgs = 0;
    port.drops = 0;
    port.gen = bump_gen(port.gen);
}

#[no_mangle]
/// Initializes or resets the global Slipstream bus.
pub extern "C" fn slip_rs_init() {
    bus().reset();
}

#[no_mangle]
/// Opens or binds a Slipstream port.
///
/// # Safety
///
/// `req` must be null or point to a readable `SlipOpenReq`. `slot_out` must
/// be null or point to a writable `u32`. The caller must serialize access to
/// the global bus.
pub unsafe extern "C" fn slip_rs_open(
    req: *const SlipOpenReq,
    pid: i32,
    uid: u32,
    slot_out: *mut u32,
) -> i64 {
    if req.is_null() {
        return -1;
    }
    // SAFETY: `req` was checked non-null and the caller must supply a valid
    // readable SlipOpenReq for the duration of the call.
    bus().open_port(unsafe { &*req }, pid, uid, slot_out)
}

#[no_mangle]
/// Sends a message through a Slipstream handle.
///
/// # Safety
///
/// `req` must be null or point to a readable `SlipSendReq`. When the payload
/// size is non-zero, `data` must be readable for that many bytes. `slot_out`
/// must be null or point to a writable `u32`.
pub unsafe extern "C" fn slip_rs_send(
    handle: u32,
    req: *const SlipSendReq,
    data: *const u8,
    pid: i32,
    uid: u32,
    slot_out: *mut u32,
) -> i64 {
    if req.is_null() {
        return -1;
    }
    // SAFETY: `req` was checked non-null and the caller must supply a valid
    // readable SlipSendReq for the duration of the call.
    bus().send_msg(handle, unsafe { &*req }, data, pid, uid, slot_out)
}

#[no_mangle]
/// Receives the next queued message without blocking.
///
/// # Safety
///
/// `buf` must be writable for `bufsz` bytes when `bufsz` is non-zero.
/// `hdr_out` and `slot_out` must be null or valid writable output pointers.
pub unsafe extern "C" fn slip_rs_try_recv(
    handle: u32,
    buf: *mut u8,
    bufsz: u32,
    hdr_out: *mut SlipMsgHdr,
    pid: i32,
    slot_out: *mut u32,
) -> i64 {
    bus().try_recv_msg(handle, buf, bufsz, hdr_out, pid, slot_out)
}

#[no_mangle]
/// Closes or disconnects a Slipstream handle.
///
/// # Safety
///
/// `slot_out` must be null or point to a writable `u32`. The caller must
/// serialize access to the global bus.
pub unsafe extern "C" fn slip_rs_close(handle: u32, pid: i32, uid: u32, slot_out: *mut u32) -> i64 {
    bus().close_port(handle, pid, uid, slot_out)
}

#[no_mangle]
/// Lists active Slipstream ports visible to a UID.
///
/// # Safety
///
/// `out` must be null or point to a writable `SlipPortInfo`. The caller must
/// serialize access to the global bus.
pub unsafe extern "C" fn slip_rs_list(index: u32, uid: u32, out: *mut SlipPortInfo) -> i64 {
    bus().list_port(index, uid, out)
}

#[no_mangle]
/// Closes every Slipstream port owned by a process.
///
/// # Safety
///
/// When non-null, `closed_out` must be writable for `max_out` `u32` entries.
/// The caller must serialize access to the global bus.
pub unsafe extern "C" fn slip_rs_cleanup_pid(
    pid: i32,
    closed_out: *mut u32,
    max_out: usize,
) -> i64 {
    bus().cleanup_pid(pid, closed_out, max_out)
}

#[no_mangle]
/// Renders the visible port table as a `@krec` snapshot.
///
/// # Safety
///
/// `buf` must be writable for `cap` bytes when non-null. The caller must
/// serialize access to the global bus.
pub unsafe extern "C" fn slip_rs_snapshot_krec(buf: *mut u8, cap: usize, uid: u32) -> i64 {
    if buf.is_null() || cap == 0 {
        return 0;
    }
    // SAFETY: the caller must provide a writable buffer of `cap` bytes; this
    // function checked that the pointer is non-null and cap is non-zero.
    let out = unsafe { core::slice::from_raw_parts_mut(buf, cap) };
    bus().snapshot_krec(out, uid) as i64
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::{Mutex, MutexGuard};

    static TEST_LOCK: Mutex<()> = Mutex::new(());

    fn reset() -> MutexGuard<'static, ()> {
        let guard = TEST_LOCK.lock().unwrap();
        slip_rs_init();
        guard
    }

    fn arr<const N: usize>(s: &str) -> [u8; N] {
        assert!(s.len() < N);
        let mut out = [0u8; N];
        out[..s.len()].copy_from_slice(s.as_bytes());
        out
    }

    fn open_req(op: u32, flags: u32, name: &str, schema: &str) -> SlipOpenReq {
        SlipOpenReq {
            op,
            flags,
            name: arr(name),
            schema: arr(schema),
        }
    }

    fn send_req(kind: u32, reply: u32, payload: &[u8], verb: &str) -> SlipSendReq {
        SlipSendReq {
            kind,
            reply_handle: reply,
            size: payload.len() as u32,
            _pad: 0,
            data: payload.as_ptr() as u64,
            verb: arr(verb),
        }
    }

    unsafe fn open(o: &SlipOpenReq, pid: i32, uid: u32) -> (i64, u32) {
        let mut slot = u32::MAX;
        // SAFETY: `o` is a valid test-owned request and `slot` is a valid
        // writable output object for the duration of the call.
        let rc = unsafe { slip_rs_open(o, pid, uid, &mut slot) };
        (rc, slot)
    }

    unsafe fn send(h: u32, s: &SlipSendReq, payload: &[u8], pid: i32, uid: u32) -> i64 {
        let mut slot = 0u32;
        // SAFETY: `s` is a valid test-owned request, `payload` is readable
        // for its length, and `slot` is a valid writable output object.
        unsafe { slip_rs_send(h, s, payload.as_ptr(), pid, uid, &mut slot) }
    }

    unsafe fn recv(h: u32, pid: i32) -> (i64, SlipMsgHdr, [u8; K_SLIP_MAX_PAYLOAD]) {
        // SAFETY: SlipMsgHdr is a plain-old-data `repr(C)` struct in which
        // an all-zero bit pattern is valid.
        let mut hdr = unsafe { core::mem::zeroed::<SlipMsgHdr>() };
        let mut payload = [0u8; K_SLIP_MAX_PAYLOAD];
        let mut slot = 0u32;
        // SAFETY: `payload` and `hdr` are valid test-owned output buffers
        // whose sizes are passed explicitly to the FFI function.
        let rc = unsafe {
            slip_rs_try_recv(
                h,
                payload.as_mut_ptr(),
                payload.len() as u32,
                &mut hdr,
                pid,
                &mut slot,
            )
        };
        (rc, hdr, payload)
    }

    #[test]
    fn bind_connect_send_recv_fifo() {
        let _g = reset();
        // SAFETY: the test owns every request, output object, and payload
        // buffer for the duration of the FFI call, and TEST_LOCK serializes
        // access to the global bus.
        unsafe {
            let bind = open_req(K_SLIP_OP_BIND, K_SLIP_FLAG_PUBLIC, "svc/test", "text/plain");
            let (owner, slot) = open(&bind, 10, 100);
            assert!(owner > 0 && slot < 24);
            let conn = open_req(K_SLIP_OP_CONNECT, 0, "svc/test", "");
            let (peer, peer_slot) = open(&conn, 20, 200);
            assert_eq!(peer, owner);
            assert_eq!(peer_slot, slot);

            let one = b"one";
            let two = b"two";
            let r1 = send_req(K_SLIP_TEXT, 0, one, "put");
            let r2 = send_req(K_SLIP_JSON, 0, two, "put");
            let id1 = send(peer as u32, &r1, one, 20, 200);
            let id2 = send(peer as u32, &r2, two, 20, 200);
            assert!(id1 > 0 && id2 > id1);

            let (n1, h1, p1) = recv(owner as u32, 10);
            assert_eq!(n1, 3);
            assert_eq!(&p1[..3], one);
            assert_eq!(h1.sender_pid, 20);
            assert_eq!(h1.sender_uid, 200);
            assert_eq!(h1.kind, K_SLIP_TEXT);
            assert_eq!(&h1.verb[..3], b"put");
            let (n2, h2, p2) = recv(owner as u32, 10);
            assert_eq!(n2, 3);
            assert_eq!(&p2[..3], two);
            assert_eq!(h2.kind, K_SLIP_JSON);
            assert!(h2.seq > h1.seq);
            let (empty, _, _) = recv(owner as u32, 10);
            assert_eq!(empty, -2);
        }
    }

    #[test]
    fn queue_full_increments_drops() {
        let _g = reset();
        // SAFETY: the test owns every request, output object, and payload
        // buffer for the duration of the FFI call, and TEST_LOCK serializes
        // access to the global bus.
        unsafe {
            let bind = open_req(K_SLIP_OP_BIND, K_SLIP_FLAG_PUBLIC, "svc/full", "");
            let (h, _) = open(&bind, 10, 100);
            let payload = b"x";
            let req = send_req(K_SLIP_BIN, 0, payload, "put");
            for _ in 0..K_SLIP_QUEUE_DEPTH {
                assert!(send(h as u32, &req, payload, 10, 100) > 0);
            }
            assert_eq!(send(h as u32, &req, payload, 10, 100), -2);
            let mut info = core::mem::zeroed::<SlipPortInfo>();
            assert_eq!(slip_rs_list(0, 100, &mut info), 0);
            assert_eq!(info.queued, 16);
            assert_eq!(info.drops, 1);
            assert_eq!(info.tx_msgs, 16);
        }
    }

    #[test]
    fn anonymous_reply_and_spoof_rejection() {
        let _g = reset();
        // SAFETY: the test owns every request, output object, and payload
        // buffer for the duration of the FFI call, and TEST_LOCK serializes
        // access to the global bus.
        unsafe {
            let anon = open_req(K_SLIP_OP_BIND, 0, "", "");
            let (reply, _) = open(&anon, 10, 100);
            assert!(reply > 0);
            let victim_req = open_req(K_SLIP_OP_BIND, 0, "svc/victim", "");
            let (victim, _) = open(&victim_req, 99, 100);
            let svc_req = open_req(K_SLIP_OP_BIND, K_SLIP_FLAG_PUBLIC, "svc/r", "");
            let (svc, _) = open(&svc_req, 10, 100);

            let payload = b"call";
            let bad = send_req(K_SLIP_CMD, victim as u32, payload, "run");
            assert_eq!(send(svc as u32, &bad, payload, 10, 100), -1);
            let good = send_req(K_SLIP_CMD, reply as u32, payload, "run");
            assert!(send(svc as u32, &good, payload, 10, 100) > 0);

            let mut info = core::mem::zeroed::<SlipPortInfo>();
            let mut anon_seen = false;
            for i in 0..8 {
                if slip_rs_list(i, 100, &mut info) < 0 {
                    break;
                }
                let len = info.name.iter().position(|&c| c == 0).unwrap();
                if core::str::from_utf8(&info.name[..len])
                    .unwrap()
                    .starts_with("anon/10/")
                {
                    anon_seen = true;
                }
            }
            assert!(anon_seen);
        }
    }

    #[test]
    fn generation_rejects_stale_handle() {
        let _g = reset();
        // SAFETY: the test owns every request, output object, and payload
        // buffer for the duration of the FFI call, and TEST_LOCK serializes
        // access to the global bus.
        unsafe {
            let bind = open_req(K_SLIP_OP_BIND, K_SLIP_FLAG_PUBLIC, "svc/gen", "");
            let (old, slot) = open(&bind, 10, 100);
            assert!(old > 0);
            let mut close_slot = 0u32;
            assert_eq!(slip_rs_close(old as u32, 10, 100, &mut close_slot), 1);
            let (new, new_slot) = open(&bind, 10, 100);
            assert!(new > 0 && new != old);
            assert_eq!(slot, new_slot);
            let payload = b"x";
            let req = send_req(K_SLIP_TEXT, 0, payload, "put");
            assert_eq!(send(old as u32, &req, payload, 10, 100), -1);
            assert!(send(new as u32, &req, payload, 10, 100) > 0);
        }
    }

    #[test]
    fn uid_isolation_public_private_and_root() {
        let _g = reset();
        // SAFETY: the test owns every request, output object, and payload
        // buffer for the duration of the FFI call, and TEST_LOCK serializes
        // access to the global bus.
        unsafe {
            let private = open_req(K_SLIP_OP_BIND, K_SLIP_FLAG_SAME_UID, "svc/private", "");
            let (hp, _) = open(&private, 10, 100);
            assert!(hp > 0);
            let conn = open_req(K_SLIP_OP_CONNECT, 0, "svc/private", "");
            assert!(open(&conn, 20, 200).0 < 0);
            assert!(open(&conn, 20, 100).0 > 0);
            assert!(open(&conn, 20, 0).0 > 0);

            let public = open_req(K_SLIP_OP_BIND, K_SLIP_FLAG_PUBLIC, "svc/public", "");
            assert!(open(&public, 30, 100).0 > 0);
            let conn_pub = open_req(K_SLIP_OP_CONNECT, 0, "svc/public", "");
            assert!(open(&conn_pub, 20, 200).0 > 0);

            let mut info = core::mem::zeroed::<SlipPortInfo>();
            assert_eq!(slip_rs_list(0, 200, &mut info), 0);
            let len = info.name.iter().position(|&c| c == 0).unwrap();
            assert_eq!(&info.name[..len], b"svc/public");
            assert_eq!(slip_rs_list(1, 200, &mut info), -1);
            assert_eq!(slip_rs_list(1, 0, &mut info), 0);
        }
    }

    #[test]
    fn close_peer_owner_and_cleanup_pid() {
        let _g = reset();
        // SAFETY: the test owns every request, output object, and payload
        // buffer for the duration of the FFI call, and TEST_LOCK serializes
        // access to the global bus.
        unsafe {
            let bind = open_req(K_SLIP_OP_BIND, K_SLIP_FLAG_PUBLIC, "svc/close", "");
            let (h, _) = open(&bind, 10, 100);
            let mut slot = 0u32;
            assert_eq!(slip_rs_close(h as u32, 20, 200, &mut slot), 0);
            assert_eq!(slip_rs_close(h as u32, 10, 100, &mut slot), 1);
            assert_eq!(slip_rs_close(h as u32, 10, 100, &mut slot), -1);

            let a = open_req(K_SLIP_OP_BIND, 0, "svc/a", "");
            let b = open_req(K_SLIP_OP_BIND, 0, "svc/b", "");
            assert!(open(&a, 44, 100).0 > 0);
            assert!(open(&b, 44, 100).0 > 0);
            assert!(open(&open_req(K_SLIP_OP_BIND, 0, "svc/c", ""), 45, 100).0 > 0);
            let mut closed = [0u32; K_SLIP_MAX_PORTS];
            assert_eq!(
                slip_rs_cleanup_pid(44, closed.as_mut_ptr(), closed.len()),
                2
            );
            assert!(closed[..2].iter().all(|&s| s < 24));
            assert_eq!(
                slip_rs_cleanup_pid(44, closed.as_mut_ptr(), closed.len()),
                0
            );
            let mut info = core::mem::zeroed::<SlipPortInfo>();
            assert_eq!(slip_rs_list(0, 0, &mut info), 0);
            let len = info.name.iter().position(|&c| c == 0).unwrap();
            assert_eq!(&info.name[..len], b"svc/c");
            assert_eq!(slip_rs_list(1, 0, &mut info), -1);
        }
    }

    #[test]
    fn validation_and_truncated_recv() {
        let _g = reset();
        // SAFETY: the test owns every request, output object, and payload
        // buffer for the duration of the FFI call, and TEST_LOCK serializes
        // access to the global bus.
        unsafe {
            assert!(open(&open_req(K_SLIP_OP_BIND, 0, "bad space", ""), 1, 0).0 < 0);
            assert!(open(&open_req(K_SLIP_OP_BIND, 2, "svc/flags", ""), 1, 0).0 < 0);
            assert!(open(&open_req(99, 0, "svc/op", ""), 1, 0).0 < 0);
            let (h, _) = open(&open_req(K_SLIP_OP_BIND, 0, "svc/trunc", ""), 1, 0);
            let payload = b"abcdef";
            let req = send_req(K_SLIP_TEXT, 0, payload, "put");
            assert!(send(h as u32, &req, payload, 1, 0) > 0);
            let mut hdr = core::mem::zeroed::<SlipMsgHdr>();
            let mut small = [0u8; 3];
            let mut slot = 0u32;
            assert_eq!(
                slip_rs_try_recv(h as u32, small.as_mut_ptr(), 3, &mut hdr, 1, &mut slot),
                3
            );
            assert_eq!(&small, b"abc");
            assert_eq!(hdr.size, 6);
        }
    }

    #[test]
    fn krec_snapshot_format_and_visibility() {
        let _g = reset();
        // SAFETY: the test owns every request, output object, and payload
        // buffer for the duration of the FFI call, and TEST_LOCK serializes
        // access to the global bus.
        unsafe {
            let schema = "schema with space";
            assert!(open(&open_req(K_SLIP_OP_BIND, 0, "svc/private", schema), 10, 100).0 > 0);
            assert!(
                open(
                    &open_req(K_SLIP_OP_BIND, K_SLIP_FLAG_PUBLIC, "svc/public", ""),
                    11,
                    100
                )
                .0 > 0
            );
            let mut buf = [0u8; 2048];
            let n = slip_rs_snapshot_krec(buf.as_mut_ptr(), buf.len(), 200);
            assert!(n > 0);
            let text = core::str::from_utf8(&buf[..n as usize]).unwrap();
            assert!(text.starts_with("@krec handle:hex name:str schema:str owner_pid:int uid:int queued:int rx:int tx:int drops:int\n"));
            assert!(text.contains("svc/public\t-\t11\t100\t0\t0\t0\t0\n"));
            assert!(!text.contains("svc/private"));
            let n0 = slip_rs_snapshot_krec(buf.as_mut_ptr(), buf.len(), 0);
            let all = core::str::from_utf8(&buf[..n0 as usize]).unwrap();
            assert!(all.contains("svc/private\tschema_with_space\t10\t100"));
            assert!(all.contains("0x"));
        }
    }

    #[test]
    fn snapshot_never_overflows_small_buffer() {
        let _g = reset();
        // SAFETY: the test owns every request, output object, and payload
        // buffer for the duration of the FFI call, and TEST_LOCK serializes
        // access to the global bus.
        unsafe {
            assert!(
                open(
                    &open_req(K_SLIP_OP_BIND, K_SLIP_FLAG_PUBLIC, "svc/small", ""),
                    1,
                    0
                )
                .0 > 0
            );
            for cap in [1usize, 2, 8, 32, 96] {
                let mut buf = [0xffu8; 128];
                let n = slip_rs_snapshot_krec(buf.as_mut_ptr(), cap, 0);
                assert!(n <= cap as i64);
                assert_eq!(buf[cap - 1], 0);
            }
        }
    }
}
