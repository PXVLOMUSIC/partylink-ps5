set -eu
gcc -DPLNK_EMBEDDED -Ibuild/standalone/include -std=gnu11 -O1 -g -fsanitize=address,undefined -no-pie tests/local_audio.c src/local_audio.c -pthread -lm -o build/local-audio-test
timeout 8 build/local-audio-test
