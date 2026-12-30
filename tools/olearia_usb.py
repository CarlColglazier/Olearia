#!/usr/bin/env python3
"""Olearia USB-CDC hot-loader, OLED capture & bench MIDI test client."""

import argparse
import os
import re
import struct
import sys
import time
import zlib

MAGIC = b"OU"
MAX_PAYLOAD = 512

CMD_PING = 0x01
CMD_STATUS = 0x02
CMD_GET_CRASH = 0x03
CMD_GET_OLED = 0x04
CMD_INJECT_MIDI = 0x05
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


def ssd1306_to_pgm(fb_1024: bytes) -> tuple[bytes, int]:
    """Convert 1024-byte SSD1306 page-major buffer into 128x64 P5 PGM bytes + lit pixel count."""
    if len(fb_1024) != 1024:
        raise ValueError(f"expected 1024-byte OLED buffer, got {len(fb_1024)}")
    pixels = bytearray(128 * 64)
    lit = 0
    for y in range(64):
        page_off = (y >> 3) * 128
        mask = 1 << (y & 7)
        row_off = y * 128
        for x in range(128):
            if fb_1024[page_off + x] & mask:
                pixels[row_off + x] = 255
                lit += 1
    return b"P5\n128 64\n255\n" + bytes(pixels), lit


