"""Adds ArmorGlow.dll to the import table of l2.exe, so the game loads the DLL at start.

The import directory is rebuilt (existing entries copied as they are, the new one appended). It goes in the
unused space at the end of the last section when that section is writable and has room (the way nosleep.dll
was added to the patched l2.exe); otherwise a new section (.rimp, read/write) is added for it, which is what
an unmodified l2.exe needs (its last section, .rsrc, is read only). The original IATs keep their addresses.
Running it again on a patched file does nothing.

Usage: py -3 tools/add_import.py <path to l2.exe> [dll name] [function name]
Needs: pip install pefile
"""
import shutil
import struct
import sys

import pefile

SCN_WRITE = 0x80000000
NEW_SECTION = b".rimp"
NEW_SECTION_FLAGS = 0xC0000040  # initialized data, read, write


def align(value, to):
    return (value + to - 1) // to * to


def build(start, old, dll, func):
    """Import directory at RVA start: descriptors (old + new + terminator), dll name, hint/name, ILT, IAT."""
    desc_size = (len(old) + 2) * 20
    name_rva = start + desc_size
    hint_rva = align(name_rva + len(dll) + 1, 2)
    ilt_rva = align(hint_rva + 2 + len(func) + 1, 4)
    iat_rva = ilt_rva + 8
    end = iat_rva + 8

    blob = bytearray(end - start)
    put = lambda rva, data: blob.__setitem__(slice(rva - start, rva - start + len(data)), data)
    for i, d in enumerate(old):
        put(start + i * 20, d)
    put(start + len(old) * 20, struct.pack("<5I", ilt_rva, 0, 0, name_rva, iat_rva))
    put(name_rva, dll + b"\0")
    put(hint_rva, b"\0\0" + func + b"\0")
    put(ilt_rva, struct.pack("<2I", hint_rva, 0))
    put(iat_rva, struct.pack("<2I", hint_rva, 0))
    return bytes(blob), desc_size


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    path = sys.argv[1]
    dll = (sys.argv[2] if len(sys.argv) > 2 else "ArmorGlow.dll").encode()
    func = (sys.argv[3] if len(sys.argv) > 3 else "ArmorGlow").encode()

    pe = pefile.PE(path)
    if pe.FILE_HEADER.Machine != pefile.MACHINE_TYPE["IMAGE_FILE_MACHINE_I386"]:
        sys.exit("%s is not a 32-bit executable" % path)
    if not hasattr(pe, "DIRECTORY_ENTRY_IMPORT"):
        sys.exit("%s has no import table (packed or protected executable?)" % path)
    if any(e.dll.lower() == dll.lower() for e in pe.DIRECTORY_ENTRY_IMPORT):
        print("%s already imports %s" % (path, dll.decode()))
        return

    dirs = pe.OPTIONAL_HEADER.DATA_DIRECTORY
    imp = dirs[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]]
    bound = dirs[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_BOUND_IMPORT"]]
    security = dirs[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_SECURITY"]]
    old = [e.struct.__pack__() for e in pe.DIRECTORY_ENTRY_IMPORT]
    blob_size = len(build(0, old, dll, func)[0])

    sec = pe.sections[-1]
    start = sec.VirtualAddress + align(sec.Misc_VirtualSize, 16)
    if sec.Characteristics & SCN_WRITE and start + blob_size <= sec.VirtualAddress + sec.SizeOfRawData:
        blob, desc_size = build(start, old, dll, func)
        pe.set_bytes_at_rva(start, blob)
        sec.Misc_VirtualSize = start + blob_size - sec.VirtualAddress
        data = bytearray(pe.write())
        where = "end of section %s" % sec.Name.rstrip(b"\0").decode()
    else:
        # New section right after the last one: its header goes after the last section header, its raw data
        # after the last section's raw data (anything appended to the file after that is kept after it).
        opt = pe.OPTIONAL_HEADER
        header_off = sec.get_file_offset() + 40
        first_raw = min((s.PointerToRawData for s in pe.sections if s.PointerToRawData), default=opt.SizeOfHeaders)
        if header_off + 40 > min(opt.SizeOfHeaders, first_raw):
            sys.exit("no room for one more section header")
        if security.VirtualAddress:
            sys.exit("the executable is signed: remove the signature first")

        start = align(sec.VirtualAddress + max(sec.Misc_VirtualSize, sec.SizeOfRawData), opt.SectionAlignment)
        raw_off = align(sec.PointerToRawData + sec.SizeOfRawData, opt.FileAlignment)
        raw_size = align(blob_size, opt.FileAlignment)
        blob, desc_size = build(start, old, dll, func)

        pe.FILE_HEADER.NumberOfSections += 1
        opt.SizeOfImage = align(start + blob_size, opt.SectionAlignment)
        opt.SizeOfInitializedData += raw_size
        data = bytearray(pe.write())

        header = struct.pack("<8sIIIIIIHHI", NEW_SECTION, blob_size, start, raw_size, raw_off, 0, 0, 0, 0,
                             NEW_SECTION_FLAGS)
        data[header_off:header_off + 40] = header
        tail = data[raw_off:]  # overlay, if any
        data = data[:raw_off] + b"\0" * (raw_off - len(data)) + blob + b"\0" * (raw_size - blob_size) + tail
        where = "new section %s" % NEW_SECTION.decode()

    # rewrite the import directory entry in the written file (pe.write() already holds the other changes)
    imp_off = imp.get_file_offset()
    data[imp_off:imp_off + 8] = struct.pack("<2I", start, desc_size)
    if bound.VirtualAddress:  # bound imports would point at the old descriptors: drop them, the loader binds anyway
        bound_off = bound.get_file_offset()
        data[bound_off:bound_off + 8] = b"\0" * 8
    pe.close()

    shutil.copyfile(path, path + ".bak")
    with open(path, "wb") as f:
        f.write(data)
    print("%s now imports %s, import table in the %s (backup: %s.bak)" % (path, dll.decode(), where, path))


if __name__ == "__main__":
    main()
