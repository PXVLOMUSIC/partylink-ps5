"""Exercise the actual mobile listener with no PSN or daemon."""
import contextlib
import errno
import http.client
import re
import socket
import subprocess

with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
    probe.connect(("1.1.1.1", 443))
    ip = probe.getsockname()[0]

def check(blocked, expected):
    with contextlib.ExitStack() as stack:
        for port in blocked:
            peer = stack.enter_context(socket.socket())
            peer.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            peer.bind((ip, port))
            peer.listen()
        with subprocess.Popen(
            ["build/test-mobile"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True
        ) as process:
            try:
                status, _, url = process.stdout.readline().strip().partition(" ")
                assert int(status) == expected, (status, url)
                if expected < 0:
                    assert not url
                    return
                assert url == f"http://{ip}:{expected}/cuenta", url
                assert re.fullmatch(r"http://[\d.]+:\d+/cuenta", url)
                def request(method, path, body=None):
                    conn = http.client.HTTPConnection(ip, expected, timeout=3)
                    try:
                        conn.request(method, path, body=body)
                        reply = conn.getresponse()
                        assert reply.getheader("Cache-Control") == "no-store"
                        return reply.status, reply.read().decode()
                    finally:
                        conn.close()
                assert request("GET", "/health") == (200, "PartyLink listo\n")
                status, html = request("GET", "/cuenta")
                assert status == 200 and "/api/v1/ssocookie" in html and "<form" not in html
                for path in ("/api/psn/status", "/api/psn/login", "/api/stop", "/config.json"):
                    assert request("GET", path)[0] == 404
                # A plaintext body is never used. A peer can discard it by
                # closing, which may reset the TCP connection before the 404.
                try:
                    assert request("POST", "/cuenta", b"sample-only")[0] == 404
                except (ConnectionResetError, http.client.IncompleteRead):
                    pass
                process.stdin.write("y")
                process.stdin.flush()
                assert process.stdout.readline().strip() == "updated"
                assert "Cuenta vinculada" in request("GET", "/cuenta")[1]
                process.stdin.write("n")
                process.stdin.flush()
                assert process.stdout.readline().strip() == "updated"
                assert "NPSSO" in request("GET", "/cuenta")[1]
            finally:
                process.stdin.close()
                process.wait(timeout=3)
            assert process.returncode == 0

check([], 8095)
check([8095], 8096)
check([8095, 8096], -errno.EADDRINUSE)
print("PASS panel LAN, alternancia de puertos, estado de sesión y rutas privadas")
