"""Offline smoke test for our locally built eboot and matching LLVM symbol order.
No PS5 system code. Linux provides C functions, display and controller mocks.
"""
import ctypes as c, mmap, os, struct, subprocess
from pathlib import Path
from check_runtime_exports import parse_imports
assert os.environ.get("NO_SERVICE")
app = Path('build/eboot.elf')
data = app.read_bytes()
def read(fmt, off):
    return struct.unpack_from('<'+fmt, data, off)
entry, phoff = read("QQ",24)
stride,count = read("HH",54)
ph = [read('II6Q',phoff+i*stride) for i in range(count)]
loads = [s for s in ph if s[0]==1 and s[1]]
dyn = next(s for s in ph if s[0]==2)
tags = dict(read("QQ",i) for i in range(dyn[2],dyn[2]+dyn[5],16))
def filepos(v,n):
    return next(s[2]+v-s[3] for s in ph if s[0]==1 and s[3]<=v and v+n<=s[3]+s[5])
symbols = subprocess.check_output(['readelf','--dyn-syms','-W','build/llvm-pie.elf'],text=True)
names = [line.split()[-1] for line in symbols.splitlines() if ' GLOBAL ' in line and ' UND ' in line]
assert len(names)==len(parse_imports(app))
host = c.CDLL('./build/entry-host.so')
aliases = {'_init_env':'host_env','atexit':'host_atexit','open':'__wrap_open',
           'mkdir':'host_mkdir','rename':'host_rename','recv':'host_recv','read':'host_read','socket':'host_socket','gettimeofday':'__wrap_gettimeofday'}
aliases.update({"stat":"host_stat","fopen":"host_fopen","setsockopt":"host_setsockopt","socketpair":"host_socketpair","sysctl":"host_sysctl","__inet_pton":"inet_pton","__inet_ntop":"inet_ntop","__udivti3":"host_udiv"})
if os.getenv("MOBILE_LAN"):
    aliases.update({n:"host_"+n for n in ("bind","connect","getsockname")})
for n in names:
    if n.startswith("pthread_") and n not in ("pthread_join","pthread_detach"): aliases[n]="host_"+n
size = max(s[3]+s[6] for s in loads)
mem = mmap.mmap(-1,size,flags=mmap.MAP_PRIVATE|mmap.MAP_ANONYMOUS,prot=3)
base = c.addressof(c.c_char.from_buffer(mem))
for _,flags,off,v,_,length,_,_ in loads:
    mem[v:v+length] = data[off:off+length]
start=filepos(tags[7],tags[8])
for i in range(start,start+tags[8],24):
    dst,info,a=read('QQq',i)
    sym,kind=divmod(info,2**32)
    assert any(s[1]==6 and s[3]<=dst<=s[3]+s[6]-8 for s in loads)
    if kind==8:
        value=base+a
    else:
        assert kind==6 and 0<sym<=len(names)
        name=names[sym-1]
        value=c.cast(getattr(host,aliases.get(name,name)),c.c_void_p).value
    struct.pack_into('<Q',mem,dst,value)
libc=c.CDLL(None)
for seg,prot in zip(loads,[5,1,1,3],strict=True):
    assert libc.mprotect(c.c_void_p(base+seg[3]),seg[6],prot)==0
args=(c.c_uint64*4)(1,c.cast(c.c_char_p(b'PartyLink'),c.c_void_p).value,0,0)
print("Local ELF entry, offline, simulated system calls", flush=True)
c.CFUNCTYPE(None,c.c_void_p,c.c_void_p)(base+entry)(args,None)
raise RuntimeError('Unexpected return from entry')
