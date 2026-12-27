#!/usr/bin/env python3
"""Pack and validate a raw ARM binary into an Olearia (.olr) applet file.

Reads the flat binary produced by `arm-none-eabi-objcopy -O binary`, converts
linker-populated absolute end/load addresses in the header into sizes/offsets,
validates all memory bounds, header callbacks, ELF symbols, and stack usage
against the STM32H750 Olearia ABI, computes CRC-32, and writes the finalized
.olr file.
"""

import argparse
import re
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path
from typing import Optional

OLEARIA_MAGIC = 0x41524C4F
OLEARIA_ABI_VERSION = 1
CODE_BASE = 0x24040000
CODE_MAX = 224 * 1024
DATA_BASE = 0x30008000
DATA_MAX = 256 * 1024
MAX_STACK_BYTES = 4096

# OleariaAppletHeader (ARM32):
#   OleariaBinaryPrefix : 14 uint32_t (56 bytes, offset 0..55)
#   OleariaAppletMeta   : 304 bytes (offset 56..359, name[24] at offset 56)
#   7 ARM32 fn pointers : 7 uint32_t (28 bytes, offset 360..387)
HEADER_PREFIX_FMT = "<14I"
HEADER_PREFIX_SIZE = struct.calcsize(HEADER_PREFIX_FMT)
HEADER_META_SIZE = 304
CALLBACK_NAMES = (
    "init",
    "process",
    "draw",
    "on_encoder",
    "deinit",
    "save_state",
    "load_state",
)
FN_PTRS_FMT = f"<{len(CALLBACK_NAMES)}I"
FN_PTRS_OFFSET = HEADER_PREFIX_SIZE + HEADER_META_SIZE
HEADER_TOTAL_SIZE = FN_PTRS_OFFSET + struct.calcsize(FN_PTRS_FMT)

assert HEADER_PREFIX_SIZE == 56
assert HEADER_TOTAL_SIZE == 388

FORBIDDEN_SYMBOLS = frozenset({
    "malloc",
    "calloc",
    "realloc",
    "free",
    "_sbrk",
    "_malloc_r",
    "_free_r",
    "_sbrk_r",
    "__cxa_guard_acquire",
    "__cxa_atexit",
})

DOUBLE_LIBM_SYMBOLS = frozenset({
    "sin",
    "cos",
    "tan",
    "pow",
    "exp",
    "log",
    "log10",
    "sqrt",
    "atan2",
    "tanh",
})

_FINI_ARRAY_RE = re.compile(
    r"\.fini_array\s+\S+\s+[0-9a-fA-F]+\s+[0-9a-fA-F]+\s+([0-9a-fA-F]+)"
)


def _is_valid_thumb_ptr(ptr: int, code_size: int) -> bool:
    return (ptr & 1) == 1 and CODE_BASE <= ptr < (CODE_BASE + code_size)


def _collect_nm_symbols(nm_bin: str, elf_path: Path, undefined_only: bool) -> set[str]:
    cmd = [nm_bin, "-u", str(elf_path)] if undefined_only else [nm_bin, str(elf_path)]
    res = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if res.returncode != 0:
        raise RuntimeError(
            f"{' '.join(cmd)} failed (exit {res.returncode}): {res.stderr.strip()}"
        )
    symbols: set[str] = set()
    for line in res.stdout.splitlines():
        parts = line.split()
        if parts:
            symbols.add(parts[-1])
    return symbols


