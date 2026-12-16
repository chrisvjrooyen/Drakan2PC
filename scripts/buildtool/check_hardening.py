#!/usr/bin/env python3
"""Report and check the exploit mitigations of built programs (the dedicated server, the game).

Windows PE: ASLR (DYNAMICBASE, HIGHENTROPYVA), DEP (NXCOMPAT), Control Flow Guard (GUARD_CF and the load config's guard
flags), the /GS security cookie and CET shadow stack compatibility (/CETCOMPAT).
Linux ELF: PIE, full RELRO (GNU_RELRO + BIND_NOW), a stack that is not executable, the stack protector and
_FORTIFY_SOURCE (their libc symbols) and CET (the IBT / SHSTK GNU property).

    python scripts/buildtool/check_hardening.py build/net-gui/Release/drakan_server.exe
    python scripts/buildtool/check_hardening.py --require server build/release/drakan_server

--require server fails (exit 1) when a mitigation the server build turns on (cmake/CompilerOptions.cmake) is missing.
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

# The mitigations every shipped server must have. CET is reported but only required where the toolchain has it.
SERVER_PE = ("DYNAMICBASE", "HIGHENTROPYVA", "NXCOMPAT", "GUARD_CF", "GS")
SERVER_ELF = ("PIE", "RELRO", "BIND_NOW", "NX_STACK", "STACK_PROTECTOR")


def pe_mitigations(data: bytes) -> dict[str, bool]:
    if data[:2] != b"MZ":
        raise ValueError("not a PE file")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe : pe + 4] != b"PE\0\0":
        raise ValueError("no PE signature")
    sections = struct.unpack_from("<H", data, pe + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", data, opt)[0]
    if magic != 0x20B:
        raise ValueError("only PE32+ (x64) images are checked")
    dll_chars = struct.unpack_from("<H", data, opt + 70)[0]
    dirs = opt + 112
    count = struct.unpack_from("<I", data, opt + 108)[0]

    def directory(index: int) -> tuple[int, int]:
        if index >= count:
            return 0, 0
        return struct.unpack_from("<II", data, dirs + 8 * index)

    table = opt + opt_size
    secs = []
    for i in range(sections):
        _, vsize, vaddr, rsize, raddr = struct.unpack_from("<8sIIII", data, table + 40 * i)
        secs.append((vaddr, max(vsize, rsize), raddr))

    def offset(rva: int) -> int | None:
        for vaddr, size, raddr in secs:
            if vaddr <= rva < vaddr + size:
                return raddr + rva - vaddr
        return None

    out = {
        "DYNAMICBASE": bool(dll_chars & 0x40),
        "HIGHENTROPYVA": bool(dll_chars & 0x20),
        "NXCOMPAT": bool(dll_chars & 0x100),
        "GUARD_CF": False,
        "GS": False,
        "CETCOMPAT": False,
    }
    rva, size = directory(10)  # load config
    at = offset(rva) if rva else None
    if at is not None and size >= 0x94:
        cookie = struct.unpack_from("<Q", data, at + 0x58)[0]
        guard_flags = struct.unpack_from("<I", data, at + 0x90)[0]
        out["GS"] = cookie != 0
        out["GUARD_CF"] = bool(dll_chars & 0x4000) and bool(guard_flags & 0x100)  # CF_INSTRUMENTED
    rva, size = directory(6)  # debug
    at = offset(rva) if rva else None
    if at is not None:
        for i in range(size // 28):
            _, _, _, _, kind, dsize, _, raw = struct.unpack_from("<IIHHIIII", data, at + 28 * i)
            if kind == 20 and dsize >= 4:  # IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS
                out["CETCOMPAT"] = bool(struct.unpack_from("<I", data, raw)[0] & 0x1)
    return out


def elf_mitigations(data: bytes) -> dict[str, bool]:
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ValueError("only 64-bit little-endian ELF files are checked")
    e_type = struct.unpack_from("<H", data, 16)[0]
    phoff = struct.unpack_from("<Q", data, 32)[0]
    shoff = struct.unpack_from("<Q", data, 40)[0]
    phentsize, phnum, shentsize, shnum = struct.unpack_from("<HHHH", data, 54)
    out = {
        "PIE": False,
        "RELRO": False,
        "BIND_NOW": False,
        "NX_STACK": False,
        "STACK_PROTECTOR": False,
        "FORTIFY": False,
        "CET": False,
    }
    dynamic = None
    has_interp = False
    for i in range(phnum):
        p_type, p_flags, p_offset, _, _, p_filesz = struct.unpack_from("<IIQQQQ", data, phoff + phentsize * i)
        if p_type == 3:
            has_interp = True
        elif p_type == 2:
            dynamic = (p_offset, p_filesz)
        elif p_type == 0x6474E552:
            out["RELRO"] = True
        elif p_type == 0x6474E551:
            out["NX_STACK"] = not (p_flags & 1)
        elif p_type == 0x6474E553:  # GNU_PROPERTY: x86 feature 1 (IBT = 1, SHSTK = 2)
            end = p_offset + p_filesz
            at = p_offset
            while at + 16 <= end:
                namesz, descsz, _ = struct.unpack_from("<III", data, at)
                desc = at + 12 + ((namesz + 3) & ~3)
                pos = desc
                while pos + 8 <= desc + descsz:
                    pr_type, pr_size = struct.unpack_from("<II", data, pos)
                    if pr_type == 0xC0000002 and pr_size >= 4:
                        out["CET"] = (struct.unpack_from("<I", data, pos + 8)[0] & 3) == 3
                    pos += 8 + ((pr_size + 7) & ~7)
                at = desc + ((descsz + 7) & ~7)
    flags_1 = 0
    if dynamic:
        at, end = dynamic[0], dynamic[0] + dynamic[1]
        while at + 16 <= end:
            tag, val = struct.unpack_from("<qQ", data, at)
            at += 16
            if tag == 0:
                break
            if tag == 24 or (tag == 30 and val & 0x8):  # DT_BIND_NOW, DT_FLAGS & DF_BIND_NOW
                out["BIND_NOW"] = True
            if tag == 0x6FFFFFFB:  # DT_FLAGS_1
                flags_1 = val
                if val & 0x1:  # DF_1_NOW
                    out["BIND_NOW"] = True
    out["PIE"] = e_type == 3 and (bool(flags_1 & 0x08000000) or has_interp)  # DF_1_PIE
    # Imported libc symbols: the stack protector's failure handler and the fortified (_chk) functions.
    names = set()
    for i in range(shnum):
        sh = shoff + shentsize * i
        _, sh_type, _, _, sh_offset, sh_size, sh_link, _, _, sh_entsize = struct.unpack_from("<IIQQQQIIQQ", data, sh)
        if sh_type not in (2, 11) or not sh_entsize:  # SYMTAB, DYNSYM
            continue
        strtab = shoff + shentsize * sh_link
        str_offset = struct.unpack_from("<Q", data, strtab + 24)[0]
        for j in range(sh_size // sh_entsize):
            st_name = struct.unpack_from("<I", data, sh_offset + sh_entsize * j)[0]
            start = str_offset + st_name
            names.add(data[start : data.index(b"\0", start)].decode("ascii", "replace"))
    out["STACK_PROTECTOR"] = "__stack_chk_fail" in names
    out["FORTIFY"] = any(n.startswith("__") and n.endswith("_chk") and n != "__stack_chk_fail" for n in names)
    return out


def mitigations(path: Path) -> tuple[str, dict[str, bool]]:
    data = path.read_bytes()
    if data[:2] == b"MZ":
        return "pe", pe_mitigations(data)
    return "elf", elf_mitigations(data)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+", type=Path)
    ap.add_argument("--require", choices=["server"], help="fail when a mitigation of this build kind is missing")
    args = ap.parse_args()
    failed = False
    for path in args.files:
        kind, found = mitigations(path)
        print(f"{path}: " + "  ".join(f"{k}={'yes' if v else 'NO'}" for k, v in found.items()))
        if args.require == "server":
            missing = [k for k in (SERVER_PE if kind == "pe" else SERVER_ELF) if not found[k]]
            if missing:
                print(f"{path}: missing {', '.join(missing)}", file=sys.stderr)
                failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
