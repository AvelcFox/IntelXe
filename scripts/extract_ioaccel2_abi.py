#!/usr/bin/env python3
"""
Extract exact sizeof() and ordered vtable slots for IOGraphicsAccelerator2
from macOS 15 SystemKernelExtensions.kc (MH_FILESET Mach-O 64-bit x86_64).
"""
import struct
import sys

KC_PATH = sys.argv[1] if len(sys.argv) > 1 else "/System/Library/KernelCollections/SystemKernelExtensions.kc"

MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x02
LC_FILESET_ENTRY = 0x80000035


def parse_macho_header(buf, off):
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved = struct.unpack_from("<IIIIIIII", buf, off)
    if magic != MH_MAGIC_64:
        raise RuntimeError(f"Bad Mach-O magic 0x{magic:x} at 0x{off:x}")
    return ncmds, sizeofcmds, off + 32


def main():
    with open(KC_PATH, "rb") as f:
        data = f.read()

    ncmds, sizeofcmds, cur = parse_macho_header(data, 0)
    top_segs = []
    target_off = None
    icl_off = None

    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, cur)
        if cmd == LC_SEGMENT_64:
            segname = data[cur + 8 : cur + 24].split(b"\0", 1)[0].decode("ascii", "replace")
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", data, cur + 24)
            top_segs.append((vmaddr, vmsize, fileoff, filesize, segname))
        elif cmd == LC_FILESET_ENTRY:
            vmaddr, fileoff, entry_id_off, _res = struct.unpack_from("<QQII", data, cur + 8)
            eid = data[cur + entry_id_off : data.index(b"\0", cur + entry_id_off)].decode("ascii", "replace")
            if eid == "com.apple.iokit.IOAcceleratorFamily2":
                target_off = fileoff
                print(f"Found IOAcceleratorFamily2 at fileoff=0x{fileoff:x} vmaddr=0x{vmaddr:x}")
            elif eid == "com.apple.driver.AppleIntelICLGraphics":
                icl_off = fileoff
                print(f"Found AppleIntelICLGraphics at fileoff=0x{fileoff:x} vmaddr=0x{vmaddr:x}")
        cur += cmdsize

    if target_off is None:
        print("ERROR: com.apple.iokit.IOAcceleratorFamily2 not found in fileset")
        sys.exit(1)

    def vm_to_file(va):
        for vmaddr, vmsize, fileoff, filesize, _ in top_segs:
            if vmaddr <= va < vmaddr + vmsize:
                return fileoff + (va - vmaddr)
        return None

    # Parse IOAcceleratorFamily2 sub-Mach-O + top-level symtab
    # First collect all symbols from top-level LC_SYMTAB (filesets put unified symtab at top level)
    addr_to_sym = {}
    sym_to_addr = {}

    def load_symtab(macho_off):
        nc, _, c = parse_macho_header(data, macho_off)
        for _ in range(nc):
            cmd, cmdsize = struct.unpack_from("<II", data, c)
            if cmd == LC_SYMTAB:
                symoff, nsyms, stroff, strsize = struct.unpack_from("<IIII", data, c + 8)
                for i in range(nsyms):
                    n_strx, n_type, n_sect, n_desc, n_value = struct.unpack_from("<IBBHQ", data, symoff + i * 16)
                    if n_value == 0:
                        continue
                    end = data.index(b"\0", stroff + n_strx)
                    name = data[stroff + n_strx : end].decode("ascii", "replace")
                    if "IOGraphicsAccelerator2" in name or "IntelAccelerator" in name or "IOAccel" in name or "IOService" in name or "OSObject" in name or "OSMetaClass" in name or "__cxa_pure_virtual" in name:
                        addr_to_sym[n_value] = name
                        sym_to_addr[name] = n_value
            c += cmdsize

    load_symtab(0)
    load_symtab(target_off)
    if icl_off is not None:
        load_symtab(icl_off)
    print(f"Loaded {len(sym_to_addr)} relevant symbols")

    # Find __ZTV22IOGraphicsAccelerator2
    vtv_name = "__ZTV22IOGraphicsAccelerator2"
    vtv_va = sym_to_addr.get(vtv_name)
    if not vtv_va:
        print("ERROR: __ZTV22IOGraphicsAccelerator2 not found")
        sys.exit(1)

    vtv_foff = vm_to_file(vtv_va)
    print(f"{vtv_name}: va=0x{vtv_va:x} fileoff=0x{vtv_foff:x}")

    # Find MetaClass constructor to inspect sizeof(IOGraphicsAccelerator2)
    # OSMetaClass::OSMetaClass(const char *className, const OSMetaClass *superclass, unsigned int classSize)
    # On x86_64 SysV ABI: RDI=this, RSI=className, RDX=superclass, ECX=classSize
    mc_ctor = sym_to_addr.get("__ZN22IOGraphicsAccelerator29MetaClassC2Ev") or sym_to_addr.get("__ZN22IOGraphicsAccelerator29MetaClassC1Ev")
    if mc_ctor:
        mc_foff = vm_to_file(mc_ctor)
        code = data[mc_foff : mc_foff + 64]
        print(f"MetaClass ctor va=0x{mc_ctor:x} bytes={code[:40].hex()}")
        # Look for mov ecx, imm32 (0xB9 xx xx xx xx)
        for j in range(len(code) - 5):
            if code[j] == 0xB9:
                sz = struct.unpack_from("<I", code, j + 1)[0]
                if 0x80 <= sz <= 0x10000:
                    print(f"Candidate sizeof(IOGraphicsAccelerator2) = {sz} (0x{sz:x}) at +{j}")

    # Dump vtable entries starting at slot 2 (slots 0,1 are offset-to-top and RTTI)
    # SystemKernelExtensions.kc uses DYLD_CHAINED_PTR_64_KERNEL_CACHE:
    #   bits [29:0] = target vm offset from KC base (0x3FFFFFFF mask)
    #   bits [50:49] = cache level (0 = BootKC/kernel, 1 = SystemKC)
    icl_vtv_va = sym_to_addr.get("__ZTV16IntelAccelerator")
    icl_vtv_foff = vm_to_file(icl_vtv_va) if icl_vtv_va else None
    print(f"__ZTV16IntelAccelerator: va={hex(icl_vtv_va) if icl_vtv_va else None}")

    print("=== VTABLE __ZTV22IOGraphicsAccelerator2 vs __ZTV16IntelAccelerator (slots 268..352) ===")
    for slot in range(268, 353):
        val = struct.unpack_from("<Q", data, vtv_foff + slot * 8)[0]
        if val == 0:
            print(f"--- END OF VTABLE at slot {slot} ---")
            break
        target = val & 0x3FFFFFFF
        sym = addr_to_sym.get(target) or addr_to_sym.get(val, "")
        icl_sym = ""
        if icl_vtv_foff:
            ival = struct.unpack_from("<Q", data, icl_vtv_foff + slot * 8)[0]
            itgt = ival & 0x3FFFFFFF
            icl_sym = addr_to_sym.get(itgt) or addr_to_sym.get(ival, "")
        marker = "PURE" if (val & 0x3FFFFFFF) == 0x00975ad0 else "    "
        print(f"slot {slot:3d} (+0x{slot*8:03x}) [{marker}]: {sym:<75} | ICL: {icl_sym}")


if __name__ == "__main__":
    main()
