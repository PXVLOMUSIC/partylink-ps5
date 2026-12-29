import os
import socket
import sys
import time
import urllib.request

PS5_IP = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("PS5_IP", "192.168.1.100")
ELF_PATH = sys.argv[2] if len(sys.argv) > 2 else "ps5-payload/build/partylink.elf"


def port_open(port: int) -> bool:
    try:
        s = socket.create_connection((PS5_IP, port), timeout=1.0)
        s.close()
        return True
    except OSError:
        return False


if port_open(8095):
    print("Deteniendo demonio anterior...")
    try:
        req = urllib.request.Request(f"http://{PS5_IP}:8095/api/stop", data=b"{}", method="POST")
        urllib.request.urlopen(req, timeout=3).read()
    except Exception:
        pass
    try:
        us = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        us.sendto(b"STOP", (PS5_IP, 9098))
        us.close()
    except Exception:
        pass

    for _ in range(30):
        if not port_open(8095):
            break
        time.sleep(0.5)

    if port_open(8095):
        print("ERROR: El demonio anterior sigue activo en :8095. Abortando despliegue.")
        sys.exit(1)

    print("Demonio anterior desenganchado; esperando 1.5s de seguridad...")
    time.sleep(1.5)

with open(ELF_PATH, "rb") as f:
    elf = f.read()

c = socket.create_connection((PS5_IP, 9021), timeout=5)
c.sendall(elf)
c.close()
print(f"ELF enviado ({len(elf)} bytes). Esperando arranque de :8095...")

for _ in range(20):
    if port_open(8095):
        break
    time.sleep(0.5)

if not port_open(8095):
    print("AVISO: :8095 aun no responde tras 10s.")
    sys.exit(1)

time.sleep(1.0)
print("STATUS:", urllib.request.urlopen(f"http://{PS5_IP}:8095/api/psn/status", timeout=5).read().decode())
