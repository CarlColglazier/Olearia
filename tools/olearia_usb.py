#!/usr/bin/env python3
"""Olearia USB-CDC remote controller, MicroSD sync, silicon DSP bench, 1V/Oct auto-cal & HIL suite."""

import argparse
import glob
import math
import os
import re
import struct
import sys
import time
import wave
import zlib

MAGIC = b"OU"
MAX_PAYLOAD = 512

CMD_PING = 0x01
CMD_STATUS = 0x02
CMD_GET_CRASH = 0x03
CMD_GET_OLED = 0x04
CMD_INJECT_MIDI = 0x05
CMD_UI_INPUT = 0x06
CMD_SET_IO = 0x07
CMD_HOST_ACTION = 0x08
CMD_LIST_APPLETS = 0x09
CMD_TELEMETRY = 0x0A
CMD_READ_TAPE = 0x0B
CMD_SET_STIMULUS = 0x0C
CMD_VOCT_CAL = 0x0D
CMD_DRAIN_MIDI = 0x0E
CMD_UPLOAD_BEGIN = 0x10
CMD_UPLOAD_CHUNK = 0x11
CMD_UPLOAD_END = 0x12
CMD_RUN_HOT = 0x13
CMD_SAVE_SD = 0x14
CMD_DELETE_SD = 0x15
RESP_OK = 0x80
RESP_ERR = 0x81

BTN_NONE = 0
BTN_CLICK = 1
BTN_LONG_PRESS = 2

ACT_SELECT_APPLET = 1
ACT_SET_JACK_MAP = 2
ACT_RESCAN_SD = 3
ACT_SET_TAPE_HOLD = 4
ACT_CAPTURE_SCENE = 5
ACT_RECALL_SCENE = 6
ACT_BOUNCE_TAPE = 7
ACT_SET_TAPE_MODE = 8

STIM_OFF = 0
STIM_SILENCE = 1
STIM_IMPULSE = 2
STIM_SINE = 3
STIM_NOISE = 4

VCAL_SET_DAC = 0
VCAL_SAVE = 1
VCAL_GET = 2

TELEMETRY_FMT = "<HHBBBBBB23fIBBBB24s"
TELEMETRY_LEN = 134
APPLET_ENTRY_LEN = 48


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


def build_upload_frames(
    olr_bytes: bytes,
    filename: str,
    chunk_size: int = 480,
    final_cmd: int = CMD_RUN_HOT,
) -> list:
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
    if final_cmd:
        seq = (seq + 1) & 0xFF
        frames.append(encode_frame(final_cmd, seq))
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


def ssd1306_to_braille(fb_1024: bytes) -> str:
    """Render 128x64 1-bit SSD1306 buffer as a 64x16 Unicode 2x4 Braille string."""
    if len(fb_1024) != 1024:
        raise ValueError(f"expected 1024-byte OLED buffer, got {len(fb_1024)}")

    def px(x: int, y: int) -> int:
        return 1 if (fb_1024[(y >> 3) * 128 + x] & (1 << (y & 7))) else 0

    dot_map = (
        (0, 0, 0x01),
        (0, 1, 0x02),
        (0, 2, 0x04),
        (1, 0, 0x08),
        (1, 1, 0x10),
        (1, 2, 0x20),
        (0, 3, 0x40),
        (1, 3, 0x80),
    )
    lines = ["+" + ("-" * 64) + "+"]
    for by in range(0, 64, 4):
        row_chars = []
        for bx in range(0, 128, 2):
            bits = 0
            for dx, dy, mask in dot_map:
                if px(bx + dx, by + dy):
                    bits |= mask
            row_chars.append(chr(0x2800 + bits))
        lines.append("|" + "".join(row_chars) + "|")
    lines.append("+" + ("-" * 64) + "+")
    return "\n".join(lines)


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


def format_midi_msg(st: int, d1: int, d2: int) -> str:
    if st == 0xF8:
        return "TimingClock (0xF8)"
    if st == 0xFA:
        return "Start (0xFA)"
    if st == 0xFB:
        return "Continue (0xFB)"
    if st == 0xFC:
        return "Stop (0xFC)"
    if st == 0xFE:
        return "ActiveSensing (0xFE)"
    hi = st & 0xF0
    ch = (st & 0x0F) + 1
    names = {
        0x80: f"Ch{ch:02d} NoteOff note={d1} vel={d2}",
        0x90: f"Ch{ch:02d} NoteOn  note={d1} vel={d2}",
        0xA0: f"Ch{ch:02d} PolyAT  note={d1} val={d2}",
        0xB0: f"Ch{ch:02d} CC#{d1:<3d} val={d2}",
        0xC0: f"Ch{ch:02d} ProgChg pgm={d1}",
        0xD0: f"Ch{ch:02d} ChanAT  val={d1}",
        0xE0: f"Ch{ch:02d} PitchBd val={((d2 << 7) | d1) - 8192:+d}",
    }
    return names.get(hi, f"Raw {st:02X} {d1:02X} {d2:02X}")


