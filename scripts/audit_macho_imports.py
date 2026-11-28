#!/usr/bin/env python3
"""Mach-O 64-bit Header, LC_DYSYMTAB, and mutually-exclusive KPI import auditor."""

import struct
import sys
from collections import Counter
from pathlib import Path

MH_MAGIC_64 = 0xFEEDFACF
LC_SYMTAB = 0x2
LC_DYSYMTAB = 0xB

N_STAB = 0xE0
N_TYPE = 0x0E
N_UNDF = 0x00
N_EXT = 0x01
N_PEXT = 0x10
N_WEAK_REF = 0x0040
N_WEAK_DEF = 0x0080

MH_FLAGS = {
    0x1: "MH_NOUNDEFS",
    0x4: "MH_DYLDLINK",
    0x80: "MH_TWOLEVEL",
}


def classify_import(sym: str) -> tuple[str, str]:
    """Mutually exclusive priority-ordered classification (no double counting)."""
    # 1. C++ ABI / compiler runtime
    if sym in ("___cxa_atexit", "___dso_handle", "__ZdlPv", "__ZdlPvm", "__Znwm", "__Znam") or sym.startswith("__cxa_"):
        return ("C++ ABI", "libkmodc++ / ABI")
    if sym.startswith("___stack_chk") or sym in ("_memcpy", "_memset", "_memmove"):
        return ("libkern / compiler-rt", "com.apple.kpi.libkern")
    # 2. Kernel C / libkern / mach
    if sym in ("_IOLog", "_PE_parse_boot_argn"):
        return ("IOKit / libkern C API", "com.apple.kpi.iokit / libkern")
    # 3. IOPCIFamily (check before IOService/OSMetaClass)
    if "11IOPCIDevice" in sym:
        return ("IOPCIFamily", "com.apple.iokit.IOPCIFamily")
    # 4. IOKit classes by defining class prefix (Itanium C++ mangling __ZN<len><Class>...)
    if "__ZN9IOService" in sym or "__ZNK9IOService" in sym or "__ZTV9IOService" in sym:
        return ("IOKit (IOService)", "com.apple.kpi.iokit")
    if "__ZN15IORegistryEntry" in sym or "__ZNK15IORegistryEntry" in sym:
        return ("IOKit (IORegistryEntry)", "com.apple.kpi.iokit")
    if "__ZN18IOMemoryDescriptor" in sym or "__ZNK18IOMemoryDescriptor" in sym:
        return ("IOKit (IOMemoryDescriptor)", "com.apple.kpi.iokit")
    if "__ZN11OSMetaClass" in sym or "__ZNK11OSMetaClass" in sym or "__ZN15OSMetaClassBase" in sym or "__ZNK15OSMetaClassBase" in sym:
        return ("libkern C++ (OSMetaClass)", "com.apple.kpi.libkern")
    if "__ZN8OSObject" in sym or "__ZNK8OSObject" in sym:
        return ("libkern C++ (OSObject)", "com.apple.kpi.libkern")
    # 5. Any remaining IOKit / OS symbols
    if "IOService" in sym or "IOMemory" in sym or "IOWorkLoop" in sym or "IOUserClient" in sym:
        return ("IOKit (Other)", "com.apple.kpi.iokit")
    if "OSMetaClass" in sym or "OSObject" in sym or "OSDictionary" in sym or "OSSerialize" in sym:
        return ("libkern C++ (Other)", "com.apple.kpi.libkern")
    return ("Unknown", "UNVERIFIED")


