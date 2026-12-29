set -e
flags="-Wno-format-truncation -Iinclude -O1 -g -ffunction-sections -fdata-sections -fsanitize=address,undefined -no-pie"
gcc $flags -DPSN_HTTP_NO_TLS -Dpsn_http_request=disabled_request -c src/net/psn_http.c -o build/mock_http.o
gcc $flags -Wl,--gc-sections tests/test_media_local.c build/mock_http.o -lpthread -o build/media_local
build/media_local