def encode_set_io(
    ctrl_map: dict[int, float] | None = None,
    clear_all: bool = False,
    clear_ctrl_mask: int = 0,
    gate_override: dict[int, int] | None = None,
    gate_pulse_mask: int = 0,
    clear_gates: bool = False,
) -> bytes:
    set_mask = 0
    vals = [0, 0, 0, 0]
    if ctrl_map:
        for ch, val in ctrl_map.items():
            if ch < 1 or ch > 4:
                raise ValueError(f"CTRL channel must be 1..4, got {ch}")
            clamped = max(0.0, min(1.0, float(val)))
            set_mask |= 1 << (ch - 1)
            vals[ch - 1] = int(round(clamped * 65535.0))
    clr_mask = 0x80 if clear_all else (clear_ctrl_mask & 0x0F)

    gate_cmd = 0
    if clear_gates or clear_all:
        gate_cmd = 0x80
    else:
        if gate_override is not None:
            ovr_bits = 0
            st_bits = 0
            for gch, gst in gate_override.items():
                if gch not in (1, 2):
                    raise ValueError(f"Gate channel must be 1..2, got {gch}")
                ovr_bits |= 1 << (gch - 1)
                if gst:
                    st_bits |= 1 << (gch - 1)
            gate_cmd |= 0x40 | ovr_bits | (st_bits << 2)
        gate_cmd |= (gate_pulse_mask & 0x03) << 4

    return struct.pack("<BB4HB", set_mask, clr_mask, vals[0], vals[1], vals[2], vals[3], gate_cmd)


def parse_ctrl_spec(spec: str) -> dict[int, float]:
    out: dict[int, float] = {}
    for item in [s.strip() for s in spec.split(",") if s.strip()]:
        k, v = item.split("=", 1)
        ch = int(k.strip().lstrip("cC"))
        out[ch] = float(v.strip())
    return out


def parse_gate_spec(spec: str) -> tuple[dict[int, int] | None, int]:
    ovr: dict[int, int] = {}
    pulse = 0
    for item in [s.strip() for s in spec.split(",") if s.strip()]:
        k, v = item.split("=", 1)
        gch = int(k.strip().lstrip("gG"))
        val_s = v.strip().lower()
        if val_s in ("p", "pulse", "trig"):
            pulse |= 1 << (gch - 1)
        else:
            ovr[gch] = 1 if val_s in ("1", "hi", "high", "true", "on") else 0
    return (ovr if ovr else None), pulse


def decode_telemetry(payload: bytes) -> dict:
    if len(payload) < TELEMETRY_LEN:
        raise ValueError(f"short telemetry payload: {len(payload)} < {TELEMETRY_LEN}")
    unpacked = struct.unpack_from(TELEMETRY_FMT, payload, 0)
    cpu_permille = unpacked[0]
    cpu_max_permille = unpacked[1]
    active_index = unpacked[2]
    applet_count = unpacked[3]
    sys_flags = unpacked[4]
    jack_map_page = unpacked[5]
    in_patched_mask = unpacked[6]
    gate_bits = unpacked[7]
    floats = unpacked[8:31]
    midi_rx_count = unpacked[31]
    last_midi = (unpacked[32], unpacked[33], unpacked[34])
    clock_running = bool(unpacked[35])
    applet_name = unpacked[36].split(b"\x00", 1)[0].decode("ascii", errors="replace")
    return {
        "cpu_pct": cpu_permille / 10.0,
        "cpu_max_pct": cpu_max_permille / 10.0,
        "active_index": active_index,
        "applet_count": applet_count,
        "applet_name": applet_name,
        "sd_mounted": bool(sys_flags & 1),
        "safe_mode": bool(sys_flags & 2),
        "tape_frozen": bool(sys_flags & 4),
        "show_jack_map": bool(sys_flags & 8),
        "screensaver": bool(sys_flags & 16),
        "g2_scene_adv": bool(sys_flags & 32),
        "jack_map_page": jack_map_page,
        "in_patched_mask": in_patched_mask,
        "gate_in": (bool(gate_bits & 1), bool(gate_bits & 2)),
        "gate_out": bool(gate_bits & 4),
        "ctrl_override_mask": (gate_bits >> 4) & 0x0F,
        "ctrl_raw": floats[0:4],
        "ctrl_norm": floats[4:8],
        "ctrl_mapped": floats[8:12],
        "in_env": floats[12:16],
        "out_peak": floats[16:20],
        "cv_out": floats[20:22],
        "bpm": floats[22],
        "midi_rx_count": midi_rx_count,
        "last_midi": last_midi,
        "clock_running": clock_running,
    }


def format_telemetry(t: dict) -> str:
    ui_mode = f"JACK_MAP({t['jack_map_page'] + 1}/3)" if t["show_jack_map"] else "HUD"
    if t["screensaver"]:
        ui_mode += "+SLEEP"
    lines = [
        f"[TELEMETRY] '{t['applet_name']}' (idx {t['active_index']}/{t['applet_count']}) "
        f"| CPU={t['cpu_pct']:.1f}% (max {t['cpu_max_pct']:.1f}%) | UI={ui_mode} "
        f"| SD={'OK' if t['sd_mounted'] else 'NO'} | Tape={'HOLD' if t['tape_frozen'] else 'REC'}",
        "  CTRL raw/norm/val: "
        + " | ".join(
            f"C{i+1}{'*' if (t['ctrl_override_mask'] & (1 << i)) else ''}"
            f"={t['ctrl_raw'][i]:.2f}/{t['ctrl_norm'][i]:.2f}({t['ctrl_mapped'][i]:.2f})"
            for i in range(4)
        ),
        "  AUDIO in_env/out_pk: "
        + " | ".join(f"Ch{i+1}={t['in_env'][i]:.3f}/{t['out_peak'][i]:.3f}" for i in range(4))
        + f" | in_patched=0x{t['in_patched_mask']:02x}",
        f"  CV/GATE: CV1={t['cv_out'][0]*5.0:.2f}V CV2={t['cv_out'][1]*5.0:.2f}V "
        f"| G1={int(t['gate_in'][0])} G2={int(t['gate_in'][1])} GO={int(t['gate_out'])} "
        f"| Clock={t['bpm']:.1f}BPM({'RUN' if t['clock_running'] else 'STOP'}) "
        f"| MIDI={t['midi_rx_count']} (last={t['last_midi'][0]:02X} {t['last_midi'][1]:02X} {t['last_midi'][2]:02X})",
    ]
    return "\n".join(lines)


