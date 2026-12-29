set -eu
gcc -O2 -shared -fPIC tests/entry_host.c tests/entry_service.c tests/target_stdio.c -pthread -DENTRY_EMBEDDED -Wl,--no-as-needed -lm -o build/entry-host.so
NO_SERVICE=1 timeout 15 python3 tests/check_entry.py
NO_SERVICE=1 NO_ART=1 NO_CACHE=1 timeout 15 python3 tests/check_entry.py
NO_SERVICE=1 SHORT_FONT=1 timeout 15 python3 tests/check_entry.py
NO_SERVICE=1 RETRY_PRIVATE=1 PRIVATE_STORAGE=1 timeout 15 python3 tests/check_entry.py
NO_SERVICE=1 RESTORE=1 timeout 15 python3 tests/check_entry.py
NO_SERVICE=1 MOBILE_LAN=1 timeout 15 python3 tests/check_entry.py
NO_SERVICE=1 MOBILE_LAN=1 MOBILE_NO_API=1 timeout 15 python3 tests/check_entry.py