def _validate_elf(elf_path: Path) -> None:
    if not elf_path.is_file():
        raise FileNotFoundError(f"ELF file not found: {elf_path}")

    nm_bin = shutil.which("arm-none-eabi-nm")
    if nm_bin is None:
        print(
            "[olearia_pack] WARNING: arm-none-eabi-nm not found on PATH; skipping ELF symbol checks",
            file=sys.stderr,
        )
    else:
        undef_syms = _collect_nm_symbols(nm_bin, elf_path, undefined_only=True)
        all_syms = _collect_nm_symbols(nm_bin, elf_path, undefined_only=False)
        combined = undef_syms | all_syms

        bad_syms = sorted(combined & FORBIDDEN_SYMBOLS)
        if bad_syms:
            raise ValueError(
                f"Forbidden symbol(s) in {elf_path.name}: {', '.join(bad_syms)}"
            )

        double_syms = sorted(combined & DOUBLE_LIBM_SYMBOLS)
        if double_syms:
            print(
                f"[olearia_pack] WARNING: double-precision libm symbol(s) linked in "
                f"{elf_path.name}: {', '.join(double_syms)} (prefer float *f variants)",
                file=sys.stderr,
            )

    readelf_bin = shutil.which("arm-none-eabi-readelf")
    if readelf_bin is None:
        print(
            "[olearia_pack] WARNING: arm-none-eabi-readelf not found on PATH; skipping .fini_array check",
            file=sys.stderr,
        )
    else:
        res = subprocess.run(
            [readelf_bin, "-S", "-W", str(elf_path)],
            capture_output=True,
            text=True,
            check=False,
        )
        if res.returncode != 0:
            raise RuntimeError(
                f"{readelf_bin} -S -W {elf_path} failed (exit {res.returncode}): {res.stderr.strip()}"
            )
        for line in res.stdout.splitlines():
            m = _FINI_ARRAY_RE.search(line)
            if m:
                fini_size = int(m.group(1), 16)
                if fini_size > 0:
                    raise ValueError(
                        f"Non-empty .fini_array section ({fini_size} B) in {elf_path.name}"
                    )


def _validate_stack_usage(su_dir: Path) -> Optional[int]:
    if not su_dir.is_dir():
        raise NotADirectoryError(f"Stack usage directory not found: {su_dir}")

    su_files = sorted(su_dir.rglob("*.su"))
    if not su_files:
        return None

    max_bytes = 0
    oversized: list[str] = []

    for su_file in su_files:
        for line_no, raw_line in enumerate(su_file.read_text(errors="replace").splitlines(), 1):
            line = raw_line.strip()
            if not line:
                continue
            parts = line.split("\t")
            if len(parts) < 2:
                raise ValueError(f"Malformed .su entry in {su_file}:{line_no}: {raw_line!r}")
            func_desc = parts[0]
            try:
                frame_bytes = int(parts[1])
            except ValueError as exc:
                raise ValueError(
                    f"Invalid stack byte count in {su_file}:{line_no}: {parts[1]!r}"
                ) from exc

            if frame_bytes > max_bytes:
                max_bytes = frame_bytes
            if frame_bytes > MAX_STACK_BYTES:
                oversized.append(f"{func_desc} ({frame_bytes} B)")

    if oversized:
        raise ValueError(
            f"Stack frame exceeds {MAX_STACK_BYTES} B limit: {'; '.join(oversized)}"
        )

    return max_bytes


