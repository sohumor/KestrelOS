//! HPACK (RFC 7541) encoding and decoding.
//!
//! The decoder implements the complete static table, a bounded dynamic table,
//! prefix integers, all four field representations, table-size updates, and
//! Huffman strings.  The encoder deliberately emits simple non-Huffman
//! literals and static indexed fields; that is larger than an optimizing
//! encoder but small, deterministic, and fully interoperable.

use alloc::collections::VecDeque;
use alloc::vec::Vec;

use crate::huffman;

pub const MAX_HEADER_COUNT: usize = 64;
pub const MAX_HEADER_BYTES: usize = 16 * 1024;
pub const DEFAULT_TABLE_CAP: usize = 4096;
pub const MAX_ENCODED_BLOCK: usize = 16 * 1024;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    pub name: Vec<u8>,
    pub value: Vec<u8>,
}

#[derive(Clone, Copy, Debug)]
pub struct HeaderRef<'a> {
    pub name: &'a [u8],
    pub value: &'a [u8],
}

impl<'a> HeaderRef<'a> {
    pub fn new(name: &'a [u8], value: &'a [u8]) -> Self {
        Self { name, value }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HpackError {
    Truncated,
    IntegerOverflow,
    InvalidIndex,
    InvalidRepresentation,
    BadTableSizeUpdate,
    TooManyHeaders,
    HeadersTooLarge,
    Huffman(huffman::HuffmanError),
    NoMemory,
}

impl HpackError {
    pub fn message(self) -> &'static str {
        match self {
            Self::Truncated => "truncated HPACK block",
            Self::IntegerOverflow => "HPACK integer overflow",
            Self::InvalidIndex => "invalid HPACK table index",
            Self::InvalidRepresentation => "invalid HPACK representation",
            Self::BadTableSizeUpdate => "invalid HPACK dynamic table size update",
            Self::TooManyHeaders => "too many headers in one block",
            Self::HeadersTooLarge => "decoded header block is too large",
            Self::Huffman(huffman::HuffmanError::OutputTooLarge) => {
                "Huffman string expands past the header cap"
            }
            Self::Huffman(huffman::HuffmanError::EosInInput) => {
                "Huffman string contains the EOS symbol"
            }
            Self::Huffman(huffman::HuffmanError::BadPadding) => {
                "Huffman string has invalid padding"
            }
            Self::NoMemory => "out of memory decoding HPACK",
        }
    }
}

const STATIC_TABLE: [(&[u8], &[u8]); 61] = [
    (b":authority", b""),
    (b":method", b"GET"),
    (b":method", b"POST"),
    (b":path", b"/"),
    (b":path", b"/index.html"),
    (b":scheme", b"http"),
    (b":scheme", b"https"),
    (b":status", b"200"),
    (b":status", b"204"),
    (b":status", b"206"),
    (b":status", b"304"),
    (b":status", b"400"),
    (b":status", b"404"),
    (b":status", b"500"),
    (b"accept-charset", b""),
    (b"accept-encoding", b"gzip, deflate"),
    (b"accept-language", b""),
    (b"accept-ranges", b""),
    (b"accept", b""),
    (b"access-control-allow-origin", b""),
    (b"age", b""),
    (b"allow", b""),
    (b"authorization", b""),
    (b"cache-control", b""),
    (b"content-disposition", b""),
    (b"content-encoding", b""),
    (b"content-language", b""),
    (b"content-length", b""),
    (b"content-location", b""),
    (b"content-range", b""),
    (b"content-type", b""),
    (b"cookie", b""),
    (b"date", b""),
    (b"etag", b""),
    (b"expect", b""),
    (b"expires", b""),
    (b"from", b""),
    (b"host", b""),
    (b"if-match", b""),
    (b"if-modified-since", b""),
    (b"if-none-match", b""),
    (b"if-range", b""),
    (b"if-unmodified-since", b""),
    (b"last-modified", b""),
    (b"link", b""),
    (b"location", b""),
    (b"max-forwards", b""),
    (b"proxy-authenticate", b""),
    (b"proxy-authorization", b""),
    (b"range", b""),
    (b"referer", b""),
    (b"refresh", b""),
    (b"retry-after", b""),
    (b"server", b""),
    (b"set-cookie", b""),
    (b"strict-transport-security", b""),
    (b"transfer-encoding", b""),
    (b"user-agent", b""),
    (b"vary", b""),
    (b"via", b""),
    (b"www-authenticate", b""),
];

fn entry_size(name: &[u8], value: &[u8]) -> usize {
    name.len().saturating_add(value.len()).saturating_add(32)
}

fn vec_from(bytes: &[u8]) -> Result<Vec<u8>, HpackError> {
    let mut v = Vec::new();
    v.try_reserve_exact(bytes.len())
        .map_err(|_| HpackError::NoMemory)?;
    v.extend_from_slice(bytes);
    Ok(v)
}

struct DynamicTable {
    entries: VecDeque<Header>, // front is the newest entry
    size: usize,
    max_size: usize,
}

impl DynamicTable {
    fn new(max_size: usize) -> Self {
        Self {
            entries: VecDeque::new(),
            size: 0,
            max_size,
        }
    }