def parse_midi_hex(spec: str) -> bytes:
    tokens = [t for t in re.split(r"[\s,;:]+", spec.strip()) if t]
    vals = [int(t, 16) & 0xFF for t in tokens]
    if len(vals) == 1:
        vals.extend([0, 0])
    elif len(vals) == 2:
        vals.append(0)
    if len(vals) < 3 or (len(vals) % 3) != 0:
        raise ValueError("--midi expects 1..3 hex bytes or multiples of 3 hex bytes (e.g. '90,3C,64')")
    return bytes(vals)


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

    pgm, lit = ssd1306_to_pgm(bytes([0x01] + [0x00] * 1023))
    assert lit == 1 and pgm.startswith(b"P5\n128 64\n255\n")
    assert parse_midi_hex("90,3C,64") == b"\x90\x3c\x64"
    print(f"[USB LOOPBACK OK] {name} | bytes={len(data)} | frames={len(frames)} | crc=0x{expected_crc:08x}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Olearia USB-CDC hot-loader, OLED capture & MIDI bench client.")
    ap.add_argument("--loopback", action="store_true", help="Run offline protocol loopback test")
    ap.add_argument("--port", default="", help="Serial device path (e.g. /dev/cu.usbmodem*)")
    ap.add_argument("--upload", default="", help="Path to .olr file to upload to SDRAM Hot Bank")
    ap.add_argument("--ping", action="store_true", help="Ping device and print protocol version")
    ap.add_argument("--status", action="store_true", help="Print live CPU%%, active applet, and jack-sense mask")
    ap.add_argument("--crash", action="store_true", help="Print captured BACKUP_SRAM CrashRecord")
    ap.add_argument("--oled", default="", help="Capture live 128x64 OLED screen to a .pgm file")
    ap.add_argument("--midi", default="", help="Inject hex MIDI triples (e.g. '90,3C,64' or 'FA')")
    ap.add_argument("--midi-clock", type=float, default=0.0, help="Stream synthetic 24-PPQN MIDI Clock at BPM")
    ap.add_argument("--clock-beats", type=int, default=4, help="Quarter-note beats to stream for --midi-clock")
    args = ap.parse_args()

    if args.loopback:
        return run_loopback_selftest(args.upload)

    if not args.port:
        ap.error("Provide --loopback, or --port with an action flag.")

    has_action = bool(
        args.upload or args.ping or args.status or args.crash or args.oled or args.midi or args.midi_clock > 0.0
    )
    if not has_action:
        ap.error("Provide at least one action: --upload, --ping, --status, --crash, --oled, --midi, or --midi-clock.")

    try:
        import serial  # type: ignore
    except ImportError:
        print("pyserial is required for hardware commands: uv run --with pyserial ...", file=sys.stderr)
        return 1

    def send_and_recv(ser, frame: bytes):
        ser.write(frame)
        hdr = ser.read(6)
        if len(hdr) < 6 or hdr[:2] != MAGIC:
            raise RuntimeError("Timeout or bad header waiting for device ACK")
        _cmd, _seq, length = struct.unpack_from("<BBH", hdr, 2)
        rest = ser.read(length + 4)
        if len(rest) < length + 4:
            raise RuntimeError("Truncated response frame")
        rcmd, _rseq, rpay = decode_frame(hdr + rest)
        if rcmd != RESP_OK:
            code = rpay[0] if rpay else -1
            raise RuntimeError(f"Device returned ERR code={code}")
        return rpay

    with serial.Serial(args.port, 115200, timeout=1.0) as ser:
        seq = 0
        if args.ping:
            rpay = send_and_recv(ser, encode_frame(CMD_PING, seq))
            seq = (seq + 1) & 0xFF
            ver = rpay[0] if rpay else -1
            print(f"[USB PING OK] proto_version={ver}")

        if args.midi:
            payload = parse_midi_hex(args.midi)
            rpay = send_and_recv(ser, encode_frame(CMD_INJECT_MIDI, seq, payload))
            seq = (seq + 1) & 0xFF
            cnt = rpay[0] if rpay else 0
            print(f"[USB MIDI OK] injected={cnt} events")

        if args.midi_clock > 0.0:
            bpm = max(20.0, min(300.0, args.midi_clock))
            tick_sec = 60.0 / (bpm * 24.0)
            total_ticks = max(1, args.clock_beats) * 24
            send_and_recv(ser, encode_frame(CMD_INJECT_MIDI, seq, b"\xfa\x00\x00"))
            seq = (seq + 1) & 0xFF
            t0 = time.monotonic()
            for k in range(total_ticks):
                target = t0 + (k + 1) * tick_sec
                now = time.monotonic()
                if target > now:
                    time.sleep(target - now)
                send_and_recv(ser, encode_frame(CMD_INJECT_MIDI, seq, b"\xf8\x00\x00"))
                seq = (seq + 1) & 0xFF
            print(f"[USB MIDI CLOCK OK] bpm={bpm:.1f} | ticks={total_ticks}")

        if args.status:
            rpay = send_and_recv(ser, encode_frame(CMD_STATUS, seq))
            seq = (seq + 1) & 0xFF
            if len(rpay) >= 4:
                cpu_pct, active_idx, flags, patched = struct.unpack_from("<BBBB", rpay, 0)
                print(
                    f"[USB STATUS] cpu={cpu_pct}% | active_idx={active_idx} "
                    f"| sd_mounted={bool(flags & 1)} | safe_mode={bool(flags & 2)} "
                    f"| tape_frozen={bool(flags & 4)} | in_patched=0x{patched:02x}"
                )

        if args.crash:
            rpay = send_and_recv(ser, encode_frame(CMD_GET_CRASH, seq))
            seq = (seq + 1) & 0xFF
            if len(rpay) >= 60:
                cfsr, hfsr, mmfar, bfar, pc, lr, crash_count = struct.unpack_from("<7I", rpay, 0)
                name = rpay[28:60].split(b"\x00", 1)[0].decode("ascii", errors="replace")
                print(
                    f"[USB CRASH] name='{name}' | count={crash_count}\n"
                    f"  PC=0x{pc:08x} LR=0x{lr:08x} CFSR=0x{cfsr:08x} "
                    f"HFSR=0x{hfsr:08x} MMFAR=0x{mmfar:08x} BFAR=0x{bfar:08x}"
                )

        if args.upload:
            data = open(args.upload, "rb").read()
            frames = build_upload_frames(data, os.path.basename(args.upload))
            for f in frames:
                send_and_recv(ser, f)
            print(f"[USB UPLOAD OK] {args.upload} ({len(data)} B, {len(frames)} frames)")

        if args.oled:
            top = send_and_recv(ser, encode_frame(CMD_GET_OLED, seq, b"\x00"))
            seq = (seq + 1) & 0xFF
            bot = send_and_recv(ser, encode_frame(CMD_GET_OLED, seq, b"\x01"))
            seq = (seq + 1) & 0xFF
            pgm, lit = ssd1306_to_pgm(top + bot)
            os.makedirs(os.path.dirname(args.oled) or ".", exist_ok=True)
            with open(args.oled, "wb") as fp:
                fp.write(pgm)
            print(f"[USB OLED OK] {args.oled} (128x64, lit_pixels={lit})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