def auto_detect_port() -> str:
    candidates = sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*"))
    return candidates[0] if candidates else ""


def fit_linear_least_squares(xs: list[float], ys: list[float]) -> tuple[float, float]:
    """Fit y = slope * x + intercept."""
    n = float(len(xs))
    sx = sum(xs)
    sy = sum(ys)
    sxx = sum(x * x for x in xs)
    sxy = sum(x * y for x, y in zip(xs, ys))
    denom = n * sxx - sx * sx
    if abs(denom) < 1e-12:
        raise ValueError("degenerate linear fit (zero input variance)")
    slope = (n * sxy - sx * sy) / denom
    intercept = (sy - slope * sx) / n
    return slope, intercept


def run_loopback_selftest(olr_path: str = "") -> int:
    assert struct.calcsize(TELEMETRY_FMT) == TELEMETRY_LEN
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

    fb = bytes([0x01] + [0x00] * 1023)
    pgm, lit = ssd1306_to_pgm(fb)
    braille = ssd1306_to_braille(fb)
    assert lit == 1 and pgm.startswith(b"P5\n128 64\n255\n") and "⠁" in braille
    assert parse_midi_hex("90,3C,64") == b"\x90\x3c\x64"
    io_pay = encode_set_io(parse_ctrl_spec("1=0.25,4=1.0"), gate_pulse_mask=0x01)
    assert len(io_pay) == 11
    fake_tel = struct.pack(
        TELEMETRY_FMT,
        125,
        180,
        1,
        7,
        0x09,
        1,
        0x05,
        0x15,
        *([0.5] * 23),
        42,
        0x90,
        60,
        100,
        1,
        b"TapeDelay".ljust(24, b"\x00"),
    )
    t = decode_telemetry(fake_tel)
    assert t["applet_name"] == "TapeDelay" and abs(t["cpu_max_pct"] - 18.0) < 1e-4
    m, b = fit_linear_least_squares([0.1, 0.5, 0.9], [0.55, 2.55, 4.55])
    assert abs(m - 5.0) < 1e-6 and abs(b - 0.05) < 1e-6
    print(f"[USB LOOPBACK OK] {name} | bytes={len(data)} | frames={len(frames)} | crc=0x{expected_crc:08x}")
    return 0


class UsbClient:
    def __init__(self, ser):
        self.ser = ser
        self.seq = 0

    def request(self, cmd: int, payload: bytes = b"") -> bytes:
        frame = encode_frame(cmd, self.seq, payload)
        self.seq = (self.seq + 1) & 0xFF
        self.ser.write(frame)
        hdr = self.ser.read(6)
        if len(hdr) < 6 or hdr[:2] != MAGIC:
            raise RuntimeError(f"Timeout or bad header waiting for cmd 0x{cmd:02x}")
        _rcmd, _rseq, length = struct.unpack_from("<BBH", hdr, 2)
        rest = self.ser.read(length + 4)
        if len(rest) < length + 4:
            raise RuntimeError(f"Truncated response frame for cmd 0x{cmd:02x}")
        rcmd, _rseq, rpay = decode_frame(hdr + rest)
        if rcmd != RESP_OK:
            code = rpay[0] if rpay else -1
            raise RuntimeError(f"Device returned ERR code={code} for cmd 0x{cmd:02x}")
        return rpay

    def get_oled_fb(self) -> bytes:
        top = self.request(CMD_GET_OLED, b"\x00")
        bot = self.request(CMD_GET_OLED, b"\x01")
        return top + bot

    def get_telemetry(self) -> dict:
        return decode_telemetry(self.request(CMD_TELEMETRY))

    def list_applets(self) -> list[dict]:
        entries: list[dict] = []
        start = 0
        while True:
            rpay = self.request(CMD_LIST_APPLETS, struct.pack("<B", start))
            if len(rpay) < 2:
                break
            total, count = rpay[0], rpay[1]
            for i in range(count):
                off = 2 + i * APPLET_ENTRY_LEN
                idx, flags = rpay[off], rpay[off + 1]
                name = rpay[off + 2 : off + 24].split(b"\x00", 1)[0].decode("ascii", errors="replace")
                fname = rpay[off + 24 : off + 48].split(b"\x00", 1)[0].decode("ascii", errors="replace")
                entries.append(
                    {
                        "index": idx,
                        "is_builtin": bool(flags & 1),
                        "is_hot": bool(flags & 2),
                        "is_active": bool(flags & 4),
                        "name": name,
                        "filename": fname,
                    }
                )
            start += count
            if count == 0 or start >= total:
                break
        return entries

    def host_action(self, action: int, arg: int = 0) -> None:
        self.request(CMD_HOST_ACTION, struct.pack("<BB", action & 0xFF, arg & 0xFF))

    def ui_input(self, turns: int = 0, btn: int = BTN_NONE) -> None:
        self.request(CMD_UI_INPUT, struct.pack("<hB", int(turns), btn & 0xFF))

    def set_stimulus(self, mode: int, ch_mask: int = 0x21, freq_hz: float = 440.0, amp: float = 0.4) -> None:
        self.request(CMD_SET_STIMULUS, struct.pack("<BBff", mode & 0xFF, ch_mask & 0xFF, freq_hz, amp))

    def send_upload(self, data: bytes, filename: str, final_cmd: int) -> int:
        frames = build_upload_frames(data, filename, final_cmd=final_cmd)
        for f in frames:
            _, _, payload = decode_frame(f)
            self.request(f[2], payload)
        return len(frames)