def parse_macho(path: Path) -> None:
    data = path.read_bytes()
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved = struct.unpack_from("<IIIIIIII", data, 0)
    if magic != MH_MAGIC_64:
        raise SystemExit(f"Not MH_MAGIC_64: 0x{magic:x}")

    flag_names = [name for bit, name in MH_FLAGS.items() if flags & bit]
    print(f"File: {path}")
    print(f"mach_header_64: magic=0x{magic:08x} cputype=0x{cputype:x} filetype={filetype} ncmds={ncmds} flags=0x{flags:x} ({' | '.join(flag_names)})")

    symoff = nsyms = stroff = strsize = 0
    dysym = None
    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == LC_SYMTAB:
            _, _, symoff, nsyms, stroff, strsize = struct.unpack_from("<IIIIII", data, off)
        elif cmd == LC_DYSYMTAB:
            dysym = struct.unpack_from("<20I", data, off)
        off += cmdsize

    print(f"LC_SYMTAB: symoff={symoff} nsyms={nsyms} stroff={stroff} strsize={strsize}")
    if dysym:
        ilocalsym, nlocalsym, iextdefsym, nextdefsym, iundefsym, nundefsym = dysym[2:8]
        print(f"LC_DYSYMTAB: ilocalsym={ilocalsym} nlocalsym={nlocalsym} iextdefsym={iextdefsym} nextdefsym={nextdefsym} iundefsym={iundefsym} nundefsym={nundefsym}")
    else:
        raise SystemExit("Missing LC_DYSYMTAB")

    strtab = data[stroff:stroff + strsize]
    undef_entries = []
    for idx in range(nsyms):
        n_strx, n_type, n_sect, n_desc, n_value = struct.unpack_from("<IBBHQ", data, symoff + idx * 16)
        end = strtab.find(b"\x00", n_strx)
        name = strtab[n_strx:end].decode("utf-8", errors="replace")
        is_stab = (n_type & N_STAB) != 0
        sym_type = n_type & N_TYPE
        if not is_stab and sym_type == N_UNDF and (n_type & N_EXT):
            undef_entries.append((name, n_type, n_sect, n_desc, n_value))

    print(f"Parsed N_UNDF|N_EXT entries: {len(undef_entries)} (expected nundefsym={nundefsym})")
    assert len(undef_entries) == nundefsym, "Mismatch between N_UNDF|N_EXT count and LC_DYSYMTAB.nundefsym!"

    unique_names = set(e[0] for e in undef_entries)
    weak_count = sum(1 for e in undef_entries if (e[3] & N_WEAK_REF) != 0)
    print(f"Unique undefined symbols: {len(unique_names)}, duplicates: {len(undef_entries) - len(unique_names)}")
    print(f"Weak refs (N_WEAK_REF): {weak_count}, Normal imports: {len(undef_entries) - weak_count}")

    cat_counts = Counter()
    bundle_counts = Counter()
    for name, n_type, n_sect, n_desc, n_value in undef_entries:
        cat, bundle = classify_import(name)
        cat_counts[cat] += 1
        bundle_counts[bundle] += 1

    print("\n=== Mutually Exclusive Import Categories ===")
    total = 0
    for cat, cnt in sorted(cat_counts.items(), key=lambda x: (-x[1], x[0])):
        print(f"  {cat:30s}: {cnt}")
        total += cnt
    print(f"  {'TOTAL':30s}: {total} (matches nundefsym={nundefsym})")
    assert total == nundefsym

    print("\n=== OSBundleLibraries Mapping ===")
    for b, cnt in sorted(bundle_counts.items(), key=lambda x: (-x[1], x[0])):
        print(f"  {b:35s}: {cnt}")

    print("\n=== Sample nlist_64 Undefined Records (first 15) ===")
    print("| Symbol | n_type | n_desc | n_value | Classification |")
    print("|---|---|---|---|---|")
    for name, n_type, n_sect, n_desc, n_value in undef_entries[:15]:
        cat, _ = classify_import(name)
        print(f"| `{name}` | `0x{n_type:02x}` | `0x{n_desc:04x}` | `0x{n_value:016x}` | {cat} |")


if __name__ == "__main__":
    target = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("build/ci_audit/IntelXeFramebuffer.kext/Contents/MacOS/IntelXeFramebuffer")
    parse_macho(target)
