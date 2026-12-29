#!/bin/sh
# Script de comprobación e instalación autónoma para PartyLink en PS5.
# Guarda este directorio en /data/partylink/ y ejecútalo solo cuando :8095 NO esté activo.
PS5_IP="${1:-192.168.1.100}"
ELF="${2:-ps5-payload/build/partylink.elf}"

if python3 -c "import socket,sys; s=socket.socket(); s.settimeout(1.5); sys.exit(0 if s.connect_ex(('${PS5_IP}',8095))==0 else 1)"; then
  echo "OK: PartyLink ya está escuchando en ${PS5_IP}:8095 (no se duplica)."
  exit 0
fi

echo "Cargando ${ELF} en ${PS5_IP}:9021..."
socat -t 5 - TCP:"${PS5_IP}":9021 < "${ELF}"