    fn resize(&mut self, max_size: usize) {
        self.max_size = max_size;
        self.evict_to_limit();
    }

    fn evict_to_limit(&mut self) {
        while self.size > self.max_size {
            if let Some(old) = self.entries.pop_back() {
                self.size = self.size.saturating_sub(entry_size(&old.name, &old.value));
            } else {
                self.size = 0;
                break;
            }
        }
    }

    fn insert(&mut self, name: Vec<u8>, value: Vec<u8>) -> Result<(), HpackError> {
        let sz = entry_size(&name, &value);
        if sz > self.max_size {
            self.entries.clear();
            self.size = 0;
            return Ok(());
        }
        while self.size + sz > self.max_size {
            if let Some(old) = self.entries.pop_back() {
                self.size = self.size.saturating_sub(entry_size(&old.name, &old.value));
            } else {
                self.size = 0;
                break;
            }
        }
        if self.entries.len() == self.entries.capacity() {
            self.entries
                .try_reserve(8)
                .map_err(|_| HpackError::NoMemory)?;
        }
        self.entries.push_front(Header { name, value });
        self.size += sz;
        Ok(())
    }

    fn get(&self, dyn_index_zero_based: usize) -> Option<(&[u8], &[u8])> {
        self.entries
            .get(dyn_index_zero_based)
            .map(|h| (h.name.as_slice(), h.value.as_slice()))
    }
}

/// Encode an HPACK integer with `high` already occupying the unused high
/// bits of the first octet.  `prefix_bits` is 1..=8.
pub fn encode_integer(
    out: &mut Vec<u8>,
    high: u8,
    prefix_bits: u8,
    value: u32,
    cap: usize,
) -> Result<(), HpackError> {
    if !(1..=8).contains(&prefix_bits) {
        return Err(HpackError::InvalidRepresentation);
    }
    let max_prefix = if prefix_bits == 8 {
        0xffu32
    } else {
        (1u32 << prefix_bits) - 1
    };
    if out.len() >= cap {
        return Err(HpackError::HeadersTooLarge);
    }
    if value < max_prefix {
        out.push(high | value as u8);
        return Ok(());
    }
    out.push(high | max_prefix as u8);
    let mut rest = value - max_prefix;
    loop {
        if out.len() >= cap {
            return Err(HpackError::HeadersTooLarge);
        }
        let mut b = (rest & 0x7f) as u8;
        rest >>= 7;
        if rest != 0 {
            b |= 0x80;
        }
        out.push(b);
        if rest == 0 {
            return Ok(());
        }
    }
}

fn decode_integer(input: &[u8], pos: &mut usize, prefix_bits: u8) -> Result<u32, HpackError> {
    if *pos >= input.len() || !(1..=8).contains(&prefix_bits) {
        return Err(if *pos >= input.len() {
            HpackError::Truncated
        } else {
            HpackError::InvalidRepresentation
        });
    }
    let mask = if prefix_bits == 8 {
        0xffu32
    } else {
        (1u32 << prefix_bits) - 1
    };
    let first = (input[*pos] as u32) & mask;
    *pos += 1;
    if first < mask {
        return Ok(first);
    }
    let mut value = mask as u64;
    let mut shift = 0u32;
    loop {
        if *pos >= input.len() {
            return Err(HpackError::Truncated);
        }
        let b = input[*pos];
        *pos += 1;
        if shift >= 32 {
            return Err(HpackError::IntegerOverflow);
        }
        value = value
            .checked_add(((b & 0x7f) as u64) << shift)
            .ok_or(HpackError::IntegerOverflow)?;
        if value > u32::MAX as u64 {
            return Err(HpackError::IntegerOverflow);
        }
        if b & 0x80 == 0 {
            break;
        }
        shift += 7;
    }
    Ok(value as u32)
}

fn decode_string(
    input: &[u8],
    pos: &mut usize,
    decoded_so_far: usize,
) -> Result<Vec<u8>, HpackError> {
    if *pos >= input.len() {
        return Err(HpackError::Truncated);
    }
    let huff = input[*pos] & 0x80 != 0;
    let len = decode_integer(input, pos, 7)? as usize;
    if len > input.len().saturating_sub(*pos) {
        return Err(HpackError::Truncated);
    }
    let raw = &input[*pos..*pos + len];
    *pos += len;
    let mut out = Vec::new();
    if huff {
        let remaining_cap = MAX_HEADER_BYTES.saturating_sub(decoded_so_far);
        huffman::decode(raw, &mut out, remaining_cap).map_err(HpackError::Huffman)?;
    } else {
        if len > MAX_HEADER_BYTES.saturating_sub(decoded_so_far) {
            return Err(HpackError::HeadersTooLarge);
        }
        out.try_reserve_exact(len)
            .map_err(|_| HpackError::NoMemory)?;
        out.extend_from_slice(raw);
    }
    if decoded_so_far.saturating_add(out.len()) > MAX_HEADER_BYTES {
        return Err(HpackError::HeadersTooLarge);
    }
    Ok(out)
}

/// Stateful HPACK decoder.  One instance is required per HTTP/2 connection.
pub struct Decoder {
    dynamic: DynamicTable,
    hard_max: usize,
}

impl Decoder {
    pub fn new(max_table_size: usize) -> Self {
        Self {
            dynamic: DynamicTable::new(max_table_size),
            hard_max: max_table_size,
        }
    }

