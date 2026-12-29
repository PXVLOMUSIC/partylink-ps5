#!/usr/bin/env python3
"""Envía un payload .elf a elfldr en la PS5 (puerto 9021 por defecto) y muestra stdout."""

import argparse
import os
import socket
import sys


def main() -> int:
    default_elf = os.path.join(
        os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
        "ps5-payload",
        "build",
        "partylink.elf",
    )

    parser = argparse.ArgumentParser(
        description="Despliega un binario .elf hacia elfldr en la PS5."
    )
    parser.add_argument("ip", help="Dirección IP local de la PS5")
    parser.add_argument("port", nargs="?", type=int, default=9021, help="Puerto de elfldr (9021)")
    parser.add_argument("elf", nargs="?", default=default_elf, help="Ruta al archivo .elf")
    parser.add_argument("--timeout", type=float, default=15.0, help="Timeout de red en segundos")
    parser.add_argument("--detach", action="store_true", help="Enviar el payload y salir sin esperar a que cierre stdout")
    args = parser.parse_args()

    if not os.path.isfile(args.elf):
        print(f"[ERROR] No existe el archivo .elf: {args.elf}", file=sys.stderr)
        return 2

    with open(args.elf, "rb") as f:
        payload = f.read()

    if not payload:
        print(f"[ERROR] El archivo .elf está vacío: {args.elf}", file=sys.stderr)
        return 2

    print(f"[send_elf] Conectando a {args.ip}:{args.port} ({len(payload)} bytes)...")
    try:
        with socket.create_connection((args.ip, args.port), timeout=args.timeout) as sock:
            sock.settimeout(args.timeout)
            sock.sendall(payload)
            sock.shutdown(socket.SHUT_WR)
            if args.detach:
                print("[send_elf] Payload enviado en modo --detach.")
                return 0
            print("[send_elf] Payload enviado. Esperando salida de elfldr:")

            while True:
                try:
                    chunk = sock.recv(4096)
                except socket.timeout:
                    print("\n[send_elf] Timeout esperando más salida de elfldr.", file=sys.stderr)
                    break
                if not chunk:
                    break
                sys.stdout.write(chunk.decode("utf-8", errors="replace"))
                sys.stdout.flush()
    except ConnectionRefusedError:
        print(
            f"[ERROR] Conexión rechazada en {args.ip}:{args.port}. "
            "Comprueba que elfldr esté activo en la PS5.",
            file=sys.stderr,
        )
        return 1
    except TimeoutError:
        print(
            f"[ERROR] Tiempo agotado conectando con {args.ip}:{args.port}. "
            "Comprueba la IP de la PS5 y que esté en la misma red local.",
            file=sys.stderr,
        )
        return 1
    except OSError as exc:
        print(f"[ERROR] Error de red: {exc}", file=sys.stderr)
        return 1

    print("\n[send_elf] Conexión cerrada limpiamente.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
