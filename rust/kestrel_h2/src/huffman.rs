//! RFC 7541 Appendix B static Huffman decoding.
//!
//! The code table is protocol data from the HPACK specification.  It is
//! compiled into a flat binary-tree edge table at build time; decoding walks
//! one bit at a time and never recurses.

use alloc::vec::Vec;

/// (code, bit length), indexed by octet value; index 256 is EOS.
const HUFFMAN: [(u32, u8); 257] = [
    (0x00001ff8, 13),
    (0x007fffd8, 23),
    (0x0fffffe2, 28),
    (0x0fffffe3, 28),
    (0x0fffffe4, 28),
    (0x0fffffe5, 28),
    (0x0fffffe6, 28),
    (0x0fffffe7, 28),
    (0x0fffffe8, 28),
    (0x00ffffea, 24),
    (0x3ffffffc, 30),
    (0x0fffffe9, 28),
    (0x0fffffea, 28),
    (0x3ffffffd, 30),
    (0x0fffffeb, 28),
    (0x0fffffec, 28),
    (0x0fffffed, 28),
    (0x0fffffee, 28),
    (0x0fffffef, 28),
    (0x0ffffff0, 28),
    (0x0ffffff1, 28),
    (0x0ffffff2, 28),
    (0x3ffffffe, 30),
    (0x0ffffff3, 28),
    (0x0ffffff4, 28),
    (0x0ffffff5, 28),
    (0x0ffffff6, 28),
    (0x0ffffff7, 28),
    (0x0ffffff8, 28),
    (0x0ffffff9, 28),
    (0x0ffffffa, 28),
    (0x0ffffffb, 28),
    (0x00000014, 6),
    (0x000003f8, 10),
    (0x000003f9, 10),
    (0x00000ffa, 12),
    (0x00001ff9, 13),
    (0x00000015, 6),
    (0x000000f8, 8),
    (0x000007fa, 11),
    (0x000003fa, 10),
    (0x000003fb, 10),
    (0x000000f9, 8),
    (0x000007fb, 11),
    (0x000000fa, 8),
    (0x00000016, 6),
    (0x00000017, 6),
    (0x00000018, 6),
    (0x00000000, 5),
    (0x00000001, 5),
    (0x00000002, 5),
    (0x00000019, 6),
    (0x0000001a, 6),
    (0x0000001b, 6),
    (0x0000001c, 6),
    (0x0000001d, 6),
    (0x0000001e, 6),
    (0x0000001f, 6),
    (0x0000005c, 7),
    (0x000000fb, 8),
    (0x00007ffc, 15),
    (0x00000020, 6),
    (0x00000ffb, 12),
    (0x000003fc, 10),
    (0x00001ffa, 13),
    (0x00000021, 6),
    (0x0000005d, 7),
    (0x0000005e, 7),
    (0x0000005f, 7),
    (0x00000060, 7),
    (0x00000061, 7),
    (0x00000062, 7),
    (0x00000063, 7),
    (0x00000064, 7),
    (0x00000065, 7),
    (0x00000066, 7),
    (0x00000067, 7),
    (0x00000068, 7),
    (0x00000069, 7),
    (0x0000006a, 7),
    (0x0000006b, 7),
    (0x0000006c, 7),
    (0x0000006d, 7),
    (0x0000006e, 7),
    (0x0000006f, 7),
    (0x00000070, 7),
    (0x00000071, 7),
    (0x00000072, 7),
    (0x000000fc, 8),
    (0x00000073, 7),
    (0x000000fd, 8),
    (0x00001ffb, 13),
    (0x0007fff0, 19),
    (0x00001ffc, 13),
    (0x00003ffc, 14),
    (0x00000022, 6),
    (0x00007ffd, 15),
    (0x00000003, 5),
    (0x00000023, 6),
    (0x00000004, 5),
    (0x00000024, 6),
    (0x00000005, 5),
    (0x00000025, 6),
    (0x00000026, 6),
    (0x00000027, 6),
    (0x00000006, 5),
    (0x00000074, 7),
    (0x00000075, 7),
    (0x00000028, 6),
    (0x00000029, 6),
    (0x0000002a, 6),
    (0x00000007, 5),
    (0x0000002b, 6),
    (0x00000076, 7),
    (0x0000002c, 6),
    (0x00000008, 5),
    (0x00000009, 5),
    (0x0000002d, 6),
    (0x00000077, 7),
    (0x00000078, 7),
    (0x00000079, 7),
    (0x0000007a, 7),
    (0x0000007b, 7),
    (0x00007ffe, 15),
    (0x000007fc, 11),
    (0x00003ffd, 14),
    (0x00001ffd, 13),
    (0x0ffffffc, 28),
    (0x000fffe6, 20),
    (0x003fffd2, 22),
    (0x000fffe7, 20),
    (0x000fffe8, 20),
    (0x003fffd3, 22),
    (0x003fffd4, 22),
    (0x003fffd5, 22),
    (0x007fffd9, 23),
    (0x003fffd6, 22),
    (0x007fffda, 23),
    (0x007fffdb, 23),
    (0x007fffdc, 23),
    (0x007fffdd, 23),
    (0x007fffde, 23),
    (0x00ffffeb, 24),
    (0x007fffdf, 23),
    (0x00ffffec, 24),
    (0x00ffffed, 24),
    (0x003fffd7, 22),
    (0x007fffe0, 23),
    (0x00ffffee, 24),
    (0x007fffe1, 23),
    (0x007fffe2, 23),
    (0x007fffe3, 23),
    (0x007fffe4, 23),
    (0x001fffdc, 21),
    (0x003fffd8, 22),
    (0x007fffe5, 23),
    (0x003fffd9, 22),
    (0x007fffe6, 23),
    (0x007fffe7, 23),
    (0x00ffffef, 24),
    (0x003fffda, 22),
    (0x001fffdd, 21),
    (0x000fffe9, 20),
    (0x003fffdb, 22),
    (0x003fffdc, 22),
    (0x007fffe8, 23),
    (0x007fffe9, 23),
    (0x001fffde, 21),
    (0x007fffea, 23),
    (0x003fffdd, 22),
    (0x003fffde, 22),
    (0x00fffff0, 24),
    (0x001fffdf, 21),
    (0x003fffdf, 22),
    (0x007fffeb, 23),
    (0x007fffec, 23),
    (0x001fffe0, 21),
    (0x001fffe1, 21),
    (0x003fffe0, 22),
    (0x001fffe2, 21),
    (0x007fffed, 23),
    (0x003fffe1, 22),
    (0x007fffee, 23),
    (0x007fffef, 23),
    (0x000fffea, 20),
    (0x003fffe2, 22),
    (0x003fffe3, 22),
    (0x003fffe4, 22),
    (0x007ffff0, 23),
    (0x003fffe5, 22),
    (0x003fffe6, 22),
    (0x007ffff1, 23),
    (0x03ffffe0, 26),
    (0x03ffffe1, 26),
    (0x000fffeb, 20),
    (0x0007fff1, 19),
    (0x003fffe7, 22),
    (0x007ffff2, 23),
    (0x003fffe8, 22),
    (0x01ffffec, 25),
    (0x03ffffe2, 26),
    (0x03ffffe3, 26),
    (0x03ffffe4, 26),
    (0x07ffffde, 27),
    (0x07ffffdf, 27),
    (0x03ffffe5, 26),
    (0x00fffff1, 24),
    (0x01ffffed, 25),
    (0x0007fff2, 19),
    (0x001fffe3, 21),
    (0x03ffffe6, 26),
    (0x07ffffe0, 27),
    (0x07ffffe1, 27),
    (0x03ffffe7, 26),
    (0x07ffffe2, 27),
    (0x00fffff2, 24),
    (0x001fffe4, 21),
    (0x001fffe5, 21),
    (0x03ffffe8, 26),
    (0x03ffffe9, 26),
    (0x0ffffffd, 28),
    (0x07ffffe3, 27),
    (0x07ffffe4, 27),
    (0x07ffffe5, 27),
    (0x000fffec, 20),
    (0x00fffff3, 24),
    (0x000fffed, 20),
    (0x001fffe6, 21),
    (0x003fffe9, 22),
    (0x001fffe7, 21),
    (0x001fffe8, 21),
    (0x007ffff3, 23),
    (0x003fffea, 22),
    (0x003fffeb, 22),
    (0x01ffffee, 25),
    (0x01ffffef, 25),
    (0x00fffff4, 24),
    (0x00fffff5, 24),
    (0x03ffffea, 26),
    (0x007ffff4, 23),
    (0x03ffffeb, 26),
    (0x07ffffe6, 27),
    (0x03ffffec, 26),
    (0x03ffffed, 26),
    (0x07ffffe7, 27),
    (0x07ffffe8, 27),
    (0x07ffffe9, 27),
    (0x07ffffea, 27),
    (0x07ffffeb, 27),
    (0x0ffffffe, 28),
    (0x07ffffec, 27),
    (0x07ffffed, 27),
    (0x07ffffee, 27),
    (0x07ffffef, 27),
    (0x07fffff0, 27),
    (0x03ffffee, 26),
    (0x3fffffff, 30),
];