def read_tape_pcm(client: UsbClient, seconds: float) -> tuple[bytes, int]:
    tel_before = client.get_telemetry()
    was_frozen = tel_before["tape_frozen"]
    total_frames = max(64, min(48000 * 30, int(round(seconds * 48000.0))))
    chunk_frames = 64

    client.host_action(ACT_SET_TAPE_HOLD, 1)
    try:
        pcm = bytearray()
        rem = total_frames
        while rem > 0:
            n = min(chunk_frames, rem)
            block = client.request(CMD_READ_TAPE, struct.pack("<IH", rem, n))
            pcm.extend(block)
            rem -= n
    finally:
        if not was_frozen:
            client.host_action(ACT_SET_TAPE_HOLD, 0)
    return bytes(pcm), total_frames


def capture_tape_wav(client: UsbClient, out_path: str, seconds: float) -> None:
    pcm, nframes = read_tape_pcm(client, seconds)
    os.makedirs(os.path.dirname(out_path) or ".", exist_ok=True)
    with wave.open(out_path, "wb") as wf:
        wf.setnchannels(4)
        wf.setsampwidth(2)
        wf.setframerate(48000)
        wf.writeframes(pcm)

    samples = struct.unpack(f"<{len(pcm)//2}h", pcm)
    stats = []
    for ch in range(4):
        ch_s = [samples[i * 4 + ch] / 32767.0 for i in range(nframes)]
        rms = math.sqrt(sum(x * x for x in ch_s) / max(1, nframes))
        pk = max((abs(x) for x in ch_s), default=0.0)
        dc = sum(ch_s) / max(1, nframes)
        stats.append(f"ch{ch+1}(rms={rms:.4f},pk={pk:.4f},dc={dc:+.4f})")
    print(f"[USB WAV CAPTURE OK] {out_path} ({nframes} frames, {seconds:.2f}s) | " + " ".join(stats))


def sync_sd_directory(client: UsbClient, directory: str, prune: bool = True) -> None:
    tel = client.get_telemetry()
    if not tel["sd_mounted"]:
        raise RuntimeError("MicroSD card is not mounted on Daisy Patch")

    local_files = sorted(glob.glob(os.path.join(directory, "*.olr")))
    if not local_files:
        raise RuntimeError(f"No *.olr files found in '{directory}'")

    existing = {e["filename"]: e for e in client.list_applets() if not e["is_builtin"] and e["filename"]}
    local_names = set()

    print(f"[SD SYNC] Syncing {len(local_files)} .olr applets -> 0:/applets/ ...")
    for path in local_files:
        fname = os.path.basename(path)
        local_names.add(fname)
        data = open(path, "rb").read()
        t0 = time.monotonic()
        nframes = client.send_upload(data, fname, final_cmd=CMD_SAVE_SD)
        dt_ms = (time.monotonic() - t0) * 1000.0
        print(f"  [WROTE] 0:/applets/{fname:<20} ({len(data):5d} B, {nframes:2d} frames, {dt_ms:4.0f} ms)")

    if prune:
        for stale_name in sorted(set(existing.keys()) - local_names):
            client.request(CMD_DELETE_SD, stale_name.encode("ascii"))
            print(f"  [PRUNED] 0:/applets/{stale_name}")

    client.host_action(ACT_RESCAN_SD, 0)
    time.sleep(0.25)
    updated = client.list_applets()
    print(f"[SD SYNC OK] Catalog now has {len(updated)} applets:")
    for e in updated:
        src = "INT" if e["is_builtin"] else "SD "
        print(f"   [{e['index']:2d}] ({src}) {e['name']:<14} ({e['filename']})")


def estimate_zero_cross_hz(samples: list[float], sr: float = 48000.0) -> float:
    zcs = 0
    for i in range(1, len(samples)):
        if samples[i - 1] <= 0.0 < samples[i]:
            zcs += 1
    dur = len(samples) / sr
    return (zcs / dur) if dur > 0.0 else 0.0


