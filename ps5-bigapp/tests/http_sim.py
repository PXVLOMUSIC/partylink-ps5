import socket,threading,subprocess,ctypes
from pathlib import Path
listener=socket.socket()
listener.bind(('127.0.0.1',0))
listener.listen()
listener.settimeout(8)
port=listener.getsockname()[1]
subprocess.run(['cc','-DPLNK_DAEMON_PORT='+str(port), '-shared','-fPIC','src/http_local.c','-o','build/net-test.so'],check=True)
lib=ctypes.CDLL('./build/net-test.so')
def respond(payload,status,extra):
    # The first connection may be a daemon availability probe with no HTTP body.
    while True:
        c=listener.accept()[0]
        c.settimeout(5)
        first=c.recv(1000)
        if first: break
        c.close()
    with c:
        data=first
        while b'\r\n\r\n' not in data:
            chunk=c.recv(1000)
            if not chunk: raise EOFError('incomplete HTTP header')
            data+=chunk
        if data.startswith(b'POST') and not data.endswith(b'{}'): c.recv(2)
        c.sendall(b'HTTP/1.1 '+status+b' mock\r\nContent-Length: '+str(len(payload)+extra).encode()+b'\r\nConnection: close\r\n\r\n')
        try:
            for i in range(0,len(payload),11): c.sendall(payload[i:i+11])
        except (BrokenPipeError,ConnectionResetError):
            assert status!=b'200' or len(payload)>524288
ok=b'{"ok":true}'
for status,payload,extra,valid in [(b'200',ok,0,True),(b'200',b'{"ok":false}',0,False),(b'429',ok,0,False),(b'500',ok,0,False),(b'200',ok,2,False),(b'200',b'{"ok":tru',0,False),(b'200',b'X'*500,0,False)]:
    th=threading.Thread(target=respond,args=(payload,status,extra));th.start()
    out=ctypes.create_string_buffer(128)
    rc=lib.plnk_http_post(b'/api/psn/messages/send',b'{}',out,len(out))
    th.join()
    assert (rc==0)==valid,(status,payload,rc)
for extra in [0,5]:
    binary=bytes(range(256))*100
    th=threading.Thread(target=respond,args=(binary,b'200',extra));th.start()
    out=ctypes.create_string_buffer(len(binary));n=ctypes.c_size_t()
    rc=lib.plnk_http_get_bin(b'/test',out,len(out),ctypes.byref(n))
    th.join()
    assert (rc==0 and n.value==len(binary) and out.raw==binary) if not extra else rc!=0

import time
lib.plnk_media_step.argtypes=[ctypes.c_char_p,ctypes.c_size_t,ctypes.POINTER(ctypes.c_void_p),ctypes.POINTER(ctypes.c_size_t)]
heap=ctypes.CDLL(None)
heap.free.argtypes=[ctypes.c_void_p]
def step():
    ptr=ctypes.c_void_p()
    n=ctypes.c_size_t()
    rc=lib.plnk_media_step(b'/api/psn/media?groupId=test&resourceId=1',524288,ctypes.byref(ptr),ctypes.byref(n))
    if rc!=1:
        assert not ptr.value and not n.value
        return rc,None
    data=ctypes.string_at(ptr,n.value);heap.free(ptr)
    return rc,data
for status,extra,size in [(b'200',0,100),(b'200',4,100),(b'404',0,100),(b'200',0,2048),(b'200',0,2049)]:
    binary=bytes(range(256))*size
    th=threading.Thread(target=respond,args=(binary,status,extra),daemon=True);th.start()
    for _ in range(5000):
        rc,data=step()
        if rc: break
        time.sleep(.001)
    th.join(1)
    if status==b'200' and not extra and len(binary)<=524288: assert rc==1 and data==binary
    else: assert rc<0
assert step()[0]==0
with listener.accept()[0] as delayed:
    for _ in range(5):assert step()[0]==0
    lib.plnk_cancel_media()
listener.close()
print('Media: binary, incomplete, refused, max length, oversize and cancelled OK')

print('HTTP: 9/9 OK')
