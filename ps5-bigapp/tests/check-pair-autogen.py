"""Prove the app creates a usable trust chain on-device and keeps it across launches."""
import http.client
import os
from pathlib import Path
import re
import socket
import ssl
import subprocess
import tempfile

binary = str(Path("build/test-mobile").resolve())
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
    probe.connect(("1.1.1.1",443))
    ip=probe.getsockname()[0]

def check(work, previous):
    with subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          text=True,cwd=work,env={**os.environ,"PLNK_TEST_AUTOGEN":"1"}) as server:
        try:
            port,_,qr=server.stdout.readline().strip().split(" ")
            assert qr.startswith(f"https://{ip}:{port}/cuenta/")
            buf=subprocess.run(["openssl","s_client","-connect",f"{ip}:{port}","-showcerts"],
                input=b"", stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,timeout=4).stdout
            blocks=re.findall(rb"-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----",buf,re.S)
            assert len(blocks)==2
            ca=blocks[1]+b"\n"
            if previous is not None:assert ca==previous
            root=Path(work)/"ca.pem"
            root.write_bytes(ca)
            conn=http.client.HTTPSConnection(ip,int(port),timeout=4,
                context=ssl.create_default_context(cafile=str(root)))
            conn.request("GET","/health")
            response=conn.getresponse()
            assert response.status==200 and response.read()==b"PartyLink listo\n"
            conn.close()
            assert (Path(work)/"pair-local.pem").stat().st_mode & 0o777 == 0o600
            return ca
        finally:
            server.stdin.close()
            server.wait(timeout=5)
        assert server.returncode==0
with tempfile.TemporaryDirectory(prefix="partylink-local-ca-") as work:
    ca=check(work,None)
    check(work,ca)
print("PASS local CA, verified HTTPS, private file permissions and retained identity after restart")
