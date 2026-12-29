#!/usr/bin/env bash
# Create a local CA and a short-lived identity for the PS5's private LAN IP.
set -eu
if [[ $# != 2 ]]; then
    echo "Usage: bash tools/prepare-pair-certificate.sh PS5_LAN_IP NEW_DIRECTORY" >&2
    exit 2
fi
ps5_ip=$(python3 - "$1" <<'PY'
import ipaddress
import sys
address=ipaddress.IPv4Address(sys.argv[1])
networks=[ipaddress.IPv4Network(cidr) for cidr in ("10.0.0.0/8","172.16.0.0/12","192.168.0.0/16")]
if not any(address in net for net in networks):
    raise SystemExit("Expected the console's private LAN IPv4 address")
print(address)
PY
)
umask 077
mkdir -- "$2"
cd -- "$2"
mkdir -- private-ca console public
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:prime256v1 -out private-ca/ca-key.pem
openssl req -new -x509 -sha256 -days 365 -key private-ca/ca-key.pem \
    -subj "/CN=PartyLink Local Pairing CA" -out public/PartyLink-CA.pem \
    -addext "basicConstraints=critical,CA:TRUE,pathlen:0" \
    -addext "keyUsage=critical,keyCertSign,cRLSign"
openssl x509 -in public/PartyLink-CA.pem -outform DER -out public/PartyLink-CA.cer
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:prime256v1 -out console/pair-key.pem
openssl req -new -sha256 -key console/pair-key.pem -subj "/CN=PartyLink PS5" -out private-ca/pair.csr
printf 'subjectAltName=IP:%s\nbasicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\n' "$ps5_ip" >private-ca/pair.extensions
openssl x509 -req -sha256 -days 90 -in private-ca/pair.csr \
    -CA public/PartyLink-CA.pem -CAkey private-ca/ca-key.pem -CAcreateserial \
    -extfile private-ca/pair.extensions -out console/pair-cert.pem
chmod 600 console/pair-key.pem private-ca/ca-key.pem
openssl verify -CAfile public/PartyLink-CA.pem -purpose sslserver -verify_ip "$ps5_ip" console/pair-cert.pem
openssl x509 -in public/PartyLink-CA.pem -noout -fingerprint -sha256
