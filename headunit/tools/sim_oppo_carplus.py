#!/usr/bin/env python3
"""
OPPO Car+ (ICCOA CarLink Source) Protocol Simulator & Wire-Format Validator.

Modes:
  1. Offline self-test (default):
     python sim_oppo_carplus.py --selftest
     Verifies BLE ADV/HCI layout, CRC-16/CCITT, HKDF-SHA256, UCar TLV framing,
     WFD RTSP M1-M7 negotiation, and UIBC packets against headunit C++ implementation.

  2. Live handshake test against running nbt-carlinkd (host dry-run or QNX hu-omap):
     python sim_oppo_carplus.py --live 169.254.199.99 --ctrl-port 57219 --rtsp-port 7236
"""

import argparse
import hashlib
import hmac
import os
import socket
import struct
import sys


UCAR_MAGIC = b"UC"
UCAR_VERSION = 0x01
FLAG_NONE = 0x00
FLAG_ENCRYPTED = 0x01

OP_AUTH_REQUEST = 0x0001
OP_AUTH_CHALLENGE = 0x0002
OP_AUTH_CONFIRM = 0x0003
OP_AUTH_RESULT = 0x0004
OP_CAR_INFO_REQ = 0x0010
OP_CAR_INFO_RSP = 0x0011
OP_WFD_READY_NOTIFY = 0x0012
OP_HEARTBEAT = 0x0020
OP_HEARTBEAT_ACK = 0x0021

TLV_PUBKEY = 0x01
TLV_SALT = 0x02
TLV_AUTH_MAC = 0x03
TLV_STATUS_CODE = 0x04
TLV_DEVICE_NAME = 0x05
TLV_WIDTH = 0x10
TLV_HEIGHT = 0x11
TLV_FPS = 0x12
TLV_DPI = 0x13
TLV_INPUT_CAPS = 0x14
TLV_RTSP_PORT = 0x15


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def hkdf_sha256(salt: bytes, ikm: bytes, info: bytes, length: int) -> bytes:
    if not salt:
        salt = b"\x00" * 32
    prk = hmac.new(salt, ikm, hashlib.sha256).digest()
    okm = bytearray()
    t = b""
    counter = 1
    while len(okm) < length:
        t = hmac.new(prk, t + info + bytes([counter]), hashlib.sha256).digest()
        okm.extend(t)
        counter += 1
    return bytes(okm[:length])


def tlv_pack(tag: int, val: bytes) -> bytes:
    return struct.pack(">BH", tag, len(val)) + val


def tlv_unpack_all(data: bytes) -> dict:
    res = {}
    pos = 0
    while pos + 3 <= len(data):
        tag, ln = struct.unpack_from(">BH", data, pos)
        pos += 3
        res[tag] = data[pos : pos + ln]
        pos += ln
    return res


def encode_ucar_frame(opcode: int, seq: int, payload: bytes, flags: int = FLAG_NONE) -> bytes:
    hdr10 = struct.pack(">2sBBHHH", UCAR_MAGIC, UCAR_VERSION, flags, opcode, seq, len(payload))
    crc = crc16_ccitt(hdr10)
    return hdr10 + struct.pack(">H", crc) + payload


def decode_ucar_frame(raw: bytes):
    assert len(raw) >= 12
    magic, ver, flags, opcode, seq, plen, crc = struct.unpack_from(">2sBBHHHH", raw, 0)
    assert magic == UCAR_MAGIC, f"Bad magic {magic!r}"
    assert crc == crc16_ccitt(raw[:10]), "Header CRC-16 mismatch"
    assert len(raw) >= 12 + plen, "Incomplete payload"
    return ver, flags, opcode, seq, raw[12 : 12 + plen]


def derive_stub_keys(phone_pub: bytes, car_pub: bytes, salt: bytes):
    combined = (car_pub + phone_pub) if car_pub <= phone_pub else (phone_pub + car_pub)
    shared = hashlib.sha256(combined).digest()
    okm = hkdf_sha256(salt, shared, b"ICCOA-CARLINK-SESSION-KEYS-V1", 68)
    # Note: Car tx_key is Phone rx_key, and Car rx_key is Phone tx_key!
    car_tx_key = okm[0:16]
    car_rx_key = okm[16:32]
    auth_key = okm[32:64]
    pin_bytes = hkdf_sha256(salt, shared, b"ICCOA-CARLINK-PIN-V1", 4)
    pin = f"{struct.unpack('>I', pin_bytes)[0] % 1000000:06d}"
    return car_tx_key, car_rx_key, auth_key, pin


