#ifndef PSN_OTA_H
#define PSN_OTA_H

#include <stddef.h>
#include <stdint.h>

const char *psn_ota_root_from_link(const char *data, size_t len);
const char *psn_ota_active_root(void);

#define PSN_OTA_NOTES_CAP 16384u
#define PSN_OTA_URL_CAP   768u

typedef struct {
    char tag[64];
    char html_url[256];
    char notes[PSN_OTA_NOTES_CAP];
    char eboot_url[PSN_OTA_URL_CAP];
    char elf_url[PSN_OTA_URL_CAP];
    char sums_url[PSN_OTA_URL_CAP];
    char eboot_api_sha[65];
    char elf_api_sha[65];
    int has_eboot;
    int has_elf;
    int has_sums;
    int has_eboot_api_sha;
    int has_elf_api_sha;
    int notes_truncated;
} psn_ota_release_t;

/* Parse the JSON document returned by GitHub's releases/latest endpoint. */
int psn_ota_parse_release_json(const char *json, size_t len, psn_ota_release_t *out);

/* Strict dotted-version comparison (accepts an optional leading 'v'). */
int psn_ota_version_newer(const char *latest, const char *current);

/* SHA-256 helpers. Output hex is always 64 lowercase characters. */
int psn_ota_sha256_buf(const void *data, size_t len, char out_hex[65]);
int psn_ota_sha256_file(const char *path, char out_hex[65]);
int psn_ota_hex_valid(const char *hex);
int psn_ota_hex_equal(const char *a, const char *b);

/* Extract a filename's digest from a GNU/coreutils SHA256SUMS file. */
int psn_ota_parse_sums(const char *text, size_t len, const char *filename, char out_hex[65]);

/*
 * Validate size, magic and SHA-256 of a downloaded artifact.
 * require_elf = 0 requires a signed PS5 SELF (eboot.bin); 1 requires ELF.
 * Returns 0 on success, -1 stat/open, -2 size, -3 magic, -4 hash mismatch, -5 read.
 */
int psn_ota_verify_file(const char *path, int require_elf, const char *expected_sha, size_t min_bytes);

/* Copy with fsync; destination is removed if any step fails. */
int psn_ota_copy_file(const char *src, const char *dst, unsigned mode);

/*
 * Atomically replace both target files with already-staged files in their
 * destination directories. Originals are backed up first and restored if the
 * second replacement fails. Returns 0 on success.
 */
int psn_ota_swap_files(const char *staged_eboot, const char *target_eboot,
                       const char *staged_elf, const char *target_elf,
                       char *err, size_t err_cap);

#endif /* PSN_OTA_H */