    pub fn dynamic_len(&self) -> usize {
        self.dynamic.entries.len()
    }

    pub fn dynamic_size(&self) -> usize {
        self.dynamic.size
    }

    fn lookup(&self, index: u32) -> Result<(Vec<u8>, Vec<u8>), HpackError> {
        if index == 0 {
            return Err(HpackError::InvalidIndex);
        }
        let idx = index as usize;
        if idx <= STATIC_TABLE.len() {
            let (n, v) = STATIC_TABLE[idx - 1];
            return Ok((vec_from(n)?, vec_from(v)?));
        }
        let dynidx = idx - STATIC_TABLE.len() - 1;
        let Some((n, v)) = self.dynamic.get(dynidx) else {
            return Err(HpackError::InvalidIndex);
        };
        Ok((vec_from(n)?, vec_from(v)?))
    }

    fn lookup_name(&self, index: u32) -> Result<Vec<u8>, HpackError> {
        Ok(self.lookup(index)?.0)
    }

    fn emit(
        out: &mut Vec<Header>,
        decoded_len: &mut usize,
        header: Header,
    ) -> Result<(), HpackError> {
        if out.len() >= MAX_HEADER_COUNT {
            return Err(HpackError::TooManyHeaders);
        }
        let add = header.name.len().saturating_add(header.value.len());
        *decoded_len = decoded_len.saturating_add(add);
        if *decoded_len > MAX_HEADER_BYTES {
            return Err(HpackError::HeadersTooLarge);
        }
        out.push(header);
        Ok(())
    }

