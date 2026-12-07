use super::*;
use crate::frame;
use crate::hpack::HeaderRef;

fn server_frame(ty: u8, flags: u8, stream_id: u32, payload: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    frame::write_frame(&mut out, ty, flags, stream_id, payload).unwrap();
    out
}

fn parse_frames(mut bytes: &[u8]) -> Vec<(u8, u8, u32, Vec<u8>)> {
    let mut out = Vec::new();
    while bytes.len() >= FRAME_HEADER_LEN {
        let h = FrameHeader::parse(&bytes[..FRAME_HEADER_LEN]).unwrap();
        let end = FRAME_HEADER_LEN + h.len as usize;
        out.push((
            h.ty,
            h.flags,
            h.stream_id,
            bytes[FRAME_HEADER_LEN..end].to_vec(),
        ));
        bytes = &bytes[end..];
    }
    assert!(bytes.is_empty(), "trailing partial frame: {bytes:02x?}");
    out
}

fn drain(conn: &mut Connection) -> Vec<u8> {
    let mut out = Vec::new();
    loop {
        let mut chunk = [0u8; 4096];
        let n = conn.write_output(&mut chunk).unwrap();
        if n == 0 {
            break;
        }
        out.extend_from_slice(&chunk[..n]);
    }
    out
}

fn response_block(status: &'static [u8], regular: &[(&'static [u8], &'static [u8])]) -> Vec<u8> {
    let mut refs = Vec::new();
    refs.push(HeaderRef::new(b":status", status));
    for (n, v) in regular {
        refs.push(HeaderRef::new(n, v));
    }
    hpack::encode_block(&refs).unwrap()
}

fn start_get(conn: &mut Connection) -> u32 {
    conn.start_request(b"GET", b"https", b"example.test", b"/", &[], b"")
        .unwrap()
}

fn new_conn_with_server_settings() -> Connection {
    let mut conn = Connection::new().unwrap();
    let initial = drain(&mut conn);
    assert!(initial.starts_with(CLIENT_PREFACE));
    let initial_frames = parse_frames(&initial[CLIENT_PREFACE.len()..]);
    assert_eq!(initial_frames.len(), 1);
    assert_eq!(initial_frames[0].0, FRAME_SETTINGS);
    conn.input(&server_frame(FRAME_SETTINGS, 0, 0, &[]))
        .unwrap();
    let ack = parse_frames(&drain(&mut conn));
    assert_eq!(ack.len(), 1);
    assert_eq!(
        (ack[0].0, ack[0].1, ack[0].2),
        (FRAME_SETTINGS, FLAG_ACK, 0)
    );
    conn
}

#[test]
fn fragmented_simple_get_response_round_trip() {
    let mut conn = new_conn_with_server_settings();
    let extra = [HeaderRef::new(b"user-agent", b"kestrel-test")];
    let id = conn
        .start_request(b"GET", b"https", b"example.test", b"/", &extra, b"")
        .unwrap();
    assert_eq!(id, 1);

    let request = parse_frames(&drain(&mut conn));
    assert_eq!(request.len(), 1);
    assert_eq!(request[0].0, FRAME_HEADERS);
    assert_eq!(request[0].1, FLAG_END_HEADERS | FLAG_END_STREAM);
    let mut request_decoder = hpack::Decoder::new(hpack::DEFAULT_TABLE_CAP);
    let decoded = request_decoder.decode_block(&request[0].3).unwrap();
    assert_eq!(decoded[0].name, b":method");
    assert_eq!(decoded[0].value, b"GET");
    assert_eq!(decoded[1].name, b":scheme");
    assert_eq!(decoded[1].value, b"https");
    assert_eq!(decoded[2].name, b":authority");
    assert_eq!(decoded[2].value, b"example.test");
    assert_eq!(decoded[3].name, b":path");
    assert_eq!(decoded[3].value, b"/");
    assert_eq!(decoded[4].name, b"user-agent");
    assert_eq!(decoded[4].value, b"kestrel-test");

    let block = response_block(
        b"200",
        &[
            (b"content-type", b"text/plain"),
            (b"content-length", b"11"),
            (b"x-test", b"yes"),
        ],
    );
    let mut wire = server_frame(FRAME_HEADERS, FLAG_END_HEADERS, id, &block);
    wire.extend_from_slice(&server_frame(
        FRAME_DATA,
        FLAG_END_STREAM,
        id,
        b"hello world",
    ));
    for chunk in wire.chunks(3) {
        conn.input(chunk).unwrap();
    }

    assert_eq!(conn.stream_status(id), Some(200));
    assert_eq!(conn.stream_flags(id), STREAM_F_HEADERS | STREAM_F_COMPLETE);
    let headers = conn.stream_headers(id).unwrap();
    let text = core::str::from_utf8(headers).unwrap();
    assert!(text.contains("content-type: text/plain\n"));
    assert!(text.contains("content-length: 11\n"));
    assert!(text.contains("x-test: yes\n"));
    assert!(!text.contains(":status"));

    let mut body = Vec::new();
    loop {
        let mut chunk = [0u8; 4];
        let n = conn.stream_body_read(id, &mut chunk).unwrap();
        if n == 0 {
            break;
        }
        body.extend_from_slice(&chunk[..n]);
    }
    assert_eq!(body, b"hello world");
    assert_eq!(conn.conn_recv_window(), DEFAULT_WINDOW_SIZE);
    // The stream is already closed after END_STREAM, so only the still-useful
    // connection-level credit must be returned.

    let updates = parse_frames(&drain(&mut conn));
    assert!(updates
        .iter()
        .any(|f| f.0 == FRAME_WINDOW_UPDATE && f.2 == 0));
    conn.release_stream(id);
    assert_eq!(conn.stream_flags(id), 0);
    assert!(conn.can_reuse());
}