const NODE_CAP: usize = 256;

#[derive(Clone, Copy)]
struct Node {
    /// Zero means empty, positive values are node index + 1, and negative
    /// values are leaves encoded as -(symbol + 1).
    child: [i16; 2],
}

const EMPTY_NODE: Node = Node { child: [0, 0] };

const fn build_tree() -> [Node; NODE_CAP] {
    let mut nodes = [EMPTY_NODE; NODE_CAP];
    let mut count = 1usize;
    let mut sym = 0usize;
    while sym < HUFFMAN.len() {
        let (code, len) = HUFFMAN[sym];
        let mut node = 0usize;
        let mut pos = len;
        while pos > 0 {
            pos -= 1;
            let bit = ((code >> pos) & 1) as usize;
            if pos == 0 {
                // Leaves are encoded as -(symbol + 1), so symbol 0 is -1.
                nodes[node].child[bit] = -((sym + 1) as i16);
            } else {
                let edge = nodes[node].child[bit];
                if edge == 0 {
                    assert!(count < NODE_CAP);
                    nodes[node].child[bit] = (count + 1) as i16;
                    node = count;
                    count += 1;
                } else {
                    assert!(edge > 0);
                    node = (edge - 1) as usize;
                }
            }
        }
        sym += 1;
    }
    nodes
}