    /// Decode one complete header block.  The input length is bounded by the
    /// HTTP/2 layer; this function independently caps the number and expanded
    /// size of the emitted fields.
    pub fn decode_block(&mut self, block: &[u8]) -> Result<Vec<Header>, HpackError> {
        let mut pos = 0usize;
        let mut out = Vec::new();
        let mut decoded_len = 0usize;
        let mut saw_field = false;

        while pos < block.len() {
            let first = block[pos];
            if first & 0x80 != 0 {
                let index = decode_integer(block, &mut pos, 7)?;
                let (name, value) = self.lookup(index)?;
                saw_field = true;
                Self::emit(&mut out, &mut decoded_len, Header { name, value })?;
                continue;
            }

            if first & 0xc0 == 0x40 {
                let index = decode_integer(block, &mut pos, 6)?;
                let name = if index == 0 {
                    decode_string(block, &mut pos, decoded_len)?
                } else {
                    self.lookup_name(index)?
                };
                let value = decode_string(block, &mut pos, decoded_len)?;
                saw_field = true;
                Self::emit(
                    &mut out,
                    &mut decoded_len,
                    Header {
                        name: name.clone(),
                        value: value.clone(),
                    },
                )?;
                self.dynamic.insert(name, value)?;
                continue;
            }

            if first & 0xe0 == 0x20 {
                let size = decode_integer(block, &mut pos, 5)? as usize;
                if saw_field || size > self.hard_max {
                    return Err(HpackError::BadTableSizeUpdate);
                }
                self.dynamic.resize(size);
                continue;
            }

            if first & 0xf0 == 0x00 || first & 0xf0 == 0x10 {
                let index = decode_integer(block, &mut pos, 4)?;
                let name = if index == 0 {
                    decode_string(block, &mut pos, decoded_len)?
                } else {
                    self.lookup_name(index)?
                };
                let value = decode_string(block, &mut pos, decoded_len)?;
                saw_field = true;
                Self::emit(&mut out, &mut decoded_len, Header { name, value })?;
                continue;
            }

            return Err(HpackError::InvalidRepresentation);
        }
        Ok(out)
    }
}

fn encode_string_raw(out: &mut Vec<u8>, value: &[u8], cap: usize) -> Result<(), HpackError> {
    if value.len() > u32::MAX as usize {
        return Err(HpackError::HeadersTooLarge);
    }
    encode_integer(out, 0, 7, value.len() as u32, cap)?;
    if out.len().saturating_add(value.len()) > cap {
        return Err(HpackError::HeadersTooLarge);
    }
    out.try_reserve(value.len())
        .map_err(|_| HpackError::NoMemory)?;
    out.extend_from_slice(value);
    Ok(())
}

fn static_exact(name: &[u8], value: &[u8]) -> Option<u32> {
    let mut i = 0usize;
    while i < STATIC_TABLE.len() {
        if STATIC_TABLE[i].0 == name && STATIC_TABLE[i].1 == value {
            return Some((i + 1) as u32);
        }
        i += 1;
    }
    None
}

fn static_name(name: &[u8]) -> Option<u32> {
    let mut i = 0usize;
    while i < STATIC_TABLE.len() {
        if STATIC_TABLE[i].0 == name {
            return Some((i + 1) as u32);
        }
        i += 1;
    }
    None
}

/// Encode a field block using static exact matches where available and
/// literal-without-indexing fields otherwise.  Strings are emitted without
/// Huffman coding; receivers are nevertheless required to accept Huffman.
pub fn encode_block(headers: &[HeaderRef<'_>]) -> Result<Vec<u8>, HpackError> {
    let mut out = Vec::new();
    out.try_reserve(256).map_err(|_| HpackError::NoMemory)?;
    for h in headers {
        if h.name.len() > u32::MAX as usize || h.value.len() > u32::MAX as usize {
            return Err(HpackError::HeadersTooLarge);
        }
        if let Some(index) = static_exact(h.name, h.value) {
            encode_integer(&mut out, 0x80, 7, index, MAX_ENCODED_BLOCK)?;
            continue;
        }
        let name_index = static_name(h.name).unwrap_or(0);
        encode_integer(&mut out, 0x00, 4, name_index, MAX_ENCODED_BLOCK)?;
        if name_index == 0 {
            encode_string_raw(&mut out, h.name, MAX_ENCODED_BLOCK)?;
        }
        encode_string_raw(&mut out, h.value, MAX_ENCODED_BLOCK)?;
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use alloc::vec::Vec;

    fn hexbytes(s: &str) -> Vec<u8> {
        let mut out = Vec::new();
        let mut v = 0u8;
        let mut high = false;
        for b in s.bytes() {
            let d = match b {
                b'0'..=b'9' => b - b'0',
                b'a'..=b'f' => b - b'a' + 10,
                b'A'..=b'F' => b - b'A' + 10,
                _ => continue,
            };
            if high {
                out.push((v << 4) | d);
                high = false;
            } else {
                v = d;
                high = true;
            }
        }
        out
    }

    fn names(block: &[u8], table: usize) -> Vec<(Vec<u8>, Vec<u8>)> {
        let mut d = Decoder::new(table);
        d.decode_block(block)
            .unwrap()
            .into_iter()
            .map(|h| (h.name, h.value))
            .collect()
    }

    #[test]
    fn integer_examples_from_rfc() {
        let mut out = Vec::new();
        encode_integer(&mut out, 0, 5, 10, 1024).unwrap();
        assert_eq!(out, [0x0a]);
        out.clear();
        encode_integer(&mut out, 0, 5, 1337, 1024).unwrap();
        assert_eq!(out, [0x1f, 0x9a, 0x0a]);
        out.clear();
        encode_integer(&mut out, 0, 8, 42, 1024).unwrap();
        assert_eq!(out, [0x2a]);

        let mut pos = 0;
        assert_eq!(decode_integer(&[0x1f, 0x9a, 0x0a], &mut pos, 5), Ok(1337));
        assert_eq!(pos, 3);
    }

    #[test]
    fn representation_examples_c2() {
        assert_eq!(
            names(
                &hexbytes("400a637573746f6d2d6b65790d637573746f6d2d686561646572"),
                4096,
            ),
            [(b"custom-key".to_vec(), b"custom-header".to_vec())]
        );
        assert_eq!(
            names(&hexbytes("040c2f73616d706c652f70617468"), 4096),
            [(b":path".to_vec(), b"/sample/path".to_vec())]
        );
        assert_eq!(
            names(&hexbytes("100870617373776f726406736563726574"), 4096),
            [(b"password".to_vec(), b"secret".to_vec())]
        );
        assert_eq!(
            names(&hexbytes("82"), 4096),
            [(b":method".to_vec(), b"GET".to_vec())]
        );
    }

    #[test]
    fn request_examples_c3_without_huffman() {
        let mut d = Decoder::new(4096);
        let first = hexbytes("828684410f7777772e6578616d706c652e636f6d");
        let second = hexbytes("828684be58086e6f2d6361636865");
        let third = hexbytes("828785bf400a637573746f6d2d6b65790c637573746f6d2d76616c7565");
        let h1 = d.decode_block(&first).unwrap();
        assert_eq!(h1.len(), 4);
        assert_eq!(h1[3].name, b":authority");
        assert_eq!(h1[3].value, b"www.example.com");
        assert_eq!(d.dynamic_size(), 57);
        let h2 = d.decode_block(&second).unwrap();
        assert_eq!(h2.len(), 5);
        assert_eq!(h2[4].name, b"cache-control");
        assert_eq!(h2[4].value, b"no-cache");
        assert_eq!(d.dynamic_size(), 110);
        let h3 = d.decode_block(&third).unwrap();
        assert_eq!(h3.len(), 5);
        assert_eq!(h3[4].name, b"custom-key");
        assert_eq!(h3[4].value, b"custom-value");
        assert_eq!(d.dynamic_size(), 164);
    }

    #[test]
    fn request_examples_c4_with_huffman() {
        let mut d = Decoder::new(4096);
        let h1 = d
            .decode_block(&hexbytes("828684418cf1e3c2e5f23a6ba0ab90f4ff"))
            .unwrap();
        assert_eq!(h1[3].value, b"www.example.com");
        let h2 = d
            .decode_block(&hexbytes("828684be5886a8eb10649cbf"))
            .unwrap();
        assert_eq!(h2[4].value, b"no-cache");
        let h3 = d
            .decode_block(&hexbytes(
                "828785bf408825a849e95ba97d7f8925a849e95bb8e8b4bf",
            ))
            .unwrap();
        assert_eq!(h3[4].name, b"custom-key");
        assert_eq!(h3[4].value, b"custom-value");
        assert_eq!(d.dynamic_size(), 164);
    }

    #[test]
    fn response_examples_c6_with_huffman_and_eviction() {
        let mut d = Decoder::new(256);
        let first = hexbytes(
            "488264025885aec3771a4b6196d07abe941054d444a8200595040b8166e082a62d1bff6e919d29ad171863c78f0b97c8e9ae82ae43d3",
        );
        let h1 = d.decode_block(&first).unwrap();
        assert_eq!(h1[0].value, b"302");
        assert_eq!(h1[3].name, b"location");
        assert_eq!(d.dynamic_size(), 222);

        let h2 = d.decode_block(&hexbytes("4883640effc1c0bf")).unwrap();
        assert_eq!(h2[0].value, b"307");
        assert_eq!(h2[1].value, b"private");
        assert_eq!(d.dynamic_size(), 222);

        let third = hexbytes(
            "88c16196d07abe941054d444a8200595040b8166e084a62d1bffc05a839bd9ab77ad94e7821dd7f2e6c7b335dfdfcd5b3960d5af27087f3672c1ab270fb5291f9587316065c003ed4ee5b1063d5007",
        );
        let h3 = d.decode_block(&third).unwrap();
        assert_eq!(h3[0].value, b"200");
        assert_eq!(h3[4].name, b"content-encoding");
        assert_eq!(h3[5].name, b"set-cookie");
        assert_eq!(d.dynamic_size(), 215);
        assert_eq!(d.dynamic_len(), 3);
    }

    #[test]
    fn dynamic_table_size_update_and_eviction() {
        let mut d = Decoder::new(256);
        let block = hexbytes("3f01400a637573746f6d2d6b65790d637573746f6d2d686561646572");
        let got = d.decode_block(&block).unwrap();
        assert_eq!(got[0].name, b"custom-key");
        assert_eq!(d.dynamic_size(), 0); // entry is larger than the 32-byte cap
    }

    #[test]
    fn rejects_bad_dynamic_table_update_positions() {
        let mut d = Decoder::new(4096);
        // Indexed :method GET followed by a size update: the update is late.
        assert_eq!(
            d.decode_block(&hexbytes("8220")),
            Err(HpackError::BadTableSizeUpdate)
        );
        // 4097 is above the decoder's configured maximum.
        assert_eq!(
            d.decode_block(&hexbytes("3fe21f")),
            Err(HpackError::BadTableSizeUpdate)
        );
    }

    #[test]
    fn encoder_uses_static_indices_and_round_trips() {
        let headers = [
            HeaderRef::new(b":method", b"GET"),
            HeaderRef::new(b":scheme", b"https"),
            HeaderRef::new(b":path", b"/"),
            HeaderRef::new(b":authority", b"example.com"),
            HeaderRef::new(b"user-agent", b"kestrel"),
        ];
        let enc = encode_block(&headers).unwrap();
        assert_eq!(&enc[..3], &[0x82, 0x87, 0x84]);
        let mut d = Decoder::new(4096);
        let dec = d.decode_block(&enc).unwrap();
        assert_eq!(dec.len(), headers.len());
        for (a, b) in dec.iter().zip(headers.iter()) {
            assert_eq!(a.name, b.name);
            assert_eq!(a.value, b.value);
        }
    }

    #[test]
    fn decode_caps_header_count() {
        let mut block = Vec::new();
        for _ in 0..(MAX_HEADER_COUNT + 1) {
            // literal without indexing, indexed name 19 (accept), empty value
            block.extend_from_slice(&[0x03, 0x00]);
        }
        let mut d = Decoder::new(4096);
        assert_eq!(d.decode_block(&block), Err(HpackError::TooManyHeaders));
    }
}
