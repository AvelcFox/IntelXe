#!/usr/bin/env python3
"""
Disassemble IOGraphicsAccelerator2::start() and key IntelAccelerator methods
from macOS 15 SystemKernelExtensions.kc using Xcode llvm-objdump.
"""
import struct
import subprocess
import sys
import tempfile

KC_PATH = sys.argv[1] if len(sys.argv) > 1 else "/System/Library/KernelCollections/SystemKernelExtensions.kc"

MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x02
LC_FILESET_ENTRY = 0x80000035


def parse_macho_header(buf, off):
    magic, _, _, _, ncmds, sizeofcmds, _, _ = struct.unpack_from("<IIIIIIII", buf, off)
    if magic != MH_MAGIC_64:
        raise RuntimeError(f"Bad Mach-O magic 0x{magic:x}")
    return ncmds, sizeofcmds, off + 32


def wrap_elf64(code_bytes, vaddr):
    # Minimal ELF64 x86_64 executable wrapping code_bytes at vaddr for llvm-objdump
    ehdr_size = 64
    phdr_size = 56
    off = ehdr_size + phdr_size
    ehdr = struct.pack(
        "<16sHHIQQQIHHHHHH",
        b"\x7fELF\x02\x01\x01\x00" + b"\x00" * 8,
        2, 62, 1, vaddr, ehdr_size, 0, 0, ehdr_size, phdr_size, 1, 0, 0, 0
    )
    phdr = struct.pack(
        "<IIQQQQQQ",
        1, 5, off, vaddr, vaddr, len(code_bytes), len(code_bytes), 0x1000
    )
    return ehdr + phdr + code_bytes


def main():
    with open(KC_PATH, "rb") as f:
        data = f.read()

    ncmds, _, cur = parse_macho_header(data, 0)
    top_segs = []
    target_off = None
    icl_off = None

    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, cur)
        if cmd == LC_SEGMENT_64:
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", data, cur + 24)
            top_segs.append((vmaddr, vmsize, fileoff, filesize))
        elif cmd == LC_FILESET_ENTRY:
            vmaddr, fileoff, entry_id_off, _ = struct.unpack_from("<QQII", data, cur + 8)
            eid = data[cur + entry_id_off : data.index(b"\0", cur + entry_id_off)].decode("ascii", "replace")
            if eid == "com.apple.iokit.IOAcceleratorFamily2":
                target_off = fileoff
            elif eid == "com.apple.driver.AppleIntelICLGraphics":
                icl_off = fileoff
        cur += cmdsize

    def vm_to_file(va):
        for vmaddr, vmsize, fileoff, _ in top_segs:
            if vmaddr <= va < vmaddr + vmsize:
                return fileoff + (va - vmaddr)
        return None

    addr_to_sym = {}
    sym_to_addr = {}

    def load_symtab(macho_off):
        if macho_off is None:
            return
        nc, _, c = parse_macho_header(data, macho_off)
        for _ in range(nc):
            cmd, cmdsize = struct.unpack_from("<II", data, c)
            if cmd == LC_SYMTAB:
                symoff, nsyms, stroff, _ = struct.unpack_from("<IIII", data, c + 8)
                for i in range(nsyms):
                    n_strx, _, _, _, n_value = struct.unpack_from("<IBBHQ", data, symoff + i * 16)
                    if n_value == 0:
                        continue
                    end = data.index(b"\0", stroff + n_strx)
                    name = data[stroff + n_strx : end].decode("ascii", "replace")
                    addr_to_sym[n_value] = name
                    sym_to_addr[name] = n_value
            c += cmdsize

    load_symtab(0)
    load_symtab(target_off)
    load_symtab(icl_off)

    funcs = [
        ("__ZN22IOGraphicsAccelerator25startEP9IOService", 1800),
        ("__ZN16IntelAccelerator19populateAccelConfigEP13IOAccelConfig", 512),
        ("__ZN16IntelAccelerator19createKernelGPUTaskEv", 256),
        ("__ZN16IntelAccelerator17createUserGPUTaskEv", 256),
        ("__ZN16IntelAccelerator15newEventMachineEv", 256),
        ("__ZN16IntelAccelerator17newDisplayMachineEv", 256),
        ("__ZN16IntelAccelerator14getStampMemoryEPj", 256),
    ]

    objdump = subprocess.check_output(["xcrun", "--find", "llvm-objdump"], text=True).strip()

    for sym, length in funcs:
        va = sym_to_addr.get(sym)
        if not va:
            print(f"=== {sym} NOT FOUND ===")
            continue
        foff = vm_to_file(va)
        raw = data[foff : foff + length]
        elf = wrap_elf64(raw, va)
        with tempfile.NamedTemporaryFile(suffix=".elf", delete=False) as tf:
            tf.write(elf)
            tmp_path = tf.name
        print(f"\n=== {sym} (va=0x{va:x}) ===")
        out = subprocess.check_output([objdump, "-d", "--x86-asm-syntax=intel", tmp_path], text=True)
        for line in out.splitlines():
            # Annotate direct call targets if known
            if "call" in line and "0x" in line:
                parts = line.split("0x")[-1].strip()
                try:
                    tva = int(parts, 16)
                    tsym = addr_to_sym.get(tva) or addr_to_sym.get(tva & 0x3FFFFFFF)
                    if tsym:
                        line += f"  # {tsym}"
                except ValueError:
                    pass
            print(line)


if __name__ == "__main__":
    main()
