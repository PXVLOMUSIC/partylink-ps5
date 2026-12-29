#!/usr/bin/env python3
"""Receptor de logs UDP en tiempo real para depurar payloads de PS5."""

import argparse
import datetime
import socket
import sys


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Escucha datagramas UDP de log enviados por el payload de PS5."
    )
    parser.add_argument("port", nargs="?", type=int, default=9099, help="Puerto UDP (9099)")
    args = parser.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)

    try:
        sock.bind(("0.0.0.0", args.port))
    except OSError as exc:
        print(f"[ERROR] No se pudo escuchar en UDP :{args.port}: {exc}", file=sys.stderr)
        return 1

    print(f"[log_listener] Escuchando logs UDP en 0.0.0.0:{args.port} (Ctrl+C para salir)...")
    sys.stdout.flush()

    try:
        while True:
            data, addr = sock.recvfrom(4096)
            ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
            msg = data.decode("utf-8", errors="replace").rstrip("\r\n")
            print(f"[{ts}] {addr[0]}:{addr[1]} | {msg}")
            sys.stdout.flush()
    except KeyboardInterrupt:
        print("\n[log_listener] Detenido por el usuario.")
    finally:
        sock.close()

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
