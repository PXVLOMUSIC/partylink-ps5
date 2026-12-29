"""Static launch checks for the PartyLink PS5 application ELF."""
import struct,sys,collections
from pathlib import Path
def check(path):
    buf=Path(path).read_bytes()
    def read(fmt,offset): return struct.unpack_from('<'+fmt,buf,offset)
    assert buf[:9]==b'\x7fELF\x02\x01\x01\x09\x02' and read('HH',16)==(0xfe10,62)
    entry,off=read('QQ',24)
    stride,count=read('HH',54)
    assert (stride,count)==(56,14)
    segments=[read('II6Q',off+i*stride) for i in range(count)]
    loads=[s for s in segments if s[0]==1]
    assert [s[1] for s in loads]==[1,4,6,6,0]
    assert loads[0][3]<=entry<loads[0][3]+loads[0][5]
    last=0
    for _,flags,o,v,_,fs,ms,align in loads:
        assert o+fs<=len(buf) and v>=last and ms>=fs and (o-v)%align==0
        last=v+ms
    relro=next(s for s in segments if s[0]==0x6474e552)
    assert relro[3]+relro[6]==loads[3][3], "gap between RELRO and writable data"
    assert relro[2]+relro[6]==loads[3][2], "file gap after RELRO"
    def ptr(va,size):
        for _,flags,o,v,_,fs,ms,align in loads:
            if v<=va and va+size<=v+fs: return o+va-v
        raise ValueError(f'not mapped: {va:x}')
    dyn=next(s for s in segments if s[0]==2)
    entries=[read('QQ',i) for i in range(dyn[2],dyn[2]+dyn[5],16)]
    tags=dict(entries)
    strings=ptr(tags[5],tags[10])
    def name(index):
        assert index<tags[10]
        return buf[strings+index:buf.index(b'\0',strings+index,strings+tags[10])].decode()
    deps=[name(i) for t,i in entries if t==1]
    syms=tags[0x6100003f]//24
    tbl=ptr(tags[6],syms*24)
    external=set()
    for i in range(1,syms):
        symbol=name(read('I',tbl+24*i)[0])
        assert symbol.count('#')==2
        if not symbol.endswith('#A#B'): external.add(symbol)
    start=ptr(tags[7],tags[8])
    kinds=collections.Counter()
    for i in range(start,start+tags[8],24):
        dst,info,a=read('QQq',i)
        sym,kind=divmod(info,2**32)
        assert any(p[1]==6 and p[3]<=dst and dst+8<=p[3]+p[6] for p in loads),hex(dst)
        assert (kind==8 and sym==0) or (kind==6 and 0<sym<syms)
        if kind==8: assert any(p[3]<=a<=p[3]+p[6] for p in loads),hex(a)
        kinds[kind]+=1
    assert kinds[8]==tags[0x6ffffff9]
    print(path,len(buf),'bytes',syms-1,'imports',kinds[8],'relative relocations',deps,flush=True)
    proc=next(s for s in segments if s[0]==0x61000001)
    assert ptr(proc[3],proc[5])==proc[2]
    return deps, external, buf[proc[2]:proc[2]+proc[5]]
def import_modules(path, dependencies):
    from check_runtime_exports import parse_imports
    # The writer assigns import module/library IDs in NEEDED order. Adding
    # one module renumbers later IDs without changing their actual providers.
    suffixes = {f"#{chr(65+i)}#{chr(66+i)}": dep for i, dep in enumerate(dependencies)}
    result = set()
    for entry in parse_imports(path):
        nid, ids = entry.split("#", 1)
        assert "#"+ids in suffixes, (entry, dependencies)
        result.add((suffixes["#"+ids], nid))
    return result

same_imports = "--same-imports" in sys.argv
social = "--social" in sys.argv
mobile = "--mobile-net" in sys.argv
audio = "--audio-out" in sys.argv
audio_in = "--audio-in" in sys.argv
paths = [arg for arg in sys.argv[1:] if not arg.startswith("--")]
ref,_,params = check(paths[0])
reference_imports = import_modules(paths[0], ref)
allowed = set(reference_imports)
libc = "libSceLibcInternal.prx"
for file, module, enabled in (
    ("social-kernel.txt", "libkernel.prx", social),
    ("mobile-net-imports.txt", "libSceNet.prx", mobile),
    ("audio-out-imports.txt", "libSceAudioOut.prx", audio),
    ("audio-in-imports.txt", "libSceAudioIn.prx", audio_in),
    ("visibility-imports.txt", "libSceSystemService.prx", audio_in),
):
    if enabled:
        for line in Path(__file__).with_name(file).read_text().splitlines():
            if line and not line.startswith("#"):
                plain, symbol = line.split()
                allowed.add((module, symbol.split("#",1)[0]))
added = ({"libSceNet.prx"} if mobile else set()) | ({"libSceAudioOut.prx"} if audio else set())
if audio_in:
    added.add("libSceAudioIn.prx")
expected_deps = set(ref) | added
for path in paths[1:]:
    actual,_,process = check(path)
    if params != process:
        raise SystemExit("Process parameters differ from reference")
    if set(actual) != expected_deps or len(actual) != len(expected_deps):
        raise SystemExit("Dependency change: "+str(set(actual)^expected_deps))
    imports = import_modules(path, actual)
    unexpected = {item for item in imports - allowed if item[0] != libc}
    if unexpected:
        raise SystemExit("New non-libc imports: "+str(sorted(unexpected)))
    for module in added:
        if {item for item in imports if item[0] == module} != {item for item in allowed if item[0] == module}:
            raise SystemExit("Unexpected module API: "+module)
    if same_imports:
        if imports != reference_imports:
            raise SystemExit("Import differences from launch reference: "+str(sorted(imports^reference_imports)))
        print("All startup imports match the reference", flush=True)