def pack_olr(
    src_bin: Path,
    dst_olr: Path,
    elf_path: Optional[Path] = None,
    su_dir: Optional[Path] = None,
) -> None:
    raw = bytearray(src_bin.read_bytes())
    if len(raw) < HEADER_TOTAL_SIZE:
        raise ValueError(
            f"Binary too small ({len(raw)} bytes, expected >= {HEADER_TOTAL_SIZE})"
        )

    fields = list(struct.unpack_from(HEADER_PREFIX_FMT, raw, 0))
    (
        magic,
        abi_version,
        header_size,
        _payload_size,
        _crc32,
        code_base,
        code_end_addr,
        data_load_addr,
        data_start,
        data_end,
        bss_start,
        bss_end,
        init_array_start,
        init_array_end,
    ) = fields

    if magic != OLEARIA_MAGIC:
        raise ValueError(f"Invalid magic: 0x{magic:08X} (expected 0x{OLEARIA_MAGIC:08X})")
    if abi_version != OLEARIA_ABI_VERSION:
        raise ValueError(f"Unsupported ABI version: {abi_version}")
    if header_size != HEADER_TOTAL_SIZE:
        raise ValueError(
            f"Invalid header_size {header_size} (expected {HEADER_TOTAL_SIZE})"
        )
    if code_base != CODE_BASE:
        raise ValueError(f"Unexpected code_base 0x{code_base:08X} (expected 0x{CODE_BASE:08X})")
    if len(raw) > CODE_MAX:
        raise ValueError(f"Total .olr payload ({len(raw)} B) exceeds {CODE_MAX} B load limit")

    code_size = code_end_addr - code_base
    data_load_offset = data_load_addr - code_base
    data_size = data_end - data_start
    bss_size = bss_end - bss_start
    total_data_ram = (bss_end - DATA_BASE) if bss_end >= DATA_BASE else (data_end - DATA_BASE)

    if code_size < header_size or code_size > CODE_MAX:
        raise ValueError(f"code_size {code_size} out of bounds (max {CODE_MAX})")
    if data_start != DATA_BASE or data_end < data_start or bss_start < data_end or bss_end < bss_start:
        raise ValueError("Invalid data/bss layout")
    if total_data_ram > DATA_MAX:
        raise ValueError(f"Applet data+bss ({total_data_ram} B) exceeds {DATA_MAX} B limit")
    if data_load_offset < 0 or data_load_offset + data_size > len(raw):
        raise ValueError(
            f"Truncated binary: data_load_offset({data_load_offset}) + data_size({data_size}) > {len(raw)}"
        )
    if (
        init_array_end < init_array_start
        or (init_array_start & 3) != 0
        or (init_array_end & 3) != 0
        or (
            init_array_end != init_array_start
            and (init_array_start < CODE_BASE or init_array_end > CODE_BASE + code_size)
        )
    ):
        raise ValueError("Invalid .init_array bounds or 4-byte alignment")

    # Validate the 7 ARM32 function pointers at offset 360..387
    fn_ptrs = struct.unpack_from(FN_PTRS_FMT, raw, FN_PTRS_OFFSET)
    for idx, ptr in enumerate(fn_ptrs):
        cb_name = CALLBACK_NAMES[idx]
        if idx < 2:
            if ptr == 0 or not _is_valid_thumb_ptr(ptr, code_size):
                raise ValueError(
                    f"Required callback '{cb_name}' invalid Thumb pointer: 0x{ptr:08X}"
                )
        else:
            if ptr != 0 and not _is_valid_thumb_ptr(ptr, code_size):
                raise ValueError(
                    f"Optional callback '{cb_name}' invalid Thumb pointer: 0x{ptr:08X}"
                )

    if elf_path is not None:
        _validate_elf(elf_path)

    max_stack: Optional[int] = None
    if su_dir is not None:
        max_stack = _validate_stack_usage(su_dir)

    # Extract applet name for summary output
    name_bytes = bytes(raw[HEADER_PREFIX_SIZE : HEADER_PREFIX_SIZE + 24]).split(b"\x00", 1)[0]
    applet_name = name_bytes.decode("ascii", errors="replace")

    payload_size = len(raw)

    # Patch converted header fields (with crc32 temporarily 0)
    struct.pack_into(
        HEADER_PREFIX_FMT,
        raw,
        0,
        magic,
        abi_version,
        header_size,
        payload_size,
        0,
        code_base,
        code_size,
        data_load_offset,
        data_start,
        data_end,
        bss_start,
        bss_end,
        init_array_start,
        init_array_end,
    )

    # Compute CRC-32 over everything starting at byte 20 (code_base onward)
    crc = zlib.crc32(raw[20:]) & 0xFFFFFFFF
    struct.pack_into("<I", raw, 16, crc)

    dst_olr.parent.mkdir(parents=True, exist_ok=True)
    dst_olr.write_bytes(raw)

    stack_info = f" | max_stack={max_stack}/{MAX_STACK_BYTES} B" if max_stack is not None else ""
    print(
        f"[olearia_pack] {dst_olr.name} ('{applet_name}'): "
        f"file={payload_size} B | code={code_size}/{CODE_MAX} B ({100.0 * code_size / CODE_MAX:.1f}%) | "
        f"data+bss={data_size + bss_size}/{DATA_MAX} B{stack_info} | crc32=0x{crc:08X}"
    )


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Pack and validate an ARM binary into an Olearia (.olr) applet."
    )
    parser.add_argument("input_bin", type=Path, help="Input raw .bin file from objcopy")
    parser.add_argument("output_olr", type=Path, help="Output .olr file path")
    parser.add_argument("--elf", type=Path, default=None, help="Optional .elf for symbol/section checks")
    parser.add_argument("--su-dir", type=Path, default=None, help="Optional directory of .su stack usage files")
    args = parser.parse_args()

    try:
        pack_olr(args.input_bin, args.output_olr, elf_path=args.elf, su_dir=args.su_dir)
    except Exception as exc:
        print(f"[olearia_pack] FAIL: {exc}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