#[test]
fn continuation_headers_and_trailers() {
    let mut conn = new_conn_with_server_settings();
    let id = start_get(&mut conn);
    let _ = drain(&mut conn);

    let block = response_block(b"200", &[(b"content-type", b"text/plain")]);
    let split = block.len() / 2;
    let mut wire = server_frame(FRAME_HEADERS, 0, id, &block[..split]);
    wire.extend_from_slice(&server_frame(
        FRAME_CONTINUATION,
        FLAG_END_HEADERS,
        id,
        &block[split..],
    ));
    wire.extend_from_slice(&server_frame(FRAME_DATA, 0, id, b"abc"));
    let trailers = hpack::encode_block(&[HeaderRef::new(b"x-checksum", b"ok")]).unwrap();
    wire.extend_from_slice(&server_frame(
        FRAME_HEADERS,
        FLAG_END_HEADERS | FLAG_END_STREAM,
        id,
        &trailers,
    ));
    conn.input(&wire).unwrap();

    assert_eq!(conn.stream_status(id), Some(200));
    assert_eq!(conn.stream_flags(id), STREAM_F_HEADERS | STREAM_F_COMPLETE);
    let headers = core::str::from_utf8(conn.stream_headers(id).unwrap()).unwrap();
    assert!(headers.contains("content-type: text/plain\n"));
    assert!(headers.contains("x-checksum: ok\n"));
}

#[test]
fn informational_response_is_not_final() {
    let mut conn = new_conn_with_server_settings();
    let id = start_get(&mut conn);
    let _ = drain(&mut conn);
    let interim = response_block(b"103", &[(b"link", b"</x>; rel=preload")]);
    let final_block = response_block(b"200", &[(b"content-length", b"0")]);
    let mut wire = server_frame(FRAME_HEADERS, FLAG_END_HEADERS, id, &interim);
    wire.extend_from_slice(&server_frame(
        FRAME_HEADERS,
        FLAG_END_HEADERS | FLAG_END_STREAM,
        id,
        &final_block,
    ));
    conn.input(&wire).unwrap();
    assert_eq!(conn.stream_status(id), Some(200));
    let headers = core::str::from_utf8(conn.stream_headers(id).unwrap()).unwrap();
    assert!(!headers.contains("rel=preload"));
    assert!(headers.contains("content-length: 0\n"));
}

#[test]
fn content_length_mismatch_fails_stream() {
    let mut conn = new_conn_with_server_settings();
    let id = start_get(&mut conn);
    let _ = drain(&mut conn);
    let block = response_block(b"200", &[(b"content-length", b"5")]);
    let mut wire = server_frame(FRAME_HEADERS, FLAG_END_HEADERS, id, &block);
    wire.extend_from_slice(&server_frame(FRAME_DATA, FLAG_END_STREAM, id, b"hi"));
    conn.input(&wire).unwrap();
    assert_ne!(conn.stream_flags(id) & STREAM_F_FAILED, 0);
    let (code, reason) = conn.stream_error(id).unwrap();
    assert_eq!(code, ERR_PROTOCOL_ERROR);
    assert!(reason.contains("content-length"));
}

#[test]
fn reset_and_goaway_are_reported() {
    let mut conn = new_conn_with_server_settings();
    let id = start_get(&mut conn);
    let _ = drain(&mut conn);
    conn.input(&server_frame(
        FRAME_RST_STREAM,
        0,
        id,
        &ERR_CANCEL.to_be_bytes(),
    ))
    .unwrap();
    assert_eq!(
        conn.stream_flags(id) & (STREAM_F_FAILED | STREAM_F_RESET),
        STREAM_F_FAILED | STREAM_F_RESET
    );
    assert_eq!(conn.stream_error(id).unwrap().0, ERR_CANCEL);

    let id2 = conn
        .start_request(b"GET", b"https", b"example.test", b"/second", &[], b"")
        .unwrap();
    let mut payload = Vec::new();
    payload.extend_from_slice(&0u32.to_be_bytes());
    payload.extend_from_slice(&ERR_NO_ERROR.to_be_bytes());
    conn.input(&server_frame(FRAME_GOAWAY, 0, 0, &payload))
        .unwrap();
    assert!(!conn.can_reuse());
    assert_ne!(conn.stream_flags(id2) & STREAM_F_FAILED, 0);
}

