"""Fail when the eboot imports a libc NID absent from the runtime shim manifest."""
import struct
import sys
from pathlib import Path


def parse_imports(path):
    buf = Path(path).read_bytes()
    if buf[:4] != b"\x7fELF" or buf[4] != 2 or buf[5] != 1:
        raise SystemExit(f"{path}: not a 64-bit little-endian ELF")

    def read(fmt, offset):
        return struct.unpack_from("<" + fmt, buf, offset)

    phoff = read("Q", 0x20)[0]
    phentsize, phnum = read("HH", 0x36)
    segments = [read("IIQQQQQQ", phoff + i * phentsize) for i in range(phnum)]
    loads = [s for s in segments if s[0] == 1]

    def ptr(va, size=1):
        for _, _, offset, vaddr, _, filesz, _, _ in loads:
            if vaddr <= va and va + size <= vaddr + filesz:
                return offset + va - vaddr
        raise ValueError(f"not mapped: {va:#x}")

    dynamic = next(s for s in segments if s[0] == 2)
    tags = {}
    for i in range(dynamic[2], dynamic[2] + dynamic[5], 16):
        tag, value = read("QQ", i)
        if tag == 0:
            break
        tags.setdefault(tag, value)
    strtab = ptr(tags[5])
    strsz = tags[10]
    symtab = ptr(tags[6])
    syment = tags.get(11, 24)
    nchain = read("I", ptr(tags[4]) + 4)[0]

    def name(index):
        if index >= strsz:
            raise ValueError("string index out of range")
        end = buf.index(b"\0", strtab + index, strtab + strsz)
        return buf[strtab + index:end].decode("ascii")

    imports = []
    for i in range(1, nchain):
        sym = name(read("I", symtab + i * syment)[0])
        if "#" in sym:
            imports.append(sym)
    return imports


def read_surface(path):
    nids = set()
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        nids.add(line.split("|", 1)[0])
    return nids


def main(argv):
    if len(argv) not in (3,4):
        print("usage: check_runtime_exports.py <eboot.elf> <api-surface.txt> [reference-libc.prx]", file=sys.stderr)
        return 2
    imports = parse_imports(argv[1])
    surface = read_surface(argv[2])
    # #A#B is the first NEEDED module (libSceLibcInternal.prx), resolved by
    # sce_module/libc.prx. Every such NID must exist in the shipped surface.
    libc_imports = [n for n in imports if n.endswith("#A#B")]
    if not libc_imports:
        raise SystemExit("Unexpected libc module ordering")
    if len(argv)==4:
        # The reference library exports its definitions under #D#A.
        symbols = {name.split("#",1)[0] for name in parse_imports(argv[3]) if name.endswith("#D#A")}
        if not symbols:
            raise SystemExit("Reference libc has no readable export table")
        surface.intersection_update(symbols)
        print(f"Checked reference runtime ({len(symbols)} exports)")
    missing = [n.split("#", 1)[0] for n in libc_imports if n.split("#", 1)[0] not in surface]
    if missing:
        print(
            f"{argv[1]}: libc imports missing from runtime surface: {', '.join(missing)}",
            file=sys.stderr,
        )
        return 1
    print(f"{argv[1]}: {len(libc_imports)} libc imports resolved by {Path(argv[2]).name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
