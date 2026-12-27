#!/usr/bin/env python3
"""Decode an Olearia BACKUP_SRAM CrashRecord and symbolize PC/LR via addr2line."""

import argparse
import shutil
import subprocess
import sys

CFSR_BITS = [
    (0, "IACCVIOL (Instruction access violation)"),
    (1, "DACCVIOL (Data access violation)"),
    (3, "MUNSTKERR (MemManage unstacking fault)"),
    (4, "MSTKERR (MemManage stacking fault - e.g. DTCM stack guard)"),
    (5, "MLSPERR (MemManage FP lazy state preservation)"),
    (7, "MMARVALID (MMFAR holds valid fault address)"),
    (8, "IBUSERR (Instruction bus error)"),
    (9, "PRECISERR (Precise data bus error)"),
    (10, "IMPRECISERR (Imprecise data bus error)"),
    (11, "UNSTKERR (BusFault unstacking fault)"),
    (12, "STKERR (BusFault stacking fault)"),
    (15, "BFARVALID (BFAR holds valid fault address)"),
    (16, "UNDEFINSTR (Undefined instruction)"),
    (17, "INVSTATE (Invalid EPSR / Thumb bit)"),
    (18, "INVPC (Invalid PC load)"),
    (19, "NOCP (Coprocessor disabled)"),
    (24, "UNALIGNED (Unaligned memory access)"),
    (25, "DIVBYZERO (Divide by zero)"),
]

HFSR_BITS = [
    (1, "VECTTBL (BusFault on vector table read)"),
    (30, "FORCED (Escalated configurable fault)"),
    (31, "DEBUGEVT (Debug event)"),
]


def parse_hex(val: str) -> int:
    return int(val, 0)


def decode_flags(val: int, bits) -> list:
    return [desc for bit, desc in bits if val & (1 << bit)]


def symbolize(elf_path: str, addr: int, tool: str) -> str:
    if not elf_path or addr == 0 or not tool:
        return "(not symbolized)"
    try:
        out = subprocess.check_output(
            [tool, "-e", elf_path, "-f", "-C", "-i", f"0x{addr:08x}"],
            stderr=subprocess.DEVNULL,
            text=True,
        ).strip()
        return " @ ".join(line.strip() for line in out.splitlines() if line.strip())
    except Exception as exc:
        return f"(addr2line error: {exc})"


def main() -> int:
    ap = argparse.ArgumentParser(description="Decode Olearia CrashRecord fault registers.")
    ap.add_argument("--pc", required=True, type=parse_hex, help="fault_pc (hex or int)")
    ap.add_argument("--lr", default=0, type=parse_hex, help="fault_lr (hex or int)")
    ap.add_argument("--cfsr", default=0, type=parse_hex, help="fault_cfsr (hex or int)")
    ap.add_argument("--hfsr", default=0, type=parse_hex, help="fault_hfsr (hex or int)")
    ap.add_argument("--mmfar", default=0, type=parse_hex, help="fault_mmfar (hex or int)")
    ap.add_argument("--bfar", default=0, type=parse_hex, help="fault_bfar (hex or int)")
    ap.add_argument("--host-elf", default="build/olearia.elf", help="Host ELF path")
    ap.add_argument("--applet-elf", default="", help="Optional applet ELF path")
    args = ap.parse_args()

    tool = shutil.which("arm-none-eabi-addr2line") or ""
    applet_base = 0x24040000
    is_applet_pc = 0x24040000 <= args.pc < 0x24080000
    is_applet_lr = 0x24040000 <= args.lr < 0x24080000

    print("=== Olearia CrashRecord Decode ===")
    print(f"PC   : 0x{args.pc:08x}  [{'APPLET' if is_applet_pc else 'HOST'}]")
    pc_elf = args.applet_elf if (is_applet_pc and args.applet_elf) else args.host_elf
    print(f"  -> {symbolize(pc_elf, args.pc, tool)}")
    if args.lr:
        print(f"LR   : 0x{args.lr:08x}  [{'APPLET' if is_applet_lr else 'HOST'}]")
        lr_elf = args.applet_elf if (is_applet_lr and args.applet_elf) else args.host_elf
        print(f"  -> {symbolize(lr_elf, args.lr, tool)}")
    if args.cfsr:
        print(f"CFSR : 0x{args.cfsr:08x}")
        for d in decode_flags(args.cfsr, CFSR_BITS):
            print(f"  - {d}")
    if args.hfsr:
        print(f"HFSR : 0x{args.hfsr:08x}")
        for d in decode_flags(args.hfsr, HFSR_BITS):
            print(f"  - {d}")
    if args.mmfar:
        print(f"MMFAR: 0x{args.mmfar:08x}")
    if args.bfar:
        print(f"BFAR : 0x{args.bfar:08x}")
    if is_applet_pc and not args.applet_elf:
        print(f"Tip  : pass --applet-elf <path>.elf (offset +0x{args.pc - applet_base:x})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