static TREE: [Node; NODE_CAP] = build_tree();

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HuffmanError {
    OutputTooLarge,
    EosInInput,
    BadPadding,
}

/// Decode one Huffman-coded string into `out`.
///
/// `max_out` is the total permitted length of `out`, not just of this string.
/// The input is bounded by HPACK's header-block cap before this is called.
pub fn decode(input: &[u8], out: &mut Vec<u8>, max_out: usize) -> Result<(), HuffmanError> {
    let mut node = 0usize;
    let mut partial_len = 0u8;
    let mut partial_all_ones = true;

    for &byte in input {
        let mut bitpos = 8u8;
        while bitpos > 0 {
            bitpos -= 1;
            let bit = ((byte >> bitpos) & 1) as usize;
            partial_len = partial_len.saturating_add(1);
            if bit == 0 {
                partial_all_ones = false;
            }
            let edge = TREE[node].child[bit];
            if edge < 0 {
                let sym = ((-edge) - 1) as usize;
                if sym == 256 {
                    return Err(HuffmanError::EosInInput);
                }
                if out.len() >= max_out {
                    return Err(HuffmanError::OutputTooLarge);
                }
                out.push(sym as u8);
                node = 0;
                partial_len = 0;
                partial_all_ones = true;
            } else if edge > 0 {
                node = (edge - 1) as usize;
            } else {
                // The generated RFC tree is complete; reaching this branch
                // means the table/decoder construction itself is broken.
                return Err(HuffmanError::BadPadding);
            }
        }
    }

    if partial_len == 0 {
        return Ok(());
    }
    // EOS is thirty one-bits.  Therefore legal padding is at most seven
    // one-bits; anything else is either too long or is not an EOS prefix.
    if partial_len <= 7 && partial_all_ones {
        Ok(())
    } else {
        Err(HuffmanError::BadPadding)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn dec(hexbytes: &[u8]) -> Result<Vec<u8>, HuffmanError> {
        let mut out = Vec::new();
        decode(hexbytes, &mut out, 1024).map(|_| out)
    }

    #[test]
    fn decodes_rfc_example_strings() {
        assert_eq!(
            dec(&[0xf1, 0xe3, 0xc2, 0xe5, 0xf2, 0x3a, 0x6b, 0xa0, 0xab, 0x90, 0xf4, 0xff]).unwrap(),
            b"www.example.com"
        );
        assert_eq!(
            dec(&[0xa8, 0xeb, 0x10, 0x64, 0x9c, 0xbf]).unwrap(),
            b"no-cache"
        );
        assert_eq!(
            dec(&[0x25, 0xa8, 0x49, 0xe9, 0x5b, 0xa9, 0x7d, 0x7f]).unwrap(),
            b"custom-key"
        );
    }

    #[test]
    fn accepts_short_all_ones_padding() {
        // '0' is five zero bits; three one bits are legal EOS-prefix padding.
        assert_eq!(dec(&[0x07]).unwrap(), b"0");
    }

    #[test]
    fn rejects_zero_padding_and_long_padding() {
        assert_eq!(dec(&[0x00]), Err(HuffmanError::BadPadding));
        // Eight one-bits never complete a symbol, so they are too long.
        assert_eq!(dec(&[0xff]), Err(HuffmanError::BadPadding));
    }

    #[test]
    fn rejects_eos_symbol() {
        // EOS is thirty one-bits.  The final two one bits would otherwise be
        // legal padding, but completing EOS itself is explicitly forbidden.
        assert_eq!(
            dec(&[0xff, 0xff, 0xff, 0xfc]),
            Err(HuffmanError::EosInInput)
        );
    }

    #[test]
    fn output_limit_is_enforced() {
        let mut out = Vec::new();
        assert_eq!(
            decode(&[0x07], &mut out, 0),
            Err(HuffmanError::OutputTooLarge)
        );
    }
}
