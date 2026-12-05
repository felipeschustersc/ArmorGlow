"""Adds ArmorGlow.dll to the import table of l2.exe, so the game loads the DLL at start.

The import directory is rebuilt (existing entries copied as they are, the new one appended) in the
unused space at the end of the last section, the same way nosleep.dll was added to the patched l2.exe.
The original IATs keep their addresses. Running it again on a patched file does nothing.

Usage: py -3 tools/add_import.py <path to l2.exe> [dll name] [function name]
Needs: pip install pefile
"""
import shutil
import struct
import sys

import pefile


def align(value, to):
    return (value + to - 1) // to * to


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    path = sys.argv[1]
    dll = (sys.argv[2] if len(sys.argv) > 2 else "ArmorGlow.dll").encode()
    func = (sys.argv[3] if len(sys.argv) > 3 else "ArmorGlow").encode()

    pe = pefile.PE(path)
    if any(e.dll.lower() == dll.lower() for e in pe.DIRECTORY_ENTRY_IMPORT):
        print("%s already imports %s" % (path, dll.decode()))
        return

    imp = pe.OPTIONAL_HEADER.DATA_DIRECTORY[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]]
    bound = pe.OPTIONAL_HEADER.DATA_DIRECTORY[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_BOUND_IMPORT"]]
    if bound.VirtualAddress:
        sys.exit("bound imports are not supported")

    old = [e.struct.__pack__() for e in pe.DIRECTORY_ENTRY_IMPORT]
    sec = pe.sections[-1]
    if not sec.Characteristics & 0x80000000:
        sys.exit("last section is not writable (the new IAT must be)")

    # layout: descriptors (old + new + terminator), dll name, hint/name, ILT, IAT
    start = sec.VirtualAddress + align(sec.Misc_VirtualSize, 16)
    desc_size = (len(old) + 2) * 20
    name_rva = start + desc_size
    hint_rva = align(name_rva + len(dll) + 1, 2)
    ilt_rva = align(hint_rva + 2 + len(func) + 1, 4)
    iat_rva = ilt_rva + 8
    end = iat_rva + 8
    if end > sec.VirtualAddress + sec.SizeOfRawData:
        sys.exit("not enough free space at the end of section %s" % sec.Name.rstrip(b"\0").decode())

    blob = bytearray(end - start)
    put = lambda rva, data: blob.__setitem__(slice(rva - start, rva - start + len(data)), data)
    for i, d in enumerate(old):
        put(start + i * 20, d)
    put(start + len(old) * 20, struct.pack("<5I", ilt_rva, 0, 0, name_rva, iat_rva))
    put(name_rva, dll + b"\0")
    put(hint_rva, b"\0\0" + func + b"\0")
    put(ilt_rva, struct.pack("<2I", hint_rva, 0))
    put(iat_rva, struct.pack("<2I", hint_rva, 0))

    pe.set_bytes_at_rva(start, bytes(blob))
    sec.Misc_VirtualSize = end - sec.VirtualAddress
    imp.VirtualAddress = start
    imp.Size = desc_size

    shutil.copyfile(path, path + ".bak")
    data = pe.write()
    pe.close()
    with open(path, "wb") as f:
        f.write(data)
    print("%s now imports %s (backup: %s.bak)" % (path, dll.decode(), path))


if __name__ == "__main__":
    main()