def run_silicon_bench(client: UsbClient, target: str) -> int:
    tel_init = client.get_telemetry()
    orig_idx = tel_init["active_index"]

    if os.path.isfile(target):
        data = open(target, "rb").read()
        client.send_upload(data, os.path.basename(target), final_cmd=CMD_RUN_HOT)
        time.sleep(0.08)
    else:
        idx = int(target)
        client.host_action(ACT_SELECT_APPLET, idx)
        time.sleep(0.08)

    try:
        client.host_action(ACT_SET_TAPE_MODE, 0)  # DRY+WET: ch1-2=IN1-2, ch3-4=OUT1-2

        # 1. Cascade normaling verification in software stimulus
        client.set_stimulus(STIM_SINE, ch_mask=0xA1, freq_hz=440.0, amp=0.35)  # IN1 + normal + reset CPU max
        time.sleep(0.08)
        t_norm = client.get_telemetry()

        client.set_stimulus(STIM_SINE, ch_mask=0x63, freq_hz=440.0, amp=0.35)  # IN1=sin, IN2=cos (patched), IN3-4 normalled to IN2
        time.sleep(0.08)
        t_ins = client.get_telemetry()

        # 2. Steady-state 440 Hz stimulus + 0.25s 48 kHz 4-ch SDRAM audio capture
        client.set_stimulus(STIM_SINE, ch_mask=0xA1, freq_hz=440.0, amp=0.35)
        time.sleep(0.30)
        tel_load = client.get_telemetry()
        pcm, nframes = read_tape_pcm(client, 0.20)
        samples = struct.unpack(f"<{len(pcm)//2}h", pcm)
        dry_l = [samples[i * 4 + 0] / 32767.0 for i in range(nframes)]
        wet_l = [samples[i * 4 + 2] / 32767.0 for i in range(nframes)]
        wet_r = [samples[i * 4 + 3] / 32767.0 for i in range(nframes)]

        rms_l = math.sqrt(sum(x * x for x in wet_l) / nframes)
        rms_r = math.sqrt(sum(x * x for x in wet_r) / nframes)
        pk_l = max(abs(x) for x in wet_l)
        pk_r = max(abs(x) for x in wet_r)
        dc_l = sum(wet_l) / nframes
        dc_r = sum(wet_r) / nframes
        zc_in = estimate_zero_cross_hz(dry_l)
        zc_out = estimate_zero_cross_hz(wet_l)

        # 3. Silence / tail decay check
        client.set_stimulus(STIM_SILENCE, ch_mask=0x00, freq_hz=0.0, amp=0.0)
        time.sleep(0.15)
        tel_tail = client.get_telemetry()

        print(
            f"[SILICON BENCH] '{tel_load['applet_name']}' @ 480 MHz STM32H750\n"
            f"  CPU Load     : avg={tel_load['cpu_pct']:.1f}% | max_block={tel_load['cpu_max_pct']:.1f}%\n"
            f"  CascadeSense : normal_mask=0x{t_norm['in_patched_mask']:02x} (expect 0x01) "
            f"| patched_in2_mask=0x{t_ins['in_patched_mask']:02x} (expect 0x03)\n"
            f"  440Hz Output : L(rms={rms_l:.4f}, pk={pk_l:.4f}, dc={dc_l:+.4f}) "
            f"| R(rms={rms_r:.4f}, pk={pk_r:.4f}, dc={dc_r:+.4f})\n"
            f"  Freq/Tail    : in_zc={zc_in:.1f}Hz -> out_zc={zc_out:.1f}Hz "
            f"| 150ms_tail_pk=({tel_tail['out_peak'][0]:.4f}, {tel_tail['out_peak'][1]:.4f})"
        )
    finally:
        client.set_stimulus(STIM_OFF, ch_mask=0x00, freq_hz=0.0, amp=0.0)
        client.request(CMD_SET_IO, encode_set_io(clear_all=True))
        if not os.path.isfile(target):
            client.host_action(ACT_SELECT_APPLET, orig_idx)
    return 0


def run_voct_calibration(client: UsbClient, ctrl_ch: int) -> int:
    if ctrl_ch < 1 or ctrl_ch > 4:
        raise ValueError("--calibrate-voct expects CTRL channel 1..4")
    idx = ctrl_ch - 1
    print(
        f"[1V/OCT CAL] Calibrating CTRL {ctrl_ch} via 1-cable loopback:\n"
        f"  Ensure a patch cable connects CV OUT 1 -> CTRL {ctrl_ch}, and CTRL {ctrl_ch} knob is fully CCW."
    )
    test_volts = [0.5 * k for k in range(1, 10)]  # 0.5V .. 4.5V
    measured_adc: list[float] = []

    try:
        for v in test_volts:
            dac_code = max(0, min(4095, int(round((v / 5.0) * 4095.0))))
            client.request(CMD_VOCT_CAL, struct.pack("<BBHH", VCAL_SET_DAC, 1, dac_code, 0))
            time.sleep(0.05)
            readings = []
            for _ in range(5):
                readings.append(client.get_telemetry()["ctrl_raw"][idx])
                time.sleep(0.01)
            avg_adc = sum(readings) / len(readings)
            measured_adc.append(avg_adc)
            print(f"  DAC={v:4.2f}V (code {dac_code:4d}) -> raw_adc={avg_adc:.5f}")
    finally:
        client.request(CMD_VOCT_CAL, struct.pack("<BBHH", VCAL_SET_DAC, 0, 0, 0))

    span = max(measured_adc) - min(measured_adc)
    if span < 0.35:
        raise RuntimeError(
            f"CTRL {ctrl_ch} ADC span was only {span:.3f} across 0.5V..4.5V. "
            f"Check that CV OUT 1 is patched into CTRL {ctrl_ch} and the pot is parked CCW (QSPI untouched)."
        )

    scale, offset = fit_linear_least_squares(measured_adc, test_volts)
    cents_errors = [((adc * scale + offset) - v) * 1200.0 for adc, v in zip(measured_adc, test_volts)]
    max_cents = max(abs(c) for c in cents_errors)

    client.request(CMD_VOCT_CAL, struct.pack("<BBff", VCAL_SAVE, idx, scale, offset))
    print(
        f"[1V/OCT CAL SAVED] CTRL {ctrl_ch}: scale={scale:.5f} V/FS, offset={offset:+.5f} V "
        f"| max_linearity_err={max_cents:.2f} cents (saved to QSPI)"
    )
    return 0


