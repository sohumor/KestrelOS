//! HTTP/2 frame-header constants and codec helpers.

use alloc::vec::Vec;

pub const FRAME_HEADER_LEN: usize = 9;
pub const MAX_FRAME_PAYLOAD: u32 = 16_777_215;
pub const DEFAULT_MAX_FRAME_SIZE: u32 = 16_384;
pub const DEFAULT_WINDOW_SIZE: i64 = 65_535;
pub const MAX_WINDOW_SIZE: i64 = 0x7fff_ffff;

pub const FRAME_DATA: u8 = 0x00;
pub const FRAME_HEADERS: u8 = 0x01;
pub const FRAME_PRIORITY: u8 = 0x02;
pub const FRAME_RST_STREAM: u8 = 0x03;
pub const FRAME_SETTINGS: u8 = 0x04;
pub const FRAME_PUSH_PROMISE: u8 = 0x05;
pub const FRAME_PING: u8 = 0x06;
pub const FRAME_GOAWAY: u8 = 0x07;
pub const FRAME_WINDOW_UPDATE: u8 = 0x08;
pub const FRAME_CONTINUATION: u8 = 0x09;

pub const FLAG_END_STREAM: u8 = 0x01;
pub const FLAG_ACK: u8 = 0x01;
pub const FLAG_END_HEADERS: u8 = 0x04;
pub const FLAG_PADDED: u8 = 0x08;
pub const FLAG_PRIORITY: u8 = 0x20;

pub const ERR_NO_ERROR: u32 = 0x0;
pub const ERR_PROTOCOL_ERROR: u32 = 0x1;
pub const ERR_INTERNAL_ERROR: u32 = 0x2;
pub const ERR_FLOW_CONTROL_ERROR: u32 = 0x3;
pub const ERR_SETTINGS_TIMEOUT: u32 = 0x4;
pub const ERR_STREAM_CLOSED: u32 = 0x5;
pub const ERR_FRAME_SIZE_ERROR: u32 = 0x6;
pub const ERR_REFUSED_STREAM: u32 = 0x7;
pub const ERR_CANCEL: u32 = 0x8;
pub const ERR_COMPRESSION_ERROR: u32 = 0x9;
pub const ERR_CONNECT_ERROR: u32 = 0xa;
pub const ERR_ENHANCE_YOUR_CALM: u32 = 0xb;
pub const ERR_INADEQUATE_SECURITY: u32 = 0xc;
pub const ERR_HTTP_1_1_REQUIRED: u32 = 0xd;

pub const SETTINGS_HEADER_TABLE_SIZE: u16 = 0x1;
pub const SETTINGS_ENABLE_PUSH: u16 = 0x2;
pub const SETTINGS_MAX_CONCURRENT_STREAMS: u16 = 0x3;
pub const SETTINGS_INITIAL_WINDOW_SIZE: u16 = 0x4;
pub const SETTINGS_MAX_FRAME_SIZE: u16 = 0x5;
pub const SETTINGS_MAX_HEADER_LIST_SIZE: u16 = 0x6;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FrameHeader {
    pub len: u32,
    pub ty: u8,
    pub flags: u8,
    pub stream_id: u32,
}

impl FrameHeader {
    pub fn parse(bytes: &[u8]) -> Option<Self> {
        if bytes.len() < FRAME_HEADER_LEN {
            return None;
        }
        let len = ((bytes[0] as u32) << 16) | ((bytes[1] as u32) << 8) | bytes[2] as u32;
        let stream_id = ((bytes[5] as u32 & 0x7f) << 24)
            | ((bytes[6] as u32) << 16)
            | ((bytes[7] as u32) << 8)
            | bytes[8] as u32;
        Some(Self {
            len,
            ty: bytes[3],
            flags: bytes[4],
            stream_id,
        })
    }

    pub fn write(self, out: &mut Vec<u8>) {
        out.push((self.len >> 16) as u8);
        out.push((self.len >> 8) as u8);
        out.push(self.len as u8);
        out.push(self.ty);
        out.push(self.flags);
        out.push(((self.stream_id >> 24) as u8) & 0x7f);
        out.push((self.stream_id >> 16) as u8);
        out.push((self.stream_id >> 8) as u8);
        out.push(self.stream_id as u8);
    }
}

/// The payload length did not fit in HTTP/2's 24-bit frame-length field.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FrameTooLarge;

pub fn write_frame(
    out: &mut Vec<u8>,
    ty: u8,
    flags: u8,
    stream_id: u32,
    payload: &[u8],
) -> Result<(), FrameTooLarge> {
    if payload.len() > MAX_FRAME_PAYLOAD as usize {
        return Err(FrameTooLarge);
    }
    FrameHeader {
        len: payload.len() as u32,
        ty,
        flags,
        stream_id,
    }
    .write(out);
    out.extend_from_slice(payload);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use alloc::vec::Vec;

    #[test]
    fn frame_header_round_trip() {
        let h = FrameHeader {
            len: 0x010203,
            ty: FRAME_HEADERS,
            flags: FLAG_END_HEADERS | FLAG_END_STREAM,
            stream_id: 0x7fffffff,
        };
        let mut buf = Vec::new();
        h.write(&mut buf);
        assert_eq!(buf.len(), FRAME_HEADER_LEN);
        assert_eq!(FrameHeader::parse(&buf), Some(h));
    }

    #[test]
    fn write_frame_masks_reserved_stream_bit() {
        let mut buf = Vec::new();
        write_frame(&mut buf, FRAME_PING, 0, 0, &[1; 8]).unwrap();
        assert_eq!(buf[5] & 0x80, 0);
    }
}