#[test]
fn ping_is_acknowledged_and_bad_continuation_is_fatal() {
    let mut conn = new_conn_with_server_settings();
    conn.input(&server_frame(FRAME_PING, 0, 0, b"12345678"))
        .unwrap();
    let out = parse_frames(&drain(&mut conn));
    assert_eq!(out.len(), 1);
    assert_eq!(
        (out[0].0, out[0].1, out[0].3.as_slice()),
        (FRAME_PING, FLAG_ACK, &b"12345678"[..])
    );

    let id = start_get(&mut conn);
    let _ = drain(&mut conn);
    let block = response_block(b"200", &[]);
    conn.input(&server_frame(FRAME_HEADERS, 0, id, &block[..1]))
        .unwrap();
    let err = conn
        .input(&server_frame(FRAME_PING, 0, 0, b"abcdefgh"))
        .unwrap_err();
    assert!(matches!(err, ConnError::Protocol(_)));
    assert!(conn.fatal_error().is_some());
}

#[test]
fn padded_data_flow_control_credit_is_fully_returned() {
    let mut conn = new_conn_with_server_settings();
    let id = start_get(&mut conn);
    let _ = drain(&mut conn);
    let block = response_block(b"200", &[]);
    conn.input(&server_frame(FRAME_HEADERS, FLAG_END_HEADERS, id, &block))
        .unwrap();
    let mut padded = Vec::new();
    padded.push(3); // pad length octet, followed by data and three pad octets
    padded.extend_from_slice(b"abc");
    padded.extend_from_slice(&[0, 0, 0]);
    conn.input(&server_frame(
        FRAME_DATA,
        FLAG_PADDED | FLAG_END_STREAM,
        id,
        &padded,
    ))
    .unwrap();
    let mut out = [0u8; 3];
    assert_eq!(conn.stream_body_read(id, &mut out).unwrap(), 3);
    assert_eq!(&out, b"abc");
    assert_eq!(conn.conn_recv_window(), DEFAULT_WINDOW_SIZE);
}

#[test]
fn receive_window_overflow_is_a_connection_error() {
    let mut conn = new_conn_with_server_settings();
    let id = start_get(&mut conn);
    let _ = drain(&mut conn);
    let block = response_block(b"200", &[]);
    conn.input(&server_frame(FRAME_HEADERS, FLAG_END_HEADERS, id, &block))
        .unwrap();
    let payload = [0u8; DEFAULT_MAX_FRAME_SIZE as usize];
    let mut err = None;
    for _ in 0..4 {
        let wire = server_frame(FRAME_DATA, 0, id, &payload);
        if let Err(e) = conn.input(&wire) {
            err = Some(e);
            break;
        }
    }
    let err = err.expect("oversized receive did not fail");
    assert!(matches!(err, ConnError::FlowControl(_)), "got {err:?}");
    assert!(conn.fatal_error().is_some());
}

#[test]
fn outbound_post_body_is_window_and_frame_bounded() {
    let mut conn = new_conn_with_server_settings();
    let body = vec![0x61u8; 40_000];
    let id = conn
        .start_request(b"POST", b"https", b"example.test", b"/upload", &[], &body)
        .unwrap();
    let out = drain(&mut conn);
    let frames = parse_frames(&out);
    assert_eq!(frames[0].0, FRAME_HEADERS);
    assert_eq!(frames[0].1 & FLAG_END_STREAM, 0);
    let data: Vec<_> = frames.iter().filter(|f| f.0 == FRAME_DATA).collect();
    assert!(!data.is_empty());
    assert!(data
        .iter()
        .all(|f| f.3.len() <= DEFAULT_MAX_FRAME_SIZE as usize));
    assert_eq!(data.iter().map(|f| f.3.len()).sum::<usize>(), body.len());
    assert_eq!(data.last().unwrap().1 & FLAG_END_STREAM, FLAG_END_STREAM);
    assert!(data.iter().all(|f| f.2 == id));
}

#[test]
fn c_api_smoke_test() {
    unsafe {
        let conn = crate::kh2_conn_new();
        assert!(!conn.is_null());
        let mut stream = 0u32;
        let mut err = [0i8; 128];
        let rc = crate::kh2_conn_start_request(
            conn,
            c"GET".as_ptr(),
            c"https".as_ptr(),
            c"example.test".as_ptr(),
            c"/".as_ptr(),
            core::ptr::null(),
            0,
            core::ptr::null(),
            0,
            &mut stream,
            err.as_mut_ptr(),
            err.len(),
        );
        assert_eq!(rc, 0);
        assert_eq!(stream, 1);
        assert!(crate::kh2_conn_output_pending(conn) > 0);
        crate::kh2_conn_free(conn);
    }
}
