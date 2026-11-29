#!/usr/bin/env python3
"""
Extract exact sizeof() and ordered vtable slots (including pure-virtual resolution
via AppleIntelICLGraphics subclasses) for core IOAcceleratorFamily2 classes on macOS 15.
"""
import struct
import sys

KC_PATH = sys.argv[1] if len(sys.argv) > 1 else "/System/Library/KernelCollections/SystemKernelExtensions.kc"

MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x02
LC_FILESET_ENTRY = 0x80000035

TARGETS = [
    ("IOAccelEventMachineFast2", "IGAccelEventMachine"),
    ("IOAccelMemoryMap",         "IGAccelMemoryMap"),
    ("IOAccel2DContext2",        "IGAccel2DContext"),
    ("IOAccelDisplayMachine",    "IGAccelDisplayMachine"),
    ("IOAccelDisplayMachine2",   "IGAccelDisplayMachine"),
    ("IOAccelDisplayPipe2",      "IGAccelDisplayPipe"),
]


def mangle_cls(name):
    return f"{len(name)}{name}"


def parse_macho_header(buf, off):
    magic, _, _, _, ncmds, sizeofcmds, _, _ = struct.unpack_from("<IIIIIIII", buf, off)
    if magic != MH_MAGIC_64:
        raise RuntimeError(f"Bad Mach-O magic 0x{magic:x} at 0x{off:x}")
    return ncmds, sizeofcmds, off + 32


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
                    if ("IOAccel" in name or "IOGraphicsAccelerator2" in name or
                        "IGAccel" in name or "IntelAccelerator" in name or
                        "__cxa_pure_virtual" in name):
                        addr_to_sym[n_value] = name
                        sym_to_addr[name] = n_value
            c += cmdsize

    load_symtab(0)
    load_symtab(target_off)
    load_symtab(icl_off)
    print(f"Loaded {len(sym_to_addr)} symbols")

    # Find pure virtual target address from __ZTV22IOGraphicsAccelerator2 slot 273
    ga2_va = sym_to_addr.get("__ZTV22IOGraphicsAccelerator2")
    pure_tgt = 0x00975ad0
    if ga2_va:
        pure_tgt = struct.unpack_from("<Q", data, vm_to_file(ga2_va) + 273 * 8)[0] & 0x3FFFFFFF

    # Dump disassembly bytes of IntelAccelerator::populateAccelConfig(IOAccelConfig *)
    pop_sym = "__ZN16IntelAccelerator19populateAccelConfigEP13IOAccelConfig"
    pop_va = sym_to_addr.get(pop_sym)
    if pop_va:
        pop_foff = vm_to_file(pop_va)
        print(f"\n=== {pop_sym} va=0x{pop_va:x} fileoff=0x{pop_foff:x} ===")
        raw = data[pop_foff : pop_foff + 160]
        print("HEX:", raw.hex())
        # Also run objdump / llvm-objdump via subprocess on raw bytes if available
        import subprocess, tempfile
        with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as tf:
            tf.write(raw)
            tmp_path = tf.name
        try:
            out = subprocess.check_output(
                ["objdump", "-D", "-b", "binary", "-m", "i386:x86-64", tmp_path],
                stderr=subprocess.STDOUT, text=True
            )
            print(out)
        except Exception as ex:
            print("objdump note:", ex)

    for base_cls, icl_cls in TARGETS[:1]:
        bm = mangle_cls(base_cls)
        im = mangle_cls(icl_cls)
        vtv_va = sym_to_addr.get(f"__ZTV{bm}")
        icl_va = sym_to_addr.get(f"__ZTV{im}")
        mc_va = (sym_to_addr.get(f"__ZN{bm}9MetaClassC2Ev") or
                 sym_to_addr.get(f"__ZN{bm}9MetaClassC1Ev"))

        print(f"\n================ {base_cls} (ICL: {icl_cls}) ================")
        if mc_va:
            code = data[vm_to_file(mc_va) : vm_to_file(mc_va) + 64]
            for j in range(len(code) - 5):
                if code[j] == 0xB9:
                    sz = struct.unpack_from("<I", code, j + 1)[0]
                    if 0x10 <= sz <= 0x20000:
                        print(f"sizeof({base_cls}) = {sz} (0x{sz:x})")
                        break
        if not vtv_va:
            print(f"  vtable __ZTV{bm} NOT FOUND")
            continue

        vtv_foff = vm_to_file(vtv_va)
        icl_foff = vm_to_file(icl_va) if icl_va else None
        # Find where own slots start (first lvl=1 slot after slot 15) and dump to end
        for slot in range(2, 360):
            val = struct.unpack_from("<Q", data, vtv_foff + slot * 8)[0]
            if val == 0:
                print(f"  END OF VTABLE at slot {slot}")
                break
            tgt = val & 0x3FFFFFFF
            lvl = (val >> 30) & 0x3
            sym = addr_to_sym.get(tgt) or addr_to_sym.get(val, "")
            is_pure = (tgt == pure_tgt)
            if lvl == 1 or is_pure or sym:
                icl_sym = ""
                if icl_foff:
                    ival = struct.unpack_from("<Q", data, icl_foff + slot * 8)[0]
                    itgt = ival & 0x3FFFFFFF
                    icl_sym = addr_to_sym.get(itgt) or addr_to_sym.get(ival, "")
                tag = "PURE" if is_pure else "    "
                print(f"  slot {slot:3d} (+0x{slot*8:03x}) [{tag}]: {sym:<70} | ICL: {icl_sym}")


if __name__ == "__main__":
    main()