def run_midi_monitor(client: UsbClient, seconds: float) -> int:
    print(f"[MIDI MONITOR] Listening for TRS/USB MIDI for {seconds:.1f}s...")
    t_end = time.monotonic() + seconds
    last_clk_ms = None
    clk_dts: list[float] = []
    total_events = 0

    while time.monotonic() < t_end:
        pay = client.request(CMD_DRAIN_MIDI)
        cnt = pay[0] if pay else 0
        for i in range(cnt):
            ms, st, d1, d2, _ = struct.unpack_from("<IBBBB", pay, 1 + i * 8)
            total_events += 1
            if st == 0xF8:
                if last_clk_ms is not None:
                    dt = (ms - last_clk_ms) & 0xFFFFFFFF
                    if 4 <= dt <= 200:
                        clk_dts.append(float(dt))
                last_clk_ms = ms
            else:
                print(f"  [{ms:8d} ms] {format_midi_msg(st, d1, d2)}")
        time.sleep(0.02)

    if clk_dts:
        mean_dt = sum(clk_dts) / len(clk_dts)
        bpm = 60000.0 / (24.0 * mean_dt)
        std_dt = math.sqrt(sum((x - mean_dt) ** 2 for x in clk_dts) / len(clk_dts))
        print(
            f"[MIDI CLOCK STATS] ticks={len(clk_dts)+1} | est_bpm={bpm:.2f} "
            f"| dt_mean={mean_dt:.2f}ms (min={min(clk_dts):.0f}ms, max={max(clk_dts):.0f}ms, std={std_dt:.2f}ms)"
        )
    else:
        print(f"[MIDI MONITOR DONE] events={total_events} (no 0xF8 MIDI Clock ticks observed)")
    return 0


