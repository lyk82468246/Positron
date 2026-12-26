#!/usr/bin/env python3
"""
scripts/fix_cegcc_pe.py - Normalize CeGCC PE DLL headers for WM 6.1 / 6.5 loader.

Windows Mobile 6.1/6.5 (CE 5.2 build 19209+) rejects standard CeGCC DLLs with
ERROR_BAD_EXE_FORMAT (193) due to:
  1. Non-zero DataDirectory[12] (IAT) pointing inside .idata alongside Import Directory.
  2. Writable .text section (IMAGE_SCN_MEM_WRITE) and COFF alignment flags
     (0x00F00000) left in PE section characteristics.
  3. Machine=0x01C0 (ARM) instead of 0x01C2 (Thumb/ARMV4I interwork).
"""

import struct
import sys


def fix_pe(path):
    with open(path, "rb") as handle:
        data = bytearray(handle.read())
    if data[:2] != b"MZ":
        raise ValueError("Not a DOS/PE file: " + path)
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\x00\x00":
        raise ValueError("Missing PE signature: " + path)

    coff_off = pe_off + 4
    machine, num_sec, _, _, _, opt_size, _ = struct.unpack_from(
        "<HHIIIHH", data, coff_off)
    if machine not in (0x01C0, 0x01C2):
        raise ValueError("Unexpected machine 0x%04X" % machine)

    # 1. Normalize Machine to 0x01C2 (Thumb/ARMV4I, matches VS2008 DLLs)
    struct.pack_into("<H", data, coff_off, 0x01C2)

    opt_off = coff_off + 20
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != 0x010B:
        raise ValueError("Expected PE32 optional header (0x010B)")

    # 2. OS version 5.00, checksum 0, stack reserve 1 MiB (matches VS2008)
    struct.pack_into("<HH", data, opt_off + 40, 5, 0)
    struct.pack_into("<I", data, opt_off + 64, 0)
    struct.pack_into("<I", data, opt_off + 72, 0x100000)

    # 3. Zero DataDirectory[12] (IAT) for WM 6.1/6.5 Slot-60/61 compatibility
    num_rva = struct.unpack_from("<I", data, opt_off + 92)[0]
    if num_rva > 12:
        iat_off = opt_off + 96 + 12 * 8
        struct.pack_into("<II", data, iat_off, 0, 0)

    # 4. Strip COFF align bits (0x00F00000) and WRITE from .text, and record sections
    sec_off = opt_off + opt_size
    sections = []
    for i in range(num_sec):
        s = sec_off + i * 40
        name = bytes(data[s:s + 8]).rstrip(b"\x00")
        vsize, vaddr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, s + 8)
        chars = struct.unpack_from("<I", data, s + 36)[0]
        chars &= ~0x00F00000
        if name == b".text":
            chars &= ~0x80000000  # clear IMAGE_SCN_MEM_WRITE -> 0x60000020
        struct.pack_into("<I", data, s + 36, chars)
        sections.append((name, vaddr, vsize, raw_ptr, raw_size))

    # 5. Validate every HIGHLOW base relocation target lies inside a mapped PE section
    # (WinCE 5.2 RelocatePage aborts demand-paging with 0xC0000005 if a target RVA
    # falls in an unmapped inter-section gap, e.g. GCC -O3 &sym[-1] at section start).
    image_base = struct.unpack_from("<I", data, opt_off + 28)[0]
    if num_rva > 5:
        reloc_rva, reloc_size = struct.unpack_from("<II", data, opt_off + 96 + 5 * 8)
        if reloc_rva and reloc_size:
            def rva_to_off(rva):
                for _, va, vs, rp, rs in sections:
                    if va <= rva < va + max(vs, rs):
                        return rp + (rva - va)
                return None

            def target_in_section(rva):
                for _, va, vs, _, _ in sections:
                    if va <= rva < va + vs:
                        return True
                return False

            reloc_off = rva_to_off(reloc_rva)
            if reloc_off is None:
                raise ValueError("Cannot map .reloc RVA 0x%X" % reloc_rva)
            pos = 0
            checked = 0
            while pos + 8 <= reloc_size:
                page_rva, blk_size = struct.unpack_from("<II", data, reloc_off + pos)
                if blk_size < 8:
                    break
                count = (blk_size - 8) // 2
                for j in range(count):
                    entry = struct.unpack_from("<H", data, reloc_off + pos + 8 + j * 2)[0]
                    rtype = entry >> 12
                    roff = entry & 0x0FFF
                    if rtype == 3:  # IMAGE_REL_BASED_HIGHLOW
                        site_off = rva_to_off(page_rva + roff)
                        if site_off is None:
                            raise ValueError("Reloc site RVA 0x%X outside sections" % (page_rva + roff))
                        target_va = struct.unpack_from("<I", data, site_off)[0]
                        target_rva = target_va - image_base
                        if not target_in_section(target_rva):
                            raise ValueError(
                                "WinCE 5.2 RelocatePage hazard: reloc at RVA 0x%X targets 0x%X (RVA 0x%X) outside all PE sections!"
                                % (page_rva + roff, target_va, target_rva)
                            )
                        checked += 1
                pos += blk_size
            print("Verified %d HIGHLOW base relocations strictly inside PE sections." % checked)

    with open(path, "wb") as handle:
        handle.write(data)
    print("Normalized CeGCC PE for WM6.1/6.5: %s (sections=%d)" %
          (path, num_sec))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("Usage: fix_cegcc_pe.py <dll_path>")
    fix_pe(sys.argv[1])
