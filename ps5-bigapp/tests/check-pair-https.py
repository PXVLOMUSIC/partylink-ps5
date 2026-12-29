"""Exercise the mobile TLS form using an isolated test CA and a fake account."""
from pathlib import Path
import contextlib
import http.client
import re
import socket
import ssl
import subprocess
import tempfile
from urllib.parse import urlsplit

binary = str(Path("build/test-mobile").resolve())

with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
    probe.connect(("1.1.1.1", 443))
    ip = probe.getsockname()[0]

def openssl(*args, cwd):
    subprocess.run(["openssl", *args], cwd=cwd, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL, check=True)

with tempfile.TemporaryDirectory(prefix="partylink-pair-test-") as work:
    root = Path(work)
    openssl("req", "-new", "-x509", "-nodes", "-newkey", "rsa:2048",
            "-subj", "/CN=PartyLink Test CA", "-keyout", "ca.key", "-out", "ca.pem",
            "-days", "1", "-addext", "basicConstraints=critical,CA:TRUE", cwd=work)
    openssl("req", "-new", "-nodes", "-newkey", "rsa:2048",
            "-subj", "/CN=PartyLink Test", "-keyout", "pair-key.pem", "-out", "pair.csr", cwd=work)
    (root / "pair-key.pem").chmod(0o600)
    (root / "extensions").write_text(f"subjectAltName=IP:{ip}\nextendedKeyUsage=serverAuth\n")
    openssl("x509", "-req", "-in", "pair.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
            "-CAcreateserial", "-out", "pair-cert.pem", "-days", "1",
            "-extfile", "extensions", cwd=work)
    trust = ssl.create_default_context(cafile=str(root / "ca.pem"))

    with subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          text=True, cwd=work) as server:
        try:
            port_str, base, qr = server.stdout.readline().strip().split(" ")
            port = int(port_str)
            assert port == 8095
            assert base == f"https://{ip}:{port}/cuenta"
            parsed = urlsplit(qr)
            assert re.fullmatch(r"/cuenta/[0-9a-f]{32}", parsed.path)
            origin = f"https://{ip}:{port}"

            def request(method, path, body=None, hdrs=None, trust_context=trust):
                c = http.client.HTTPSConnection(ip, port, context=trust_context, timeout=4)
                try:
                    c.request(method, path, body=body, headers=hdrs or {})
                    reply = c.getresponse()
                    assert reply.getheader("Cache-Control") == "no-store"
                    return reply.status, reply.read().decode()
                finally:
                    c.close()

            assert request("GET", "/health") == (200, "PartyLink listo\n")
            assert request("GET", "/cuenta")[0] == 404
            assert request("GET", parsed.path)[0] == 200
            assert "navigator.clipboard" in request("GET", "/pair.js")[1]

            with contextlib.closing(socket.create_connection((ip, port), timeout=3)) as plain:
                plain.sendall(b"POST /cuenta HTTP/1.1\r\nHost: local\r\n\r\n")
                try:
                    unencrypted = plain.recv(512)
                except ConnectionResetError:
                    unencrypted = b""
                assert not unencrypted.startswith(b"HTTP/")

            try:
                request("GET", parsed.path, trust_context=ssl.create_default_context())
                raise AssertionError("Unexpected trust without the test CA")
            except ssl.SSLCertVerificationError:
                pass

            good = b"npsso=TestFixtureCode1234"
            headers = {"Content-Type": "application/x-www-form-urlencoded", "Origin": origin}
            outsider = {**headers, "Origin": "https://example.invalid"}
            assert request("POST", parsed.path, good, outsider)[0] == 403
            assert request("POST", parsed.path, good, {**headers, "Origin":"null"})[0] == 403
            assert request("POST", "/cuenta/"+32*"0", good, headers)[0] == 410
            assert request("POST", parsed.path, b"npsso=Invalid%0d%0aCode123456", headers)[0] == 400
            referer = {"Content-Type": headers["Content-Type"], "Referer": origin+parsed.path}
            assert request("POST", parsed.path, good, referer)[0] == 200
            assert request("POST", parsed.path, good, headers)[0] == 410

            server.stdin.write("y")
            server.stdin.flush()
            assert server.stdout.readline().strip() == "updated"
            assert "Cuenta vinculada" in request("GET", "/cuenta")[1]
        finally:
            server.stdin.close()
            server.wait(timeout=5)
        assert server.returncode == 0
print("PASS HTTPS, certificado verificado, origen, formato de código y QR de un solo uso")
