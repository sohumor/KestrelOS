//! Explicit-state HTTP/2 client connection machine.
//!
//! This module is deliberately synchronous and allocation-capped.  Bytes are
//! fed in with [`Connection::input`], outbound bytes are drained with
//! [`Connection::write_output`], and stream data is consumed explicitly.  No
//! function recursively descends frames, header blocks, or stream state.

use alloc::vec::Vec;

use crate::frame::*;
use crate::hpack::{self, Header, HeaderRef};

pub const MAX_STREAMS: usize = 8;
pub const MAX_INPUT_BUFFER: usize = 64 * 1024;
pub const MAX_OUTPUT_BUFFER: usize = 256 * 1024;
pub const MAX_BODY_PENDING: usize = 64 * 1024;
pub const MAX_REQUEST_BODY: usize = 1024 * 1024;
pub const MAX_INTERIM_RESPONSES: usize = 8;
pub const MAX_CONTINUATION_FRAMES: usize = 64;
pub const CLIENT_PREFACE: &[u8] = b"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";

pub const STREAM_F_HEADERS: u32 = 0x01;
pub const STREAM_F_COMPLETE: u32 = 0x02;
pub const STREAM_F_FAILED: u32 = 0x04;
pub const STREAM_F_RESET: u32 = 0x08;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ConnError {
    Invalid(&'static str),
    NoMemory,
    Protocol(&'static str),
    Compression(&'static str),
    FlowControl(&'static str),
    FrameSize(&'static str),
    Capacity(&'static str),
    GoAway(u32),
    Closed,
}

impl ConnError {
    pub fn message(self) -> &'static str {
        match self {
            Self::Invalid(m)
            | Self::Protocol(m)
            | Self::Compression(m)
            | Self::FlowControl(m)
            | Self::FrameSize(m)
            | Self::Capacity(m) => m,
            Self::NoMemory => "out of memory in the HTTP/2 connection",
            Self::GoAway(_) => "the server sent GOAWAY",
            Self::Closed => "the HTTP/2 connection is closed",
        }
    }

    pub fn h2_code(self) -> u32 {
        match self {
            Self::Protocol(_) => ERR_PROTOCOL_ERROR,
            Self::Compression(_) => ERR_COMPRESSION_ERROR,
            Self::FlowControl(_) => ERR_FLOW_CONTROL_ERROR,
            Self::FrameSize(_) => ERR_FRAME_SIZE_ERROR,
            Self::Capacity(_) | Self::NoMemory => ERR_INTERNAL_ERROR,
            Self::GoAway(code) => code,
            Self::Invalid(_) | Self::Closed => ERR_PROTOCOL_ERROR,
        }
    }
}

impl From<hpack::HpackError> for ConnError {
    fn from(value: hpack::HpackError) -> Self {
        match value {
            hpack::HpackError::NoMemory => Self::NoMemory,
            other => Self::Compression(other.message()),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum StreamState {
    Open,
    HalfClosedLocal,
    HalfClosedRemote,
    Closed,
}

impl StreamState {
    fn local_end(&mut self) {
        *self = match *self {
            Self::Open => Self::HalfClosedLocal,
            Self::HalfClosedRemote => Self::Closed,
            other => other,
        };
    }

    fn remote_end(&mut self) {
        *self = match *self {
            Self::Open => Self::HalfClosedRemote,
            Self::HalfClosedLocal => Self::Closed,
            other => other,
        };
    }
}

struct Stream {
    id: u32,
    state: StreamState,
    method: Vec<u8>,
    status: Option<u16>,
    headers_ready: bool,
    final_headers_seen: bool,
    interim_count: usize,
    header_out: Vec<u8>,
    body_pending: Vec<u8>,
    body_pos: usize,
    body_total: u64,
    content_length: Option<u64>,
    response_complete: bool,
    failed: bool,
    fail_code: u32,
    fail_reason: &'static str,
    reset_received: bool,
    recv_window: i64,
    send_window: i64,
    out_body: Vec<u8>,
    out_pos: usize,
}

impl Stream {
    fn new(id: u32, method: &[u8], initial_window: i64) -> Result<Self, ConnError> {
        let mut m = Vec::new();
        m.try_reserve_exact(method.len())
            .map_err(|_| ConnError::NoMemory)?;
        m.extend_from_slice(method);
        Ok(Self {
            id,
            state: StreamState::Open,
            method: m,
            status: None,
            headers_ready: false,
            final_headers_seen: false,
            interim_count: 0,
            header_out: Vec::new(),
            body_pending: Vec::new(),
            body_pos: 0,
            body_total: 0,
            content_length: None,
            response_complete: false,
            failed: false,
            fail_code: 0,
            fail_reason: "",
            reset_received: false,
            recv_window: DEFAULT_WINDOW_SIZE,
            send_window: initial_window,
            out_body: Vec::new(),
            out_pos: 0,
        })
    }

    fn pending_len(&self) -> usize {
        self.body_pending.len().saturating_sub(self.body_pos)
    }

    fn outbound_remaining(&self) -> usize {
        self.out_body.len().saturating_sub(self.out_pos)
    }
}

struct Continuation {
    stream_id: u32,
    end_stream: bool,
    block: Vec<u8>,
    frames: usize,
}

#[derive(Clone, Copy)]
struct PeerSettings {
    initial_window: i64,
    max_frame_size: u32,
    max_concurrent_streams: u32,
}

struct HeaderValidation {
    status: Option<u16>,
    content_length: Option<u64>,
}

fn valid_field_name(name: &[u8], pseudo: bool) -> bool {
    if name.is_empty() {
        return false;
    }
    let start = usize::from(pseudo && name[0] == b':');
    if pseudo && (start != 1 || name.len() == 1) {
        return false;
    }
    for (i, &b) in name.iter().enumerate() {
        if i == 0 && pseudo && b == b':' {
            continue;
        }
        let ok = matches!(b,
            b'a'..=b'z' | b'0'..=b'9' | b'!' | b'#' | b'$' | b'%' | b'&' |
            b'\'' | b'*' | b'+' | b'-' | b'.' | b'^' | b'_' | b'|' | b'~');
        if !ok {
            return false;
        }
    }
    true
}

fn valid_field_value(value: &[u8]) -> bool {
    !value.iter().any(|&b| b == 0 || b == b'\r' || b == b'\n')
}

fn parse_u64_decimal(value: &[u8]) -> Option<u64> {
    if value.is_empty() {
        return None;
    }
    let mut out = 0u64;
    for &b in value {
        if !b.is_ascii_digit() {
            return None;
        }
        out = out.checked_mul(10)?.checked_add((b - b'0') as u64)?;
    }
    Some(out)
}

fn parse_status(value: &[u8]) -> Option<u16> {
    if value.len() != 3 || !value.iter().all(u8::is_ascii_digit) {
        return None;
    }
    let v = ((value[0] - b'0') as u16) * 100
        + ((value[1] - b'0') as u16) * 10
        + (value[2] - b'0') as u16;
    if (100..=599).contains(&v) {
        Some(v)
    } else {
        None
    }
}

fn connection_specific(name: &[u8]) -> bool {
    matches!(
        name,
        b"connection" | b"keep-alive" | b"proxy-connection" | b"transfer-encoding" | b"upgrade"
    )
}

fn validate_response_headers(
    headers: &[Header],
    trailers: bool,
) -> Result<HeaderValidation, &'static str> {
    let mut seen_regular = false;
    let mut status = None;
    let mut content_length = None;

    for h in headers {
        let pseudo = h.name.first() == Some(&b':');
        if pseudo {
            if trailers {
                return Err("pseudo-header field in trailers");
            }
            if seen_regular {
                return Err("pseudo-header field after a regular field");
            }
            if h.name != b":status" {
                return Err("non-status pseudo-header field in a response");
            }
            if status.is_some() {
                return Err("duplicate :status pseudo-header field");
            }
            if !valid_field_name(&h.name, true) || !valid_field_value(&h.value) {
                return Err("invalid response field syntax");
            }
            status = Some(parse_status(&h.value).ok_or("invalid :status value")?);
            continue;
        }

        seen_regular = true;
        if !valid_field_name(&h.name, false) || !valid_field_value(&h.value) {
            return Err("invalid response field syntax");
        }
        if connection_specific(&h.name) {
            return Err("connection-specific field in HTTP/2 response");
        }
        if h.name == b"te" && h.value != b"trailers" {
            return Err("invalid te field in HTTP/2 response");
        }
        if h.name == b"content-length" {
            let v = parse_u64_decimal(&h.value).ok_or("invalid content-length value")?;
            if let Some(old) = content_length {
                if old != v {
                    return Err("conflicting content-length fields");
                }
            } else {
                content_length = Some(v);
            }
        }
    }

    if !trailers && status.is_none() {
        return Err("response is missing :status");
    }
    Ok(HeaderValidation {
        status,
        content_length,
    })
}

fn validate_outbound_regular(name: &[u8], value: &[u8]) -> Result<(), ConnError> {
    if name.first() == Some(&b':') {
        return Err(ConnError::Invalid("extra pseudo-headers are not accepted"));
    }
    if !valid_field_name(name, false) || !valid_field_value(value) {
        return Err(ConnError::Invalid("invalid outbound header syntax"));
    }
    if connection_specific(name) {
        return Err(ConnError::Invalid(
            "connection-specific headers cannot be sent in HTTP/2",
        ));
    }
    if name == b"te" && value != b"trailers" {
        return Err(ConnError::Invalid("only `te: trailers` is valid in HTTP/2"));
    }
    Ok(())
}

/// One client-side HTTP/2 connection.
pub struct Connection {
    inbuf: Vec<u8>,
    outbuf: Vec<u8>,
    out_pos: usize,
    decoder: hpack::Decoder,
    streams: Vec<Stream>,
    next_stream_id: u32,
    continuation: Option<Continuation>,
    peer: PeerSettings,
    conn_send_window: i64,
    conn_recv_window: i64,
    fatal: Option<ConnError>,
    goaway: bool,
    goaway_last_stream: u32,
    goaway_error: u32,
    goaway_sent: bool,
    settings_received: bool,
}

impl Connection {
    /// Create a connection and queue the client preface plus conservative
    /// initial SETTINGS (push disabled, bounded table/list sizes).
    pub fn new() -> Result<Self, ConnError> {
        let mut outbuf = Vec::new();
        outbuf.try_reserve(128).map_err(|_| ConnError::NoMemory)?;
        outbuf.extend_from_slice(CLIENT_PREFACE);

        // SETTINGS_HEADER_TABLE_SIZE=4096, ENABLE_PUSH=0,
        // INITIAL_WINDOW_SIZE=65535, MAX_HEADER_LIST_SIZE=16384.
        let payload = [
            0x00,
            SETTINGS_HEADER_TABLE_SIZE as u8,
            0x00,
            0x00,
            0x10,
            0x00, // 4096
            0x00,
            SETTINGS_ENABLE_PUSH as u8,
            0x00,
            0x00,
            0x00,
            0x00, // 0
            0x00,
            SETTINGS_INITIAL_WINDOW_SIZE as u8,
            0x00,
            0x00,
            0xff,
            0xff, // 65535
            0x00,
            SETTINGS_MAX_HEADER_LIST_SIZE as u8,
            0x00,
            0x00,
            0x40,
            0x00, // 16384
        ];
        write_frame(&mut outbuf, FRAME_SETTINGS, 0, 0, &payload)
            .map_err(|_| ConnError::Capacity("initial SETTINGS frame is too large"))?;

        Ok(Self {
            inbuf: Vec::new(),
            outbuf,
            out_pos: 0,
            decoder: hpack::Decoder::new(hpack::DEFAULT_TABLE_CAP),
            streams: Vec::new(),
            next_stream_id: 1,
            continuation: None,
            peer: PeerSettings {
                initial_window: DEFAULT_WINDOW_SIZE,
                max_frame_size: DEFAULT_MAX_FRAME_SIZE,
                max_concurrent_streams: u32::MAX,
            },
            conn_send_window: DEFAULT_WINDOW_SIZE,
            conn_recv_window: DEFAULT_WINDOW_SIZE,
            fatal: None,
            goaway: false,
            goaway_last_stream: 0,
            goaway_error: 0,
            goaway_sent: false,
            settings_received: false,
        })
    }

    fn active_stream_count(&self) -> usize {
        self.streams
            .iter()
            .filter(|s| s.state != StreamState::Closed && !s.response_complete)
            .count()
    }

    fn stream_index(&self, id: u32) -> Option<usize> {
        self.streams.iter().position(|s| s.id == id)
    }

    fn compact_output(&mut self) {
        if self.out_pos == self.outbuf.len() {
            self.outbuf.clear();
            self.out_pos = 0;
        } else if self.out_pos >= 4096 {
            self.outbuf.drain(..self.out_pos);
            self.out_pos = 0;
        }
    }

    fn output_len(&self) -> usize {
        self.outbuf.len().saturating_sub(self.out_pos)
    }

    fn reserve_output(&mut self, additional: usize) -> Result<(), ConnError> {
        self.compact_output();
        if self.output_len().saturating_add(additional) > MAX_OUTPUT_BUFFER {
            return Err(ConnError::Capacity("HTTP/2 output queue is full"));
        }
        self.outbuf
            .try_reserve(additional)
            .map_err(|_| ConnError::NoMemory)
    }

    fn queue_frame(
        &mut self,
        ty: u8,
        flags: u8,
        stream_id: u32,
        payload: &[u8],
    ) -> Result<(), ConnError> {
        if payload.len() > MAX_FRAME_PAYLOAD as usize {
            return Err(ConnError::FrameSize("outbound frame is too large"));
        }
        self.reserve_output(FRAME_HEADER_LEN + payload.len())?;
        write_frame(&mut self.outbuf, ty, flags, stream_id, payload)
            .map_err(|_| ConnError::FrameSize("outbound frame is too large"))
    }

    fn queue_settings_ack(&mut self) -> Result<(), ConnError> {
        self.queue_frame(FRAME_SETTINGS, FLAG_ACK, 0, &[])
    }

    fn queue_window_update(&mut self, stream_id: u32, increment: u32) -> Result<(), ConnError> {
        if increment == 0 || increment > MAX_WINDOW_SIZE as u32 {
            return Err(ConnError::Invalid("invalid WINDOW_UPDATE increment"));
        }
        // WINDOW_UPDATE is how consumed receive credit is returned.  Keep the
        // local accounting in sync with the credit we are putting on the wire.
        if stream_id == 0 {
            self.conn_recv_window += increment as i64;
            if self.conn_recv_window > DEFAULT_WINDOW_SIZE {
                return Err(ConnError::FlowControl(
                    "connection receive window accounting overflow",
                ));
            }
        } else if let Some(idx) = self.stream_index(stream_id) {
            self.streams[idx].recv_window += increment as i64;
            if self.streams[idx].recv_window > DEFAULT_WINDOW_SIZE {
                return Err(ConnError::FlowControl(
                    "stream receive window accounting overflow",
                ));
            }
        }
        let payload = [
            ((increment >> 24) as u8) & 0x7f,
            (increment >> 16) as u8,
            (increment >> 8) as u8,
            increment as u8,
        ];
        self.queue_frame(FRAME_WINDOW_UPDATE, 0, stream_id, &payload)
    }

    fn queue_rst_stream(&mut self, stream_id: u32, code: u32) -> Result<(), ConnError> {
        let payload = [
            (code >> 24) as u8,
            (code >> 16) as u8,
            (code >> 8) as u8,
            code as u8,
        ];
        self.queue_frame(FRAME_RST_STREAM, 0, stream_id, &payload)
    }

    fn queue_goaway_once(&mut self, code: u32) {
        if self.goaway_sent {
            return;
        }
        let last = self.next_stream_id.saturating_sub(2);
        let payload = [
            ((last >> 24) as u8) & 0x7f,
            (last >> 16) as u8,
            (last >> 8) as u8,
            last as u8,
            (code >> 24) as u8,
            (code >> 16) as u8,
            (code >> 8) as u8,
            code as u8,
        ];
        if self.queue_frame(FRAME_GOAWAY, 0, 0, &payload).is_ok() {
            self.goaway_sent = true;
        }
    }

    fn fatalize(&mut self, err: ConnError) -> ConnError {
        if self.fatal.is_none() {
            self.fatal = Some(err);
            self.queue_goaway_once(err.h2_code());
        }
        err
    }

    /// True when no protocol close/fatal error/GOAWAY prevents reuse.
    pub fn can_reuse(&self) -> bool {
        self.fatal.is_none() && !self.goaway
    }

    pub fn fatal_error(&self) -> Option<ConnError> {
        self.fatal
    }

    pub fn error_message(&self) -> &'static str {
        self.fatal.map_or("", ConnError::message)
    }

    /// Queue a request.  Header references are copied or encoded before this
    /// function returns; the caller retains ownership of all input memory.
    pub fn start_request(
        &mut self,
        method: &[u8],
        scheme: &[u8],
        authority: &[u8],
        path: &[u8],
        regular_headers: &[HeaderRef<'_>],
        body: &[u8],
    ) -> Result<u32, ConnError> {
        if self.fatal.is_some() || self.goaway {
            return Err(self.fatal.unwrap_or(ConnError::GoAway(self.goaway_error)));
        }
        if method.is_empty() || scheme.is_empty() || authority.is_empty() || path.is_empty() {
            return Err(ConnError::Invalid("empty request pseudo-header"));
        }
        if body.len() > MAX_REQUEST_BODY {
            return Err(ConnError::Capacity("request body exceeds the HTTP/2 cap"));
        }
        if self.active_stream_count() >= MAX_STREAMS
            || self.active_stream_count() as u64 >= self.peer.max_concurrent_streams as u64
        {
            return Err(ConnError::Capacity("too many active HTTP/2 streams"));
        }
        for h in regular_headers {
            validate_outbound_regular(h.name, h.value)?;
        }

        let id = self.next_stream_id;
        if id == 0 || id > 0x7fff_fffe {
            return Err(ConnError::Closed);
        }
        self.next_stream_id = self.next_stream_id.wrapping_add(2);

        let mut encode_list = Vec::new();
        encode_list
            .try_reserve(regular_headers.len() + 4)
            .map_err(|_| ConnError::NoMemory)?;
        encode_list.push(HeaderRef::new(b":method", method));
        encode_list.push(HeaderRef::new(b":scheme", scheme));
        encode_list.push(HeaderRef::new(b":authority", authority));
        encode_list.push(HeaderRef::new(b":path", path));
        encode_list.extend_from_slice(regular_headers);
        let encoded = hpack::encode_block(&encode_list)?;

        let mut stream = Stream::new(id, method, self.peer.initial_window)?;
        if !body.is_empty() {
            stream
                .out_body
                .try_reserve_exact(body.len())
                .map_err(|_| ConnError::NoMemory)?;
            stream.out_body.extend_from_slice(body);
        }
        self.streams
            .try_reserve(1)
            .map_err(|_| ConnError::NoMemory)?;
        self.streams.push(stream);

        if let Err(e) = self.queue_header_block(id, &encoded, body.is_empty()) {
            self.streams.pop();
            return Err(e);
        }
        if body.is_empty() {
            if let Some(s) = self.streams.iter_mut().find(|s| s.id == id) {
                s.state.local_end();
            }
        } else if let Err(e) = self.generate_data_frames() {
            self.streams.pop();
            return Err(e);
        }
        Ok(id)
    }

    fn queue_header_block(
        &mut self,
        stream_id: u32,
        block: &[u8],
        end_stream: bool,
    ) -> Result<(), ConnError> {
        let maxframe = self.peer.max_frame_size as usize;
        if maxframe == 0 {
            return Err(ConnError::FrameSize("peer maximum frame size is zero"));
        }
        let total_frames = if block.len() <= maxframe {
            1usize
        } else {
            block.len().div_ceil(maxframe)
        };
        self.reserve_output(total_frames * FRAME_HEADER_LEN + block.len())?;

        let first_len = block.len().min(maxframe);
        let mut flags = 0u8;
        if end_stream {
            flags |= FLAG_END_STREAM;
        }
        if first_len == block.len() {
            flags |= FLAG_END_HEADERS;
        }
        write_frame(
            &mut self.outbuf,
            FRAME_HEADERS,
            flags,
            stream_id,
            &block[..first_len],
        )
        .map_err(|_| ConnError::FrameSize("HEADERS frame is too large"))?;
        let mut off = first_len;
        while off < block.len() {
            let n = (block.len() - off).min(maxframe);
            let cflags = if off + n == block.len() {
                FLAG_END_HEADERS
            } else {
                0
            };
            write_frame(
                &mut self.outbuf,
                FRAME_CONTINUATION,
                cflags,
                stream_id,
                &block[off..off + n],
            )
            .map_err(|_| ConnError::FrameSize("CONTINUATION frame is too large"))?;
            off += n;
        }
        Ok(())
    }

    fn generate_data_frames(&mut self) -> Result<(), ConnError> {
        loop {
            let mut progress = false;
            for i in 0..self.streams.len() {
                if self.output_len() + FRAME_HEADER_LEN + 1 >= MAX_OUTPUT_BUFFER {
                    return Ok(());
                }
                let (stream_id, frame_len, end, end_stream) = {
                    let s = &self.streams[i];
                    if s.failed
                        || s.state == StreamState::Closed
                        || s.state == StreamState::HalfClosedLocal
                    {
                        continue;
                    }
                    let remaining = s.outbound_remaining();
                    if remaining == 0 {
                        continue;
                    }
                    let window = remaining as u64;
                    let stream_window = if s.send_window > 0 {
                        s.send_window as u64
                    } else {
                        0
                    };
                    let conn_window = if self.conn_send_window > 0 {
                        self.conn_send_window as u64
                    } else {
                        0
                    };
                    let allowed = window
                        .min(stream_window)
                        .min(conn_window)
                        .min(self.peer.max_frame_size as u64);
                    if allowed == 0 {
                        continue;
                    }
                    let flen = allowed as usize;
                    let end = s.out_pos + flen;
                    (s.id, flen, end, end == s.out_body.len())
                };

                self.reserve_output(FRAME_HEADER_LEN + frame_len)?;
                {
                    let s = &self.streams[i];
                    let slice = &s.out_body[s.out_pos..end];
                    write_frame(
                        &mut self.outbuf,
                        FRAME_DATA,
                        if end_stream { FLAG_END_STREAM } else { 0 },
                        stream_id,
                        slice,
                    )
                    .map_err(|_| ConnError::FrameSize("DATA frame is too large"))?;
                }
                {
                    let s = &mut self.streams[i];
                    s.send_window -= frame_len as i64;
                    s.out_pos = end;
                    if end_stream {
                        s.state.local_end();
                    }
                }
                self.conn_send_window -= frame_len as i64;
                progress = true;
            }
            if !progress {
                return Ok(());
            }
        }
    }

    /// Feed bytes received from the transport.  All bytes are consumed into a
    /// bounded reassembly buffer; incomplete frames simply remain buffered.
    pub fn input(&mut self, data: &[u8]) -> Result<(), ConnError> {
        if let Some(e) = self.fatal {
            return Err(e);
        }
        if self.inbuf.len().saturating_add(data.len()) > MAX_INPUT_BUFFER {
            return Err(self.fatalize(ConnError::Capacity(
                "HTTP/2 input reassembly buffer is full",
            )));
        }
        self.inbuf
            .try_reserve(data.len())
            .map_err(|_| ConnError::NoMemory)?;
        self.inbuf.extend_from_slice(data);
        if let Err(e) = self.parse_frames() {
            return Err(self.fatalize(e));
        }
        if let Err(e) = self.generate_data_frames() {
            return Err(self.fatalize(e));
        }
        Ok(())
    }

    fn parse_frames(&mut self) -> Result<(), ConnError> {
        loop {
            if self.inbuf.len() < FRAME_HEADER_LEN {
                return Ok(());
            }
            let header = FrameHeader::parse(&self.inbuf[..FRAME_HEADER_LEN])
                .ok_or(ConnError::Protocol("malformed frame header"))?;
            if header.len > DEFAULT_MAX_FRAME_SIZE {
                return Err(ConnError::FrameSize(
                    "peer sent a frame larger than our advertised maximum",
                ));
            }
            let total = FRAME_HEADER_LEN + header.len as usize;
            if self.inbuf.len() < total {
                return Ok(());
            }
            let mut payload = Vec::new();
            payload
                .try_reserve_exact(header.len as usize)
                .map_err(|_| ConnError::NoMemory)?;
            payload.extend_from_slice(&self.inbuf[FRAME_HEADER_LEN..total]);
            self.inbuf.drain(..total);
            self.process_frame(header, &payload)?;
        }
    }

    fn process_frame(&mut self, header: FrameHeader, payload: &[u8]) -> Result<(), ConnError> {
        if let Some(cont) = &self.continuation {
            if header.ty != FRAME_CONTINUATION || header.stream_id != cont.stream_id {
                return Err(ConnError::Protocol(
                    "a frame interrupted a HEADERS/CONTINUATION sequence",
                ));
            }
        } else if header.ty == FRAME_CONTINUATION {
            return Err(ConnError::Protocol("unexpected CONTINUATION frame"));
        }

        match header.ty {
            FRAME_DATA => self.process_data(header, payload),
            FRAME_HEADERS => self.process_headers(header, payload),
            FRAME_PRIORITY => {
                if header.stream_id == 0 {
                    Err(ConnError::Protocol("PRIORITY frame on stream zero"))
                } else if payload.len() != 5 {
                    Err(ConnError::FrameSize("bad PRIORITY frame length"))
                } else {
                    Ok(())
                }
            }
            FRAME_RST_STREAM => self.process_rst_stream(header, payload),
            FRAME_SETTINGS => self.process_settings(header, payload),
            FRAME_PUSH_PROMISE => Err(ConnError::Protocol(
                "server sent PUSH_PROMISE after push was disabled",
            )),
            FRAME_PING => self.process_ping(header, payload),
            FRAME_GOAWAY => self.process_goaway(header, payload),
            FRAME_WINDOW_UPDATE => self.process_window_update(header, payload),
            FRAME_CONTINUATION => self.process_continuation(header, payload),
            _ => Ok(()), // unknown extension frames are ignored by design
        }
    }

    fn strip_padding(payload: &[u8], padded: bool) -> Result<&[u8], ConnError> {
        if !padded {
            return Ok(payload);
        }
        if payload.is_empty() {
            return Err(ConnError::Protocol("missing padding length"));
        }
        let padlen = payload[0] as usize;
        if padlen >= payload.len() {
            return Err(ConnError::Protocol("padding covers the entire frame"));
        }
        Ok(&payload[1..payload.len() - padlen])
    }

    fn credit_consumed_flow(
        &mut self,
        stream_id: Option<u32>,
        amount: usize,
    ) -> Result<(), ConnError> {
        if amount == 0 {
            return Ok(());
        }
        if amount > MAX_WINDOW_SIZE as usize {
            return Err(ConnError::FlowControl("flow-control credit is too large"));
        }
        self.queue_window_update(0, amount as u32)?;
        if let Some(id) = stream_id {
            self.queue_window_update(id, amount as u32)?;
        }
        Ok(())
    }

    fn process_data(&mut self, header: FrameHeader, payload: &[u8]) -> Result<(), ConnError> {
        if header.stream_id == 0 {
            return Err(ConnError::Protocol("DATA frame on stream zero"));
        }

        let flow_len = payload.len() as i64;
        let Some(idx) = self.stream_index(header.stream_id) else {
            if header.stream_id < self.next_stream_id {
                // Even a late frame for a released stream consumes the
                // connection-level receive window.  It is discarded here, so
                // return that connection credit immediately.
                self.conn_recv_window -= flow_len;
                if self.conn_recv_window < 0 {
                    return Err(ConnError::FlowControl(
                        "peer exceeded the connection receive flow-control window",
                    ));
                }
                self.credit_consumed_flow(None, payload.len())?;
                return Ok(());
            }
            return Err(ConnError::Protocol("DATA frame on an idle stream"));
        };

        self.conn_recv_window -= flow_len;
        self.streams[idx].recv_window -= flow_len;
        if self.conn_recv_window < 0 || self.streams[idx].recv_window < 0 {
            return Err(ConnError::FlowControl(
                "peer exceeded a receive flow-control window",
            ));
        }

        let data = Self::strip_padding(payload, header.flags & FLAG_PADDED != 0)?;
        // The padding-length byte and padding octets count toward flow
        // control but are never handed to the caller.  Credit that overhead
        // as soon as it has been validated and discarded.
        let overhead = payload.len() - data.len();
        let stream_open = self.streams[idx].state != StreamState::Closed;
        self.credit_consumed_flow(
            if stream_open {
                Some(header.stream_id)
            } else {
                None
            },
            overhead,
        )?;

        if self.streams[idx].failed || self.streams[idx].state == StreamState::Closed {
            self.credit_consumed_flow(None, data.len())?;
            return Ok(());
        }
        if !self.streams[idx].final_headers_seen {
            let discarded = data.len();
            self.fail_stream(
                idx,
                ERR_PROTOCOL_ERROR,
                "DATA before final response headers",
            )?;
            self.credit_consumed_flow(None, discarded)?;
            return Ok(());
        }
        let no_content = self.method_is_head(idx)
            || matches!(self.streams[idx].status, Some(204 | 304))
            || matches!(self.streams[idx].status, Some(100..=199));
        if no_content && !data.is_empty() {
            let discarded = data.len();
            self.fail_stream(idx, ERR_PROTOCOL_ERROR, "content in a no-content response")?;
            self.credit_consumed_flow(None, discarded)?;
            return Ok(());
        }
        if self.streams[idx].pending_len().saturating_add(data.len()) > MAX_BODY_PENDING {
            let discarded = data.len();
            self.fail_stream(idx, ERR_CANCEL, "response body pending queue is full")?;
            self.credit_consumed_flow(None, discarded)?;
            return Ok(());
        }
        if !data.is_empty() {
            self.streams[idx]
                .body_pending
                .try_reserve(data.len())
                .map_err(|_| ConnError::NoMemory)?;
            self.streams[idx].body_pending.extend_from_slice(data);
            self.streams[idx].body_total = self.streams[idx]
                .body_total
                .saturating_add(data.len() as u64);
        }
        if header.flags & FLAG_END_STREAM != 0 {
            self.receive_end_stream(idx)?;
        }
        Ok(())
    }

    fn method_is_head(&self, idx: usize) -> bool {
        self.streams[idx].method == b"HEAD"
    }

    fn process_headers(&mut self, header: FrameHeader, payload: &[u8]) -> Result<(), ConnError> {
        if header.stream_id == 0 {
            return Err(ConnError::Protocol("HEADERS frame on stream zero"));
        }
        if self.stream_index(header.stream_id).is_none() {
            if header.stream_id < self.next_stream_id {
                return Ok(());
            }
            return Err(ConnError::Protocol("HEADERS frame on an idle stream"));
        }
        let mut rest = Self::strip_padding(payload, header.flags & FLAG_PADDED != 0)?;
        if header.flags & FLAG_PRIORITY != 0 {
            if rest.len() < 5 {
                return Err(ConnError::FrameSize("truncated HEADERS priority fields"));
            }
            rest = &rest[5..]; // RFC 7540 tree priorities are parsed then ignored.
        }
        let mut block = Vec::new();
        block
            .try_reserve(rest.len())
            .map_err(|_| ConnError::NoMemory)?;
        block.extend_from_slice(rest);
        if header.flags & FLAG_END_HEADERS != 0 {
            self.finish_header_block(header.stream_id, block, header.flags & FLAG_END_STREAM != 0)
        } else {
            self.continuation = Some(Continuation {
                stream_id: header.stream_id,
                end_stream: header.flags & FLAG_END_STREAM != 0,
                block,
                frames: 1,
            });
            Ok(())
        }
    }

    fn process_continuation(
        &mut self,
        header: FrameHeader,
        payload: &[u8],
    ) -> Result<(), ConnError> {
        if header.stream_id == 0 {
            return Err(ConnError::Protocol("CONTINUATION frame on stream zero"));
        }
        let Some(mut cont) = self.continuation.take() else {
            return Err(ConnError::Protocol("unexpected CONTINUATION frame"));
        };
        if cont.stream_id != header.stream_id {
            return Err(ConnError::Protocol("CONTINUATION stream changed"));
        }
        cont.frames += 1;
        if cont.frames > MAX_CONTINUATION_FRAMES
            || cont.block.len().saturating_add(payload.len()) > hpack::MAX_HEADER_BYTES
        {
            return Err(ConnError::Capacity(
                "header block continuation exceeds its cap",
            ));
        }
        cont.block
            .try_reserve(payload.len())
            .map_err(|_| ConnError::NoMemory)?;
        cont.block.extend_from_slice(payload);
        if header.flags & FLAG_END_HEADERS != 0 {
            self.finish_header_block(cont.stream_id, cont.block, cont.end_stream)
        } else {
            self.continuation = Some(cont);
            Ok(())
        }
    }

    fn process_rst_stream(&mut self, header: FrameHeader, payload: &[u8]) -> Result<(), ConnError> {
        if header.stream_id == 0 {
            return Err(ConnError::Protocol("RST_STREAM frame on stream zero"));
        }
        if payload.len() != 4 {
            return Err(ConnError::FrameSize("bad RST_STREAM frame length"));
        }
        let code = u32::from_be_bytes([payload[0], payload[1], payload[2], payload[3]]);
        let Some(idx) = self.stream_index(header.stream_id) else {
            if header.stream_id < self.next_stream_id {
                return Ok(());
            }
            return Err(ConnError::Protocol("RST_STREAM on an idle stream"));
        };
        self.streams[idx].reset_received = true;
        self.streams[idx].state = StreamState::Closed;
        // A complete response followed by RST_STREAM(NO_ERROR) remains a
        // complete response by explicit RFC 9113 language.
        if !(self.streams[idx].response_complete && code == ERR_NO_ERROR) {
            self.streams[idx].failed = true;
            self.streams[idx].fail_code = code;
            self.streams[idx].fail_reason = "the server reset the stream";
        }
        Ok(())
    }

    fn process_settings(&mut self, header: FrameHeader, payload: &[u8]) -> Result<(), ConnError> {
        if header.stream_id != 0 {
            return Err(ConnError::Protocol("SETTINGS frame on a stream"));
        }
        if header.flags & FLAG_ACK != 0 {
            if !payload.is_empty() {
                return Err(ConnError::FrameSize("SETTINGS ack has a payload"));
            }
            return Ok(());
        }
        if !payload.len().is_multiple_of(6) {
            return Err(ConnError::FrameSize(
                "SETTINGS length is not a multiple of six",
            ));
        }

        let mut initial_window = self.peer.initial_window;
        let mut max_frame = self.peer.max_frame_size;
        let mut max_concurrent = self.peer.max_concurrent_streams;
        let mut pos = 0usize;
        while pos + 6 <= payload.len() {
            let id = u16::from_be_bytes([payload[pos], payload[pos + 1]]);
            let value = u32::from_be_bytes([
                payload[pos + 2],
                payload[pos + 3],
                payload[pos + 4],
                payload[pos + 5],
            ]);
            pos += 6;
            match id {
                SETTINGS_HEADER_TABLE_SIZE => {}
                SETTINGS_ENABLE_PUSH => {
                    if value > 1 {
                        return Err(ConnError::Protocol("invalid SETTINGS_ENABLE_PUSH value"));
                    }
                }
                SETTINGS_MAX_CONCURRENT_STREAMS => max_concurrent = value,
                SETTINGS_INITIAL_WINDOW_SIZE => {
                    if value > MAX_WINDOW_SIZE as u32 {
                        return Err(ConnError::FlowControl(
                            "invalid SETTINGS_INITIAL_WINDOW_SIZE value",
                        ));
                    }
                    initial_window = value as i64;
                }
                SETTINGS_MAX_FRAME_SIZE => {
                    if !(DEFAULT_MAX_FRAME_SIZE..=MAX_FRAME_PAYLOAD).contains(&value) {
                        return Err(ConnError::Protocol("invalid SETTINGS_MAX_FRAME_SIZE value"));
                    }
                    max_frame = value;
                }
                SETTINGS_MAX_HEADER_LIST_SIZE => {}
                _ => {}
            }
        }

        let delta = initial_window - self.peer.initial_window;
        if delta != 0 {
            for s in &mut self.streams {
                s.send_window += delta;
                if s.send_window > MAX_WINDOW_SIZE {
                    return Err(ConnError::FlowControl(
                        "stream send window overflow after SETTINGS",
                    ));
                }
            }
        }
        self.peer.initial_window = initial_window;
        self.peer.max_frame_size = max_frame;
        self.peer.max_concurrent_streams = max_concurrent;
        self.settings_received = true;
        self.queue_settings_ack()
    }

    fn process_ping(&mut self, header: FrameHeader, payload: &[u8]) -> Result<(), ConnError> {
        if header.stream_id != 0 {
            return Err(ConnError::Protocol("PING frame on a stream"));
        }
        if payload.len() != 8 {
            return Err(ConnError::FrameSize("bad PING frame length"));
        }
        if header.flags & FLAG_ACK == 0 {
            let mut echo = [0u8; 8];
            echo.copy_from_slice(payload);
            self.queue_frame(FRAME_PING, FLAG_ACK, 0, &echo)?;
        }
        Ok(())
    }

    fn process_goaway(&mut self, header: FrameHeader, payload: &[u8]) -> Result<(), ConnError> {
        if header.stream_id != 0 {
            return Err(ConnError::Protocol("GOAWAY frame on a stream"));
        }
        if payload.len() < 4 {
            return Err(ConnError::FrameSize("bad GOAWAY frame length"));
        }
        self.goaway = true;
        self.goaway_last_stream =
            u32::from_be_bytes([payload[0], payload[1], payload[2], payload[3]]) & 0x7fff_ffff;
        self.goaway_error = if payload.len() >= 8 {
            u32::from_be_bytes([payload[4], payload[5], payload[6], payload[7]])
        } else {
            ERR_PROTOCOL_ERROR
        };
        for s in &mut self.streams {
            if s.id > self.goaway_last_stream && !s.response_complete {
                s.failed = true;
                s.fail_code = self.goaway_error;
                s.fail_reason = "the server sent GOAWAY before accepting the stream";
                s.state = StreamState::Closed;
            }
        }
        Ok(())
    }

    fn process_window_update(
        &mut self,
        header: FrameHeader,
        payload: &[u8],
    ) -> Result<(), ConnError> {
        if payload.len() != 4 {
            return Err(ConnError::FrameSize("bad WINDOW_UPDATE frame length"));
        }
        let increment = (u32::from_be_bytes([payload[0], payload[1], payload[2], payload[3]])
            & 0x7fff_ffff) as i64;
        if increment == 0 {
            if header.stream_id == 0 {
                return Err(ConnError::Protocol(
                    "zero connection WINDOW_UPDATE increment",
                ));
            }
            let Some(idx) = self.stream_index(header.stream_id) else {
                return Ok(());
            };
            self.fail_stream(
                idx,
                ERR_PROTOCOL_ERROR,
                "zero stream WINDOW_UPDATE increment",
            )?;
            return Ok(());
        }
        if header.stream_id == 0 {
            self.conn_send_window += increment;
            if self.conn_send_window > MAX_WINDOW_SIZE {
                return Err(ConnError::FlowControl("connection send window overflow"));
            }
            return Ok(());
        }
        let Some(idx) = self.stream_index(header.stream_id) else {
            if header.stream_id < self.next_stream_id {
                return Ok(());
            }
            return Err(ConnError::Protocol("WINDOW_UPDATE on an idle stream"));
        };
        self.streams[idx].send_window += increment;
        if self.streams[idx].send_window > MAX_WINDOW_SIZE {
            return Err(ConnError::FlowControl("stream send window overflow"));
        }
        Ok(())
    }

    fn fail_stream(
        &mut self,
        idx: usize,
        code: u32,
        reason: &'static str,
    ) -> Result<(), ConnError> {
        if self.streams[idx].failed {
            return Ok(());
        }
        self.streams[idx].failed = true;
        self.streams[idx].fail_code = code;
        self.streams[idx].fail_reason = reason;
        self.streams[idx].state = StreamState::Closed;
        self.queue_rst_stream(self.streams[idx].id, code)
    }

    fn append_serialized_headers(
        stream: &mut Stream,
        headers: &[Header],
        clear_first: bool,
    ) -> Result<(), &'static str> {
        if clear_first {
            stream.header_out.clear();
        }
        for h in headers {
            if h.name.first() == Some(&b':') {
                continue;
            }
            let need = h.name.len() + h.value.len() + 3;
            if stream.header_out.len().saturating_add(need) > hpack::MAX_HEADER_BYTES {
                return Err("serialized response headers exceed their cap");
            }
            stream.header_out.extend_from_slice(&h.name);
            stream.header_out.extend_from_slice(b": ");
            stream.header_out.extend_from_slice(&h.value);
            stream.header_out.push(b'\n');
        }
        Ok(())
    }

    fn finish_header_block(
        &mut self,
        stream_id: u32,
        block: Vec<u8>,
        end_stream: bool,
    ) -> Result<(), ConnError> {
        // HPACK state is connection-wide, so the block is decoded even if the
        // stream has already failed.  Only semantic processing is skipped.
        let headers = self.decoder.decode_block(&block).map_err(ConnError::from)?;
        let Some(idx) = self.stream_index(stream_id) else {
            return Ok(());
        };
        if self.streams[idx].failed || self.streams[idx].state == StreamState::Closed {
            return Ok(());
        }

        let trailers = self.streams[idx].final_headers_seen;
        let validation = match validate_response_headers(&headers, trailers) {
            Ok(v) => v,
            Err(msg) => {
                self.fail_stream(idx, ERR_PROTOCOL_ERROR, msg)?;
                return Ok(());
            }
        };

        if !trailers {
            let status = validation.status.unwrap_or(0);
            if (100..=199).contains(&status) {
                if end_stream {
                    self.fail_stream(
                        idx,
                        ERR_PROTOCOL_ERROR,
                        "informational response ended the stream",
                    )?;
                    return Ok(());
                }
                self.streams[idx].interim_count += 1;
                if self.streams[idx].interim_count > MAX_INTERIM_RESPONSES {
                    self.fail_stream(idx, ERR_PROTOCOL_ERROR, "too many informational responses")?;
                }
                return Ok(());
            }

            self.streams[idx].status = Some(status);
            self.streams[idx].content_length = validation.content_length;
            if let Err(msg) =
                Self::append_serialized_headers(&mut self.streams[idx], &headers, true)
            {
                self.fail_stream(idx, ERR_REFUSED_STREAM, msg)?;
                return Ok(());
            }
            self.streams[idx].final_headers_seen = true;
            self.streams[idx].headers_ready = true;
        } else {
            if !end_stream {
                self.fail_stream(
                    idx,
                    ERR_PROTOCOL_ERROR,
                    "trailer block did not end the stream",
                )?;
                return Ok(());
            }
            if let Err(msg) =
                Self::append_serialized_headers(&mut self.streams[idx], &headers, false)
            {
                self.fail_stream(idx, ERR_REFUSED_STREAM, msg)?;
                return Ok(());
            }
        }

        if end_stream {
            self.receive_end_stream(idx)?;
        }
        Ok(())
    }

    fn receive_end_stream(&mut self, idx: usize) -> Result<(), ConnError> {
        self.streams[idx].state.remote_end();
        let no_content = self.method_is_head(idx)
            || matches!(self.streams[idx].status, Some(204 | 304))
            || matches!(self.streams[idx].status, Some(100..=199));
        if !no_content {
            if let Some(expected) = self.streams[idx].content_length {
                if expected != self.streams[idx].body_total {
                    self.fail_stream(
                        idx,
                        ERR_PROTOCOL_ERROR,
                        "content-length did not match the DATA payload",
                    )?;
                    return Ok(());
                }
            }
        }
        if !self.streams[idx].failed {
            self.streams[idx].response_complete = true;
        }
        // There is no useful outbound upload after a complete response in the
        // serialized integration.  Do not violate half-closed(remote); drop
        // the not-yet-sent tail and locally close the stream.
        if self.streams[idx].state == StreamState::HalfClosedRemote {
            self.streams[idx].out_pos = self.streams[idx].out_body.len();
            self.streams[idx].state = StreamState::Closed;
        }
        Ok(())
    }

    /// Copy outbound bytes into `out`, returning how many were copied.
    pub fn write_output(&mut self, out: &mut [u8]) -> Result<usize, ConnError> {
        if self.fatal.is_none() {
            if let Err(e) = self.generate_data_frames() {
                return Err(self.fatalize(e));
            }
        }
        self.compact_output();
        let n = self.output_len().min(out.len());
        if n != 0 {
            out[..n].copy_from_slice(&self.outbuf[self.out_pos..self.out_pos + n]);
            self.out_pos += n;
        }
        Ok(n)
    }

    pub fn output_pending(&mut self) -> usize {
        let _ = self.generate_data_frames();
        self.output_len()
    }

    /// Consume response body bytes for `stream_id`.  Consuming bytes is what
    /// generates the corresponding connection and stream WINDOW_UPDATEs.
    pub fn stream_body_read(&mut self, stream_id: u32, out: &mut [u8]) -> Result<usize, ConnError> {
        let Some(idx) = self.stream_index(stream_id) else {
            return Err(ConnError::Invalid("unknown HTTP/2 stream"));
        };
        let avail = self.streams[idx].pending_len();
        let n = avail.min(out.len());
        if n != 0 {
            let pos = self.streams[idx].body_pos;
            out[..n].copy_from_slice(&self.streams[idx].body_pending[pos..pos + n]);
            self.streams[idx].body_pos += n;
            if self.streams[idx].body_pos == self.streams[idx].body_pending.len() {
                self.streams[idx].body_pending.clear();
                self.streams[idx].body_pos = 0;
            }
            let stream_open = self.streams[idx].state != StreamState::Closed;
            self.credit_consumed_flow(if stream_open { Some(stream_id) } else { None }, n)?;
        }
        Ok(n)
    }

    pub fn stream_flags(&self, stream_id: u32) -> u32 {
        let Some(idx) = self.stream_index(stream_id) else {
            return 0;
        };
        let s = &self.streams[idx];
        (if s.headers_ready { STREAM_F_HEADERS } else { 0 })
            | (if s.response_complete {
                STREAM_F_COMPLETE
            } else {
                0
            })
            | (if s.failed { STREAM_F_FAILED } else { 0 })
            | (if s.reset_received { STREAM_F_RESET } else { 0 })
    }

    pub fn stream_status(&self, stream_id: u32) -> Option<u16> {
        self.stream_index(stream_id)
            .and_then(|idx| self.streams[idx].status)
    }

    pub fn stream_headers(&self, stream_id: u32) -> Option<&[u8]> {
        self.stream_index(stream_id)
            .filter(|idx| self.streams[*idx].headers_ready)
            .map(|idx| self.streams[idx].header_out.as_slice())
    }

    pub fn stream_error(&self, stream_id: u32) -> Option<(u32, &'static str)> {
        self.stream_index(stream_id).and_then(|idx| {
            if self.streams[idx].failed {
                Some((self.streams[idx].fail_code, self.streams[idx].fail_reason))
            } else {
                None
            }
        })
    }

    /// Drop all state for a stream whose response/error has been consumed.
    pub fn release_stream(&mut self, stream_id: u32) {
        if let Some(idx) = self.stream_index(stream_id) {
            let discarded = self.streams[idx].pending_len();
            self.streams.remove(idx);
            // Any buffered-but-unread DATA had not yet returned its
            // connection-level flow-control credit.  Release is an explicit
            // discard, so credit it now; stream-level credit is meaningless
            // once the caller has abandoned the stream.
            if discarded != 0 {
                if let Err(e) = self.credit_consumed_flow(None, discarded) {
                    self.fatalize(e);
                }
            }
        }
    }

    #[cfg(test)]
    pub fn inbuf_len(&self) -> usize {
        self.inbuf.len()
    }

    #[cfg(test)]
    pub fn conn_recv_window(&self) -> i64 {
        self.conn_recv_window
    }

    #[cfg(test)]
    pub fn stream_recv_window(&self, stream_id: u32) -> Option<i64> {
        self.stream_index(stream_id)
            .map(|i| self.streams[i].recv_window)
    }
}

#[cfg(test)]
mod conn_tests;
