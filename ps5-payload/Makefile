PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

BUILD_DIR := build
ELF := $(BUILD_DIR)/partylink.elf
PARTY_PROBE_ELF := $(BUILD_DIR)/party_probe.elf
OPUS_TEST_ELF := $(BUILD_DIR)/opus_selftest.elf
HTTPS_TEST_ELF := $(BUILD_DIR)/https_selftest.elf
OPUS_LIB := third_party/opus/lib/libopus.a
MBEDTLS_LIBS := third_party/mbedtls/lib/libmbedtls.a third_party/mbedtls/lib/libmbedx509.a third_party/mbedtls/lib/libmbedcrypto.a

CAVE_O    := $(BUILD_DIR)/audio_cave.o
CAVE_ELF  := $(BUILD_DIR)/audio_cave.elf
CAVE_BIN  := $(BUILD_DIR)/audio_cave.bin
CAVE_HDR  := $(BUILD_DIR)/audio_cave_bin.h

SRCS := src/main.c src/log/net_log.c src/sys/ps5_pt.c src/sys/psn_config.c src/audio/ps5_audio_remote.c src/audio/psn_voice_fx.c src/net/psn_http.c src/net/psn_srtp.c src/net/psn_webrtc.c src/net/psn_ws.c src/net/psn_share.c src/psn/psn_api.c src/web/psn_ota.c src/web/psn_web.c
OBJS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SRCS))

CFLAGS := -std=gnu11 -Wall -Wextra -Werror -O2 -Iinclude -I$(BUILD_DIR) -Ithird_party/opus/include -Ithird_party/mbedtls/include
RN_DIR := third_party/rnnoise
RN_UNITS := denoise rnn rnn_data pitch celt_lpc kiss_fft
OBJS += $(addprefix $(BUILD_DIR)/rnnoise/,$(addsuffix .o,$(RN_UNITS)))
CFLAGS += -I$(RN_DIR)
CAVE_CFLAGS := -std=gnu11 -O2 -fPIC -fno-plt -fno-stack-protector -ffreestanding -fno-jump-tables -fno-builtin -Wall -Wextra -Werror -Iinclude
LIBS   := -lSceAudioOut -lSceUserService -lkernel_web -lpthread

.PHONY: all party_probe opus_test https_test clean deploy

all: $(ELF)

$(BUILD_DIR)/rnnoise/%.o: $(RN_DIR)/%.c $(wildcard $(RN_DIR)/*.h)
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -O3 -fno-math-errno -fno-builtin-sin -fno-builtin-cos -I$(RN_DIR) -c -o $@ $<

party_probe: $(PARTY_PROBE_ELF)

opus_test: $(OPUS_TEST_ELF)

https_test: $(HTTPS_TEST_ELF)

$(CAVE_O): src/audio/audio_cave.c include/audio_cave_abi.h
	@mkdir -p $(dir $@)
	$(CC) $(CAVE_CFLAGS) -c -o $@ $<
	@if [ -n "$$(nm -u $@)" ]; then \
		echo "ERROR: audio_cave.o tiene simbolos sin resolver:"; \
		nm -u $@; \
		exit 1; \
	fi

$(CAVE_ELF): $(CAVE_O) src/audio/audio_cave.ld
	ld.lld-18 -nostdlib -static -T src/audio/audio_cave.ld -o $@ $(CAVE_O)
	@nm $@ | grep -q '^0000000000000000 T audio_cave_entry$$' || (echo "ERROR: audio_cave_entry no esta en 0x0"; nm $@; exit 1)
	@if readelf -r $@ | grep -qE "R_X86_64_"; then \
		echo "ERROR: audio_cave.elf contiene relocaciones sin resolver:"; \
		readelf -r $@; \
		exit 1; \
	fi

$(CAVE_BIN): $(CAVE_ELF)
	$(OBJCOPY) -O binary --only-section=.text $< $@

$(CAVE_HDR): $(CAVE_BIN)
	python3 -c 'import sys; data=open(sys.argv[1],"rb").read(); open(sys.argv[2],"w").write("static const unsigned char g_audio_cave_bin[] = {\n" + ",".join(f"0x{b:02x}" for b in data) + "\n};\n")' $< $@

$(BUILD_DIR)/audio/ps5_audio_remote.o: $(CAVE_HDR)

$(ELF): $(OBJS) $(OPUS_LIB) $(MBEDTLS_LIBS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $^ $(LIBS)

$(PARTY_PROBE_ELF): src/audio/party_probe.c src/log/net_log.c src/sys/ps5_pt.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $^ $(LIBS)

$(OPUS_TEST_ELF): src/audio/opus_selftest.c src/audio/psn_opus.c src/log/net_log.c $(OPUS_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $^ $(LIBS)

$(HTTPS_TEST_ELF): src/net/https_selftest.c src/net/psn_http.c src/log/net_log.c $(MBEDTLS_LIBS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $^ $(LIBS)

$(BUILD_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -rf $(BUILD_DIR)

deploy: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)
