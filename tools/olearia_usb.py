#!/usr/bin/env python3
"""Olearia USB-CDC framed protocol client (matches src/host/UsbProtocol.hpp & WebSerial)."""

import argparse
import os
import struct
import sys
import zlib

MAGIC = b"OU"
MAX_PAYLOAD = 512

CMD_PING = 0x01
CMD_STATUS = 0x02
CMD_GET_CRASH = 0x03
CMD_UPLOAD_BEGIN = 0x10
CMD_UPLOAD_CHUNK = 0x11
CMD_UPLOAD_END = 0x12
CMD_RUN_HOT = 0x13
RESP_OK = 0x80
RESP_ERR = 0x81


def encode_frame(cmd: int, seq: int, payload: bytes = b"") -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError(f"payload too large: {len(payload)} > {MAX_PAYLOAD}")
    hdr = struct.pack("<BBH", cmd, seq & 0xFF, len(payload))
    crc = zlib.crc32(hdr + payload) & 0xFFFFFFFF
    return MAGIC + hdr + payload + struct.pack("<I", crc)


def decode_frame(raw: bytes):
    if len(raw) < 10 or raw[:2] != MAGIC:
        raise ValueError("invalid magic or truncated frame")
    cmd, seq, length = struct.unpack_from("<BBH", raw, 2)
    if len(raw) != 6 + length + 4:
        raise ValueError(f"frame length mismatch: got {len(raw)}, expected {6 + length + 4}")
    body = raw[2 : 6 + length]
    expected = struct.unpack_from("<I", raw, 6 + length)[0]
    actual = zlib.crc32(body) & 0xFFFFFFFF
    if actual != expected:
        raise ValueError(f"CRC mismatch: got 0x{actual:08x}, expected 0x{expected:08x}")
    return cmd, seq, raw[6 : 6 + length]


def build_upload_frames(olr_bytes: bytes, filename: str, chunk_size: int = 480) -> list:
    if chunk_size <= 0 or chunk_size + 4 > MAX_PAYLOAD:
        raise ValueError("chunk_size must be in 1..508")
    crc = zlib.crc32(olr_bytes) & 0xFFFFFFFF
    name_b = filename.encode("ascii", errors="ignore")[:31].ljust(32, b"\x00")
    seq = 0
    frames = [encode_frame(CMD_UPLOAD_BEGIN, seq, struct.pack("<II", len(olr_bytes), crc) + name_b)]
    seq += 1
    for off in range(0, len(olr_bytes), chunk_size):
        chunk = olr_bytes[off : off + chunk_size]
        frames.append(encode_frame(CMD_UPLOAD_CHUNK, seq, struct.pack("<I", off) + chunk))
        seq = (seq + 1) & 0xFF
    frames.append(encode_frame(CMD_UPLOAD_END, seq))
    seq = (seq + 1) & 0xFF
    frames.append(encode_frame(CMD_RUN_HOT, seq))
    return frames


def run_loopback_selftest(olr_path: str = "") -> int:
    data = open(olr_path, "rb").read() if olr_path else bytes(range(256)) * 5
    name = os.path.basename(olr_path) if olr_path else "loopback.olr"
    frames = build_upload_frames(data, name)

    reasm = bytearray()
    expected_len = 0
    expected_crc = 0
    for f in frames:
        cmd, _seq, payload = decode_frame(f)
        if cmd == CMD_UPLOAD_BEGIN:
            expected_len, expected_crc = struct.unpack_from("<II", payload, 0)
            reasm = bytearray(expected_len)
        elif cmd == CMD_UPLOAD_CHUNK:
            off = struct.unpack_from("<I", payload, 0)[0]
            chunk = payload[4:]
            reasm[off : off + len(chunk)] = chunk
        elif cmd == CMD_UPLOAD_END:
            actual_crc = zlib.crc32(reasm) & 0xFFFFFFFF
            assert actual_crc == expected_crc, f"CRC fail: 0x{actual_crc:08x} != 0x{expected_crc:08x}"
            assert bytes(reasm) == data, "payload mismatch"
    print(f"[USB LOOPBACK OK] {name} | bytes={len(data)} | frames={len(frames)} | crc=0x{expected_crc:08x}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Olearia USB-CDC hot-loader & telemetry client.")
    ap.add_argument("--loopback", action="store_true", help="Run offline protocol loopback test")
    ap.add_argument("--port", default="", help="Serial device path (e.g. /dev/tty.usbmodem*)")
    ap.add_argument("--upload", default="", help="Path to .olr file to upload to SDRAM Hot Bank")
    args = ap.parse_args()

    if args.loopback:
        return run_loopback_selftest(args.upload)

    if not args.port or not args.upload:
        ap.error("Provide --loopback, or both --port and --upload.")

    try:
        import serial  # type: ignore
    except ImportError:
        print("pyserial is required for hardware uploads: pip install pyserial", file=sys.stderr)
        return 1

    data = open(args.upload, "rb").read()
    frames = build_upload_frames(data, os.path.basename(args.upload))
    with serial.Serial(args.port, 115200, timeout=1.0) as ser:
        for f in frames:
            ser.write(f)
            resp = ser.read(16)
            if not resp:
                print("Timeout waiting for device ACK", file=sys.stderr)
                return 1
            rcmd, _rseq, rpay = decode_frame(resp)
            if rcmd != RESP_OK:
                code = rpay[0] if rpay else -1
                print(f"Device returned ERR code={code}", file=sys.stderr)
                return 1
    print(f"[USB UPLOAD OK] {args.upload} ({len(data)} B, {len(frames)} frames)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