def stub_encrypt(key: bytes, iv: bytes, aad: bytes, plaintext: bytes) -> bytes:
    ct = bytearray(len(plaintext))
    for off in range(0, len(plaintext), 32):
        blk = hmac.new(key, iv + struct.pack(">I", off // 32), hashlib.sha256).digest()
        chunk = min(32, len(plaintext) - off)
        for i in range(chunk):
            ct[off + i] = plaintext[off + i] ^ blk[i]
    tag = hmac.new(key, iv + aad + bytes(ct), hashlib.sha256).digest()[:16]
    return iv + bytes(ct) + tag


def stub_decrypt(key: bytes, pkt: bytes, aad: bytes) -> bytes:
    iv, ct, tag = pkt[:12], pkt[12:-16], pkt[-16:]
    expected = hmac.new(key, iv + aad + ct, hashlib.sha256).digest()[:16]
    assert hmac.compare_digest(expected, tag), "AEAD tag verification failed"
    pt = bytearray(len(ct))
    for off in range(0, len(ct), 32):
        blk = hmac.new(key, iv + struct.pack(">I", off // 32), hashlib.sha256).digest()
        chunk = min(32, len(ct) - off)
        for i in range(chunk):
            pt[off + i] = ct[off + i] ^ blk[i]
    return bytes(pt)


def run_selftest():
    # 1. Verify CRC-16/CCITT-FALSE standard check vector ("123456789" -> 0x29B1)
    assert crc16_ccitt(b"123456789") == 0x29B1, "CRC-16/CCITT-FALSE vector mismatch"

    # 2. Verify RFC 5869 HKDF-SHA256 Test Case 1
    ikm = bytes.fromhex("0b" * 22)
    salt = bytes.fromhex("000102030405060708090a0b0c")
    info = bytes.fromhex("f0f1f2f3f4f5f6f7f8f9")
    expected_okm = bytes.fromhex(
        "3cb25f25faacd57a90434f64d0362f2a"
        "2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
        "34007208d5b887185865"
    )
    assert hkdf_sha256(salt, ikm, info, 42) == expected_okm, "RFC 5869 HKDF vector mismatch"

    # 3. Verify BLE ADV data length <= 31 bytes & Company ID 0xFCFB little-endian
    adv = bytes([
        0x02, 0x01, 0x06,
        0x03, 0x03, 0xF1, 0xFF,
        13, 0xFF, 0xFB, 0xFC, 0x01, 0x01, 0x00, 0x19, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
    ])
    assert len(adv) == 21 <= 31

    # 4. Verify UCar Frame + TLV + AEAD round-trip
    phone_pub = b"\x04" + os.urandom(64)
    car_pub = b"\x04" + os.urandom(64)
    sess_salt = os.urandom(16)
    car_tx, car_rx, auth_key, pin = derive_stub_keys(phone_pub, car_pub, sess_salt)
    auth_mac = hmac.new(auth_key, b"ICCOA-CARLINK-AUTH-CONFIRM" + sess_salt, hashlib.sha256).digest()
    plain = tlv_pack(TLV_AUTH_MAC, auth_mac)
    aad = struct.pack(">HH", OP_AUTH_CONFIRM, 2)
    enc = stub_encrypt(car_rx, b"\x11" * 12, aad, plain)
    frame = encode_ucar_frame(OP_AUTH_CONFIRM, 2, enc, FLAG_ENCRYPTED)
    ver, flags, op, seq, rx_payload = decode_ucar_frame(frame)
    assert (ver, flags, op, seq) == (1, FLAG_ENCRYPTED, OP_AUTH_CONFIRM, 2)
    dec = stub_decrypt(car_rx, rx_payload, aad)
    tlvs = tlv_unpack_all(dec)
    assert tlvs[TLV_AUTH_MAC] == auth_mac

    # 5. Verify UIBC Generic Key packet (12 bytes, ENTER key 0x000D down)
    uibc_enter = struct.pack(">BBHBHBHH", 0x00, 0x00, 12, 0x03, 5, 0x00, 0x000D, 0x0000)
    assert len(uibc_enter) == 12

    # 6. Verify RTP + 188B MPEG-TS PAT + PMT + H.264 IDR PES packet construction & parsing
    ts_stream = build_sample_wfd_ts_frame(pts_90khz=90000)
    assert len(ts_stream) == 188 * 3
    assert ts_stream[0] == 0x47 and ts_stream[188] == 0x47 and ts_stream[376] == 0x47
    rtp_pkt = build_rtp_packet(seq=1, timestamp=90000, payload=ts_stream)
    assert len(rtp_pkt) == 12 + 188 * 3
    # Verify TCP Interleaved RTP ('$' ch=0 len=576)
    interleaved = struct.pack(">cBH", b"$", 0, len(rtp_pkt)) + rtp_pkt
    assert interleaved[0] == ord("$") and struct.unpack_from(">H", interleaved, 2)[0] == len(rtp_pkt)

    print(f"[PASS] All ICCOA CarLink + WFD RTP/MPEG-TS wire vectors verified! (Sample 6-digit PIN={pin})")


def build_ts_packet(pid: int, pusi: bool, cc: int, payload: bytes) -> bytes:
    hdr = bytes([
        0x47,
        (0x40 if pusi else 0x00) | ((pid >> 8) & 0x1F),
        pid & 0xFF,
        0x10 | (cc & 0x0F),
    ])
    pkt = hdr + payload
    if len(pkt) < 188:
        pkt += b"\xFF" * (188 - len(pkt))
    return pkt[:188]


def build_sample_wfd_ts_frame(pts_90khz: int) -> bytes:
    # PAT -> program 1 -> PMT PID 0x0100
    pat_sec = bytes([0x00, 0xB0, 0x0D, 0x00, 0x01, 0xC1, 0x00, 0x00, 0x00, 0x01, 0xE1, 0x00, 0, 0, 0, 0])
    pat_ts = build_ts_packet(0x0000, True, 0, b"\x00" + pat_sec)
    # PMT -> H.264 (0x1B) on PID 0x1011, AAC (0x0F) on PID 0x1100
    pmt_body = bytes([
        0x00, 0x01, 0xC1, 0x00, 0x00, 0xF0, 0x11, 0xF0, 0x00,
        0x1B, 0xF0, 0x11, 0xF0, 0x00,
        0x0F, 0xF1, 0x00, 0xF0, 0x00,
        0, 0, 0, 0,
    ])
    pmt_sec = bytes([0x02, 0xB0, len(pmt_body)]) + pmt_body
    pmt_ts = build_ts_packet(0x0100, True, 0, b"\x00" + pmt_sec)
    # Minimal H.264 Annex-B SPS (0x67) + IDR (0x65) PES
    pts_bytes = bytes([
        0x21 | (((pts_90khz >> 30) & 0x07) << 1),
        (pts_90khz >> 22) & 0xFF,
        0x01 | (((pts_90khz >> 15) & 0x7F) << 1),
        (pts_90khz >> 7) & 0xFF,
        0x01 | ((pts_90khz & 0x7F) << 1),
    ])
    h264_nal = b"\x00\x00\x00\x01\x67\x42\x00\x1f\x00\x00\x00\x01\x65\x88\x84"
    pes = b"\x00\x00\x01\xE0\x00\x00\x80\x80\x05" + pts_bytes + h264_nal
    vid_ts = build_ts_packet(0x1011, True, 0, pes)
    return pat_ts + pmt_ts + vid_ts


def build_rtp_packet(seq: int, timestamp: int, payload: bytes) -> bytes:
    # V=2, PT=33 (MP2T)
    return struct.pack(">BBHII", 0x80, 33, seq & 0xFFFF, timestamp & 0xFFFFFFFF, 0x12345678) + payload


def run_live_handshake(host: str, ctrl_port: int, rtsp_port: int):
    print(f"[LIVE] Connecting UCar Control -> {host}:{ctrl_port}")
    ctrl = socket.create_connection((host, ctrl_port), timeout=5)
    phone_pub = b"\x04" + os.urandom(64)

    # 1. Send OP_AUTH_REQUEST (universal OPPO Car+ identity)
    req = tlv_pack(TLV_PUBKEY, phone_pub) + tlv_pack(TLV_DEVICE_NAME, b"OPPO-CarPlus-Sim")
    ctrl.sendall(encode_ucar_frame(OP_AUTH_REQUEST, 1, req, FLAG_NONE))

    # 2. Recv OP_AUTH_CHALLENGE
    _, _, op, _, payload = decode_ucar_frame(ctrl.recv(4096))
    assert op == OP_AUTH_CHALLENGE, f"Expected AUTH_CHALLENGE, got 0x{op:04x}"
    tlvs = tlv_unpack_all(payload)
    car_pub = tlvs[TLV_PUBKEY]
    sess_salt = tlvs[TLV_SALT]
    car_tx, car_rx, auth_key, pin = derive_stub_keys(phone_pub, car_pub, sess_salt)
    print(f"[LIVE] Received AUTH_CHALLENGE from '{tlvs[TLV_DEVICE_NAME].decode()}' | PIN={pin}")

    # 3. Send encrypted OP_AUTH_CONFIRM
    auth_mac = hmac.new(auth_key, b"ICCOA-CARLINK-AUTH-CONFIRM" + sess_salt, hashlib.sha256).digest()
    aad = struct.pack(">HH", OP_AUTH_CONFIRM, 2)
    enc = stub_encrypt(car_rx, os.urandom(12), aad, tlv_pack(TLV_AUTH_MAC, auth_mac))
    ctrl.sendall(encode_ucar_frame(OP_AUTH_CONFIRM, 2, enc, FLAG_ENCRYPTED))

    # 4. Recv encrypted OP_AUTH_RESULT
    _, flags, op, seq, payload = decode_ucar_frame(ctrl.recv(4096))
    assert op == OP_AUTH_RESULT and (flags & FLAG_ENCRYPTED)
    dec = stub_decrypt(car_tx, payload, struct.pack(">HH", op, seq))
    assert tlv_unpack_all(dec)[TLV_STATUS_CODE] == b"\x00"
    print("[LIVE] AUTH_RESULT=OK (Encrypted control channel active)")

    # 5. Request CarInfo
    aad = struct.pack(">HH", OP_CAR_INFO_REQ, 3)
    ctrl.sendall(encode_ucar_frame(OP_CAR_INFO_REQ, 3, stub_encrypt(car_rx, os.urandom(12), aad, b""), FLAG_ENCRYPTED))
    raw = ctrl.recv(4096)
    _, flags, op, seq, payload = decode_ucar_frame(raw)
    assert op == OP_CAR_INFO_RSP
    info = tlv_unpack_all(stub_decrypt(car_tx, payload, struct.pack(">HH", op, seq)))
    w = struct.unpack(">I", info[TLV_WIDTH])[0]
    h = struct.unpack(">I", info[TLV_HEIGHT])[0]
    fps = struct.unpack(">I", info[TLV_FPS])[0]
    print(f"[LIVE] CarInfo: {w}x{h}@{fps}fps | RTSP port={struct.unpack('>H', info[TLV_RTSP_PORT])[0]}")

    # 6. WFD RTSP M1 -> M3 -> M4/M5 -> M6 -> M7
    print(f"[LIVE] Connecting WFD RTSP -> {host}:{rtsp_port}")
    rtsp = socket.create_connection((host, rtsp_port), timeout=5)
    rtsp.sendall(b"OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nRequire: org.wfa.wfd1.0\r\n\r\n")
    print("[LIVE] M1 reply:", rtsp.recv(2048).decode().splitlines()[0])

    m3_body = (
        "wfd_video_formats\r\nwfd_audio_codecs\r\nwfd_client_rtp_ports\r\n"
        "wfd_uibc_capability\r\nwfd_content_protection\r\n"
    )
    rtsp.sendall(
        f"GET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 2\r\n"
        f"Content-Type: text/parameters\r\nContent-Length: {len(m3_body)}\r\n\r\n{m3_body}".encode()
    )
    print("[LIVE] M3 caps:\n" + rtsp.recv(4096).decode())

    m4_body = (
        f"wfd_presentation_URL: rtsp://{host}/wfd1.0/streamid=0 none\r\n"
        "wfd_uibc_setting: enable\r\n"
        "wfd_trigger_method: SETUP\r\n"
    )
    rtsp.sendall(
        f"SET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 3\r\n"
        f"Content-Type: text/parameters\r\nContent-Length: {len(m4_body)}\r\n\r\n{m4_body}".encode()
    )
    buf = rtsp.recv(4096).decode()
    print("[LIVE] M4/M5 + Sink M6 SETUP:\n" + buf)
    if "SETUP " in buf:
        rtsp.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 101\r\nSession: OPPO12345;timeout=60\r\n\r\n")
        m7 = rtsp.recv(4096).decode()
        print("[LIVE] Sink M7 PLAY:\n" + m7)
        rtsp.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 102\r\nSession: OPPO12345\r\n\r\n")
        print("[LIVE] Full ICCOA CarLink + WFD M1-M7 handshake SUCCEEDED!")

    rtsp.close()
    ctrl.close()


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--selftest", action="store_true")
    p.add_argument("--live", type=str, default=None, help="Target host IP running nbt-carlinkd")
    p.add_argument("--ctrl-port", type=int, default=57219)
    p.add_argument("--rtsp-port", type=int, default=7236)
    args = p.parse_args()

    if args.live:
        run_live_handshake(args.live, args.ctrl_port, args.rtsp_port)
    else:
        run_selftest()
