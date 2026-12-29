set -eu
service_root=${PARTYLINK_SERVICE_ROOT:-../ps5-payload}
d=$(mktemp -d)
trap 'rm -f -- "$d/partylink/config.json" "$d/partylink/favorites.json" "$d/PartyLink.log" "$d/PartyLink-voz.txt" "$d/PartyLink-voz.tmp" "$d/PartyLink.restore"; if [ -d "$d/partylink" ]; then rmdir "$d/partylink"; fi; rmdir "$d"' EXIT
gcc -O1 -g -ffunction-sections -fdata-sections -Wl,--gc-sections -fsanitize=address,undefined -no-pie -DPLNK_EMBEDDED -DPLNK_IMPORT_DIR=PLNK_STORE -DPLNK_STORE="\"$d\"" -I"$service_root/include" tests/recovery.c src/recovery.c "$service_root/src/psn/psn_api.c" "$service_root/src/sys/psn_config.c" -pthread -o build/recovery-test
build/recovery-test