def run_hil_suite(client: UsbClient) -> int:
    print("[HIL] Starting automated Hardware-In-The-Loop verification...")
    ver = client.request(CMD_PING)[0]
    crash_pay = client.request(CMD_GET_CRASH)
    crash_cnt = struct.unpack_from("<7I", crash_pay, 0)[6]
    print(f"[HIL] Ping proto v{ver} | initial crash_count={crash_cnt}")

    init_tel = client.get_telemetry()
    orig_idx = init_tel["active_index"]
    applets = client.list_applets()
    if not applets:
        raise RuntimeError("CMD_LIST_APPLETS returned 0 applets")
    print(f"[HIL] Found {len(applets)} installed applets: " + ", ".join(f"[{a['index']}]{a['name']}" for a in applets))

    try:
        for app in applets:
            idx = app["index"]
            client.host_action(ACT_SELECT_APPLET, idx)
            client.host_action(ACT_SET_JACK_MAP, 0)
            time.sleep(0.08)

            for pos in (0.2, 0.75):
                client.request(
                    CMD_SET_IO,
                    encode_set_io({1: pos, 2: 1.0 - pos, 3: 0.5, 4: pos}, gate_pulse_mask=0x01),
                )
                client.request(CMD_INJECT_MIDI, b"\x90\x3c\x64\x80\x3c\x00")
                time.sleep(0.05)

            tel = client.get_telemetry()
            fb = client.get_oled_fb()
            _pgm, lit = ssd1306_to_pgm(fb)

            if tel["active_index"] != idx:
                raise RuntimeError(f"Applet switch failed: expected idx {idx}, got {tel['active_index']}")
            if tel["cpu_pct"] > 90.0 or tel["cpu_max_pct"] > 98.0:
                raise RuntimeError(
                    f"Excessive CPU on '{tel['applet_name']}': avg={tel['cpu_pct']:.1f}% max={tel['cpu_max_pct']:.1f}%"
                )
            if any(not math.isfinite(x) for x in tel["out_peak"]):
                raise RuntimeError(f"Non-finite output peak on '{tel['applet_name']}'")
            if lit == 0:
                raise RuntimeError(f"Blank OLED screen on '{tel['applet_name']}'")

            print(
                f"  [PASS] [{idx}] {tel['applet_name']:<12} | CPU={tel['cpu_pct']:4.1f}% (max {tel['cpu_max_pct']:4.1f}%) "
                f"| out_pk=({tel['out_peak'][0]:.3f},{tel['out_peak'][1]:.3f}) | oled_px={lit}"
            )

        client.host_action(ACT_SET_JACK_MAP, 1)
        time.sleep(0.06)
        jm_fbs = [client.get_oled_fb()]
        for expected_page in (1, 2):
            client.ui_input(turns=1)
            time.sleep(0.06)
            tel = client.get_telemetry()
            if not tel["show_jack_map"] or tel["jack_map_page"] != expected_page:
                raise RuntimeError(f"Encoder Jack Map scroll failed: page={tel['jack_map_page']} expected={expected_page}")
            jm_fbs.append(client.get_oled_fb())

        if len(set(jm_fbs)) != 3:
            raise RuntimeError("Expected 3 distinct OLED pages across AUDIO / CV IN / GT&CV Jack Map")

        client.ui_input(turns=0, btn=BTN_CLICK)
        time.sleep(0.06)
        if client.get_telemetry()["show_jack_map"]:
            raise RuntimeError("Short click did not exit Jack Map back to HUD")
        print("  [PASS] 3-page Jack Map encoder scroll & click-to-exit verified")

        crash_after = struct.unpack_from("<7I", client.request(CMD_GET_CRASH), 0)[6]
        if crash_after != crash_cnt:
            raise RuntimeError(f"Crash counter incremented during HIL run ({crash_cnt} -> {crash_after})")

    finally:
        client.set_stimulus(STIM_OFF, ch_mask=0x00, freq_hz=0.0, amp=0.0)
        client.request(CMD_SET_IO, encode_set_io(clear_all=True))
        client.host_action(ACT_SET_JACK_MAP, 0)
        client.host_action(ACT_SELECT_APPLET, orig_idx)

    print(f"[HIL TEST PASS] Verified {len(applets)} applets + 3-page Jack Map + virtual IO/MIDI.")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Olearia USB-CDC remote controller, SD sync, silicon bench & HIL runner.")
    ap.add_argument("--loopback", action="store_true", help="Run offline protocol loopback test")
    ap.add_argument("--port", default="auto", help="Serial device path (default: auto-detect /dev/cu.usbmodem*)")
    ap.add_argument("--upload", default="", help="Upload and hot-run a .olr applet in SDRAM")
    ap.add_argument("--sync-sd", default="", help="Sync directory of *.olr applets onto MicroSD 0:/applets/ & prune stale")
    ap.add_argument("--no-prune", action="store_true", help="Keep extra SD .olr files not present locally during --sync-sd")
    ap.add_argument("--bench", default="", help="Run closed-loop silicon DSP benchmark on a .olr file or applet index")
    ap.add_argument("--calibrate-voct", type=int, default=0, help="1-cable 1V/Oct auto-calibration (CV OUT 1 -> CTRL 1..4)")
    ap.add_argument("--get-voct-cal", action="store_true", help="Print active QSPI 1V/Oct calibration table")
    ap.add_argument("--midi-monitor", action="store_true", help="Live TRS/USB MIDI monitor & 24-PPQN clock jitter stats")
    ap.add_argument("--ping", action="store_true", help="Ping device")
    ap.add_argument("--status", action="store_true", help="Print compact status")
    ap.add_argument("--telemetry", action="store_true", help="Print full real-time audio/CV/MIDI/UI telemetry")
    ap.add_argument("--list", action="store_true", help="List all installed built-in and SD applets")
    ap.add_argument("--select", type=int, default=-1, help="Switch active applet by index")
    ap.add_argument("--jack-map", type=int, default=-1, help="0=HUD view, 1=AUDIO, 2=CV IN, 3=GT/CV")
    ap.add_argument("--rescan-sd", action="store_true", help="Trigger MicroSD /applets rescan")
    ap.add_argument("--enc", type=int, default=0, help="Send virtual encoder turns (+N / -N)")
    ap.add_argument("--click", action="store_true", help="Send virtual encoder short click")
    ap.add_argument("--long-press", action="store_true", help="Send virtual encoder 600ms long press")
    ap.add_argument("--set-ctrl", default="", help="Override CTRL 1..4 (e.g. '1=0.25,2=0.8')")
    ap.add_argument("--gate", default="", help="Override/pulse GATE IN 1..2 (e.g. '1=pulse,2=1')")
    ap.add_argument("--clear-io", action="store_true", help="Release all USB CTRL, Gate & stimulus overrides")
    ap.add_argument("--crash", action="store_true", help="Print captured BACKUP_SRAM CrashRecord")
    ap.add_argument("--oled", default="", help="Capture live 128x64 OLED screen to a .pgm file")
    ap.add_argument("--oled-ascii", action="store_true", help="Render live 128x64 OLED in terminal via Unicode Braille")
    ap.add_argument("--midi", default="", help="Inject hex MIDI triples (e.g. '90,3C,64' or 'FA')")
    ap.add_argument("--midi-clock", type=float, default=0.0, help="Stream synthetic 24-PPQN MIDI Clock at BPM")
    ap.add_argument("--clock-beats", type=int, default=4, help="Quarter-note beats for --midi-clock")
    ap.add_argument("--capture-wav", default="", help="Stream 4-ch 48kHz Living Tape audio over USB to a .wav file")
    ap.add_argument("--seconds", type=float, default=0.5, help="Duration in seconds for --capture-wav / --midi-monitor")
    ap.add_argument("--hil-test", action="store_true", help="Run automated Hardware-In-The-Loop suite across all applets")
    args = ap.parse_args()

    if args.loopback:
        return run_loopback_selftest(args.upload)

    has_action = bool(
        args.upload
        or args.sync_sd
        or args.bench
        or args.calibrate_voct > 0
        or args.get_voct_cal
        or args.midi_monitor
        or args.ping
        or args.status
        or args.telemetry
        or args.list
        or args.select >= 0
        or args.jack_map >= 0
        or args.rescan_sd
        or args.enc != 0
        or args.click
        or args.long_press
        or args.set_ctrl
        or args.gate
        or args.clear_io
        or args.crash
        or args.oled
        or args.oled_ascii
        or args.midi
        or args.midi_clock > 0.0
        or args.capture_wav
        or args.hil_test
    )
    if not has_action:
        ap.error("Provide --loopback or at least one hardware action (e.g. --telemetry, --sync-sd, --bench, --hil-test).")

    port = auto_detect_port() if args.port in ("", "auto") else args.port
    if not port:
        print("No Daisy USB-CDC port (/dev/cu.usbmodem* or /dev/ttyACM*) detected.", file=sys.stderr)
        return 1

    try:
        import serial  # type: ignore
    except ImportError:
        print("pyserial is required for hardware commands: uv run --with pyserial ...", file=sys.stderr)
        return 1

    with serial.Serial(port, 115200, timeout=3.0) as ser:
        client = UsbClient(ser)

        if args.ping:
            ver = client.request(CMD_PING)[0]
            print(f"[USB PING OK] port={port} proto_version={ver}")

        if args.sync_sd:
            sync_sd_directory(client, args.sync_sd, prune=not args.no_prune)

        if args.rescan_sd:
            client.host_action(ACT_RESCAN_SD, 0)
            time.sleep(0.2)
            print("[USB RESCAN OK]")

        if args.list:
            for e in client.list_applets():
                src = "INT" if e["is_builtin"] else ("HOT" if e["is_hot"] else "SD ")
                mark = "*" if e["is_active"] else " "
                print(f"  {mark}[{e['index']:2d}] ({src}) {e['name']:<14} ({e['filename']})")

        if args.select >= 0:
            client.host_action(ACT_SELECT_APPLET, args.select)
            time.sleep(0.06)
            print(f"[USB SELECT OK] index={args.select}")

        if args.jack_map >= 0:
            client.host_action(ACT_SET_JACK_MAP, args.jack_map)
            time.sleep(0.05)

        if args.clear_io:
            client.set_stimulus(STIM_OFF, ch_mask=0x00, freq_hz=0.0, amp=0.0)
            client.request(CMD_SET_IO, encode_set_io(clear_all=True))
            print("[USB IO CLEARED]")

        if args.set_ctrl or args.gate:
            cmap = parse_ctrl_spec(args.set_ctrl) if args.set_ctrl else None
            govr, gpulse = parse_gate_spec(args.gate) if args.gate else (None, 0)
            client.request(CMD_SET_IO, encode_set_io(cmap, gate_override=govr, gate_pulse_mask=gpulse))
            time.sleep(0.03)
            print("[USB SET IO OK]")

        if args.enc != 0 or args.click or args.long_press:
            btn = BTN_LONG_PRESS if args.long_press else (BTN_CLICK if args.click else BTN_NONE)
            client.ui_input(args.enc, btn)
            time.sleep(0.05)

        if args.midi:
            cnt = client.request(CMD_INJECT_MIDI, parse_midi_hex(args.midi))[0]
            print(f"[USB MIDI OK] injected={cnt} events")

        if args.midi_clock > 0.0:
            bpm = max(20.0, min(300.0, args.midi_clock))
            tick_sec = 60.0 / (bpm * 24.0)
            total_ticks = max(1, args.clock_beats) * 24
            client.request(CMD_INJECT_MIDI, b"\xfa\x00\x00")
            t0 = time.monotonic()
            for k in range(total_ticks):
                target = t0 + (k + 1) * tick_sec
                now = time.monotonic()
                if target > now:
                    time.sleep(target - now)
                client.request(CMD_INJECT_MIDI, b"\xf8\x00\x00")
            print(f"[USB MIDI CLOCK OK] bpm={bpm:.1f} | ticks={total_ticks}")

        if args.upload:
            data = open(args.upload, "rb").read()
            nframes = client.send_upload(data, os.path.basename(args.upload), final_cmd=CMD_RUN_HOT)
            time.sleep(0.06)
            print(f"[USB UPLOAD OK] {args.upload} ({len(data)} B, {nframes} frames)")

        if args.get_voct_cal:
            cal_pay = client.request(CMD_VOCT_CAL, struct.pack("<B", VCAL_GET))
            vals = struct.unpack("<8f", cal_pay)
            print("[1V/OCT CAL TABLE] " + " | ".join(f"C{i+1}: scale={vals[i]:.4f}V offset={vals[4+i]:+.4f}V" for i in range(4)))

        if args.calibrate_voct > 0:
            run_voct_calibration(client, args.calibrate_voct)

        if args.bench:
            run_silicon_bench(client, args.bench)

        if args.midi_monitor:
            run_midi_monitor(client, max(1.0, args.seconds))

        if args.status:
            rpay = client.request(CMD_STATUS)
            cpu_pct, active_idx, flags, patched = struct.unpack_from("<BBBB", rpay, 0)
            print(
                f"[USB STATUS] cpu={cpu_pct}% | active_idx={active_idx} "
                f"| sd_mounted={bool(flags & 1)} | safe_mode={bool(flags & 2)} "
                f"| tape_frozen={bool(flags & 4)} | in_patched=0x{patched:02x}"
            )

        if args.telemetry:
            print(format_telemetry(client.get_telemetry()))

        if args.crash:
            rpay = client.request(CMD_GET_CRASH)
            cfsr, hfsr, mmfar, bfar, pc, lr, crash_count = struct.unpack_from("<7I", rpay, 0)
            name = rpay[28:60].split(b"\x00", 1)[0].decode("ascii", errors="replace")
            print(
                f"[USB CRASH] name='{name}' | count={crash_count}\n"
                f"  PC=0x{pc:08x} LR=0x{lr:08x} CFSR=0x{cfsr:08x} "
                f"HFSR=0x{hfsr:08x} MMFAR=0x{mmfar:08x} BFAR=0x{bfar:08x}"
            )

        if args.oled or args.oled_ascii:
            fb = client.get_oled_fb()
            if args.oled:
                pgm, lit = ssd1306_to_pgm(fb)
                os.makedirs(os.path.dirname(args.oled) or ".", exist_ok=True)
                with open(args.oled, "wb") as fp:
                    fp.write(pgm)
                print(f"[USB OLED OK] {args.oled} (128x64, lit_pixels={lit})")
            if args.oled_ascii:
                print(ssd1306_to_braille(fb))

        if args.capture_wav:
            capture_tape_wav(client, args.capture_wav, args.seconds)

        if args.hil_test:
            return run_hil_suite(client)

    return 0


if __name__ == "__main__":
    sys.exit(main())
