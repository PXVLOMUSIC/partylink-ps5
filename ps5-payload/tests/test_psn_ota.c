#include "psn_ota.h"
#include "ota_notes.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static void write_bytes_mode(const char *path, const void *data, size_t n, mode_t mode) {
    FILE *f = fopen(path, "wb");
    assert(f);
    if (n) assert(fwrite(data, 1, n, f) == n);
    assert(fclose(f) == 0);
    assert(chmod(path, mode) == 0);
}

static void write_bytes(const char *path, const void *data, size_t n) {
    write_bytes_mode(path, data, n, 0644);
}

static void read_small(const char *path, char *out, size_t cap, size_t expect) {
    FILE *f = fopen(path, "rb");
    assert(f);
    assert(expect < cap);
    size_t got = fread(out, 1, cap - 1, f);
    assert(got == expect);
    out[got] = '\0';
    assert(fclose(f) == 0);
}

static mode_t file_mode(const char *path) {
    struct stat st;
    assert(stat(path, &st) == 0);
    return (mode_t)(st.st_mode & 0777);
}

static void test_hash(void) {
    char hex[65];
    assert(psn_ota_sha256_buf("", 0, hex) == 0);
    assert(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
    assert(psn_ota_sha256_buf("abc", 3, hex) == 0);
    assert(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);

    /* Sizes around the 55/56/64-byte padding boundaries and multi-block input. */
    char a[1000];
    memset(a, 'a', sizeof(a));
    static const struct {
        size_t len;
        const char *sha;
    } vectors[] = {
        {0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {55, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"},
        {56, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"},
        {63, "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34"},
        {64, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"},
        {65, "635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0"},
        {1000, "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3"},
    };
    for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); ++i) {
        assert(psn_ota_sha256_buf(a, vectors[i].len, hex) == 0);
        assert(strcmp(hex, vectors[i].sha) == 0);
    }
    unsigned char *pat = malloc(256u * 1000u);
    assert(pat);
    for (size_t i = 0; i < 256u * 1000u; ++i) pat[i] = (unsigned char)(i & 0xffu);
    assert(psn_ota_sha256_buf(pat, 256u * 1000u, hex) == 0);
    assert(strcmp(hex, "b57b64b198d5d59ce5a22a9b9f25e72a7d081476d432051aa923f3dbebb90934") == 0);
    free(pat);

    assert(psn_ota_sha256_buf(NULL, 1, hex) == -1);
    assert(psn_ota_sha256_buf("x", 1, NULL) == -1);
    assert(psn_ota_hex_valid(hex));
    assert(!psn_ota_hex_valid("abc"));
    assert(!psn_ota_hex_valid(NULL));
    assert(psn_ota_hex_equal(hex, "B57B64B198D5D59CE5A22A9B9F25E72A7D081476D432051AA923F3DBEBB90934"));
    assert(!psn_ota_hex_equal(hex, "c57b64b198d5d59ce5a22a9b9f25e72a7d081476d432051aa923f3dbebb90934"));
    assert(!psn_ota_hex_equal(hex, "short"));
    assert(!psn_ota_hex_equal(NULL, hex));
}

static void test_version(void) {
    assert(psn_ota_version_newer("v1.2.0", "v1.1.0"));
    assert(psn_ota_version_newer("1.10.0", "1.9.9"));
    assert(psn_ota_version_newer("v2", "v1.99.99"));
    assert(psn_ota_version_newer("v1.2", "v1.1.9"));
    assert(psn_ota_version_newer("v1.2.0-rc1", "v1.1.9"));
    assert(psn_ota_version_newer("v1.1.0", "v1.0.9"));
    assert(!psn_ota_version_newer("v1.1.0", "v1.1.0"));
    assert(!psn_ota_version_newer("v1.1.0+build", "v1.1.0"));
    assert(!psn_ota_version_newer("v1.1.0", "v1.1.0-rc1"));
    assert(!psn_ota_version_newer("v1.0.9", "v1.1.0"));
    assert(!psn_ota_version_newer("garbage", "v1.0.0"));
    assert(!psn_ota_version_newer("v1.1.0", "garbage"));
    assert(!psn_ota_version_newer(NULL, "v1.0.0"));
    assert(!psn_ota_version_newer("v1.0.0", NULL));
    assert(!psn_ota_version_newer("v999999999999", "v1.0.0"));
    assert(!psn_ota_version_newer("v1.2.3.4", "v1.0.0"));
}

static void test_sums(void) {
    const char *sums =
        "# comment\n"
        "  aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa  other.zip\r\n"
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb *eboot.bin\r\n"
        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc  partylink.elf\r\n"
        "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd  folder/eboot.bin\n"
        "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee  eboot.bin.extra\n";
    char out[65];
    assert(psn_ota_parse_sums(sums, strlen(sums), "eboot.bin", out));
    assert(strcmp(out, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb") == 0);
    assert(psn_ota_parse_sums(sums, strlen(sums), "partylink.elf", out));
    assert(out[0] == 'c');
    assert(!psn_ota_parse_sums(sums, strlen(sums), "eboot.bin.bak", out));
    assert(!psn_ota_parse_sums(sums, strlen(sums), "eboot.bin.part", out));
    assert(!psn_ota_parse_sums(sums, strlen(sums), "boot.bin", out));
    assert(!psn_ota_parse_sums(sums, strlen(sums), "other.zip.bak", out));
    assert(!psn_ota_parse_sums(sums, strlen(sums), "", out));
    assert(!psn_ota_parse_sums(NULL, 0, "eboot.bin", out));

    const char *no_newline =
        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc  partylink.elf";
    assert(psn_ota_parse_sums(no_newline, strlen(no_newline), "partylink.elf", out));
    assert(out[0] == 'c');

    const char *conflict =
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb  eboot.bin\n"
        "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd  eboot.bin\n";
    assert(!psn_ota_parse_sums(conflict, strlen(conflict), "eboot.bin", out));
    const char *same =
        "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB  eboot.bin\n"
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb  eboot.bin\n";
    assert(psn_ota_parse_sums(same, strlen(same), "eboot.bin", out));
    assert(out[0] == 'b');
    const char *bad_line =
        "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz  eboot.bin\n"
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb  eboot.bin\n";
    assert(psn_ota_parse_sums(bad_line, strlen(bad_line), "eboot.bin", out));
    assert(strcmp(out, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb") == 0);
}

/* Returns the body of [lang] in notes, or NULL when not found. Caller frees. */
static char *lang_body(const char *notes, const char *lang_code) {
    const char *start = NULL, *end = NULL;
    if (!ota_find_lang_section(notes, lang_code, &start, &end)) return NULL;
    assert(start && end && end >= start);
    size_t n = (size_t)(end - start);
    char *out = malloc(n + 1);
    assert(out);
    memcpy(out, start, n);
    out[n] = '\0';
    return out;
}

static void test_lang_sections(void) {
    const char *notes =
        "Preamble\n"
        "[ES]\r\n"
        "Hola \xc3\xa9\r\n"
        "mundo\r\n"
        "[EN]\n"
        "Hello\n"
        "World\n"
        "[FR]\n"
        "Bonjour\n"
        "[DE]\n"
        "Hallo\n"
        "[PT]\n"
        "Ol\xc3\xa1\n";
    char *body = lang_body(notes, "ES");
    assert(body && strcmp(body, "Hola \xc3\xa9\r\nmundo\r\n") == 0);
    free(body);
    body = lang_body(notes, "EN");
    assert(body && strcmp(body, "Hello\nWorld\n") == 0);
    free(body);
    body = lang_body(notes, "FR");
    assert(body && strcmp(body, "Bonjour\n") == 0);
    free(body);
    body = lang_body(notes, "DE");
    assert(body && strcmp(body, "Hallo\n") == 0);
    free(body);
    body = lang_body(notes, "PT");
    assert(body && strcmp(body, "Ol\xc3\xa1\n") == 0);
    free(body);

    assert(!ota_find_lang_section(notes, "IT", NULL, NULL));
    assert(!ota_find_lang_section(notes, "", NULL, NULL));
    assert(!ota_find_lang_section(notes, "E", NULL, NULL));
    assert(!ota_find_lang_section(notes, "ENG", NULL, NULL));
    assert(!ota_find_lang_section(NULL, "EN", NULL, NULL));
    assert(!ota_find_lang_section("Hello [EN]\nWorld\n", "EN", NULL, NULL));
    assert(!ota_find_lang_section("[ES]\nbody [EN]\nstill\n[FR]\nfin\n", "EN", NULL, NULL));
    assert(!ota_find_lang_section("Plain notes only", "ES", NULL, NULL));

    const char *empty = "[ES]\n[EN]\nHi\n";
    const char *s = NULL, *e = NULL;
    assert(ota_find_lang_section(empty, "ES", &s, &e));
    assert(s == e && strncmp(s, "[EN]", 4) == 0);

    const char *inline_first = "[ES]Hola\n[EN]Hi";
    body = lang_body(inline_first, "ES");
    assert(body && strcmp(body, "Hola\n") == 0);
    free(body);
    body = lang_body(inline_first, "EN");
    assert(body && strcmp(body, "Hi") == 0);
    free(body);

    const char *duplicate = "[EN]\nfirst\n[EN]\nsecond\n";
    body = lang_body(duplicate, "EN");
    assert(body && strcmp(body, "first\n") == 0);
    free(body);

    const char *lower = "[es]\nminus\n[EN]\ncap\n";
    assert(!ota_find_lang_section(lower, "es", NULL, NULL));
    body = lang_body(lower, "EN");
    assert(body && strcmp(body, "cap\n") == 0);
    free(body);
}

static void test_release_json(void) {
    const char *json =
        "{"
        "\"url\":\"https://api.github.com/repos/PXVLOMUSIC/partylink-ps5/releases/123\","
        "\"tag_name\":\"v1.2.0\","
        "\"html_url\":\"https://github.com/PXVLOMUSIC/partylink-ps5/releases/tag/v1.2.0\","
        "\"body\":\"[ES]\\nNovedades \\u00e9 \\ud83d\\ude00 \\\"ok\\\"\\n[EN]\\nNotes\\n\","
        "\"assets\":["
          "{\"name\":\"not-eboot.bin\",\"browser_download_url\":\"https://github.com/PXVLOMUSIC/partylink-ps5/releases/download/v1.2.0/not-eboot.bin\",\"digest\":\"sha256:1111111111111111111111111111111111111111111111111111111111111111\"},"
          "{\"name\":\"eboot.bin\",\"browser_download_url\":\"https://github.com/PXVLOMUSIC/partylink-ps5/releases/download/v1.2.0/eboot.bin\",\"digest\":\"sha256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\"},"
          "{\"name\":\"partylink.elf\",\"browser_download_url\":\"https://github.com/PXVLOMUSIC/partylink-ps5/releases/download/v1.2.0/partylink.elf\",\"digest\":null},"
          "{\"name\":\"SHA256SUMS.txt\",\"browser_download_url\":\"https://github.com/PXVLOMUSIC/partylink-ps5/releases/download/v1.2.0/SHA256SUMS.txt\",\"digest\":\"sha256:2222222222222222222222222222222222222222222222222222222222222222\"}"
        "]}";
    psn_ota_release_t *r = calloc(1, sizeof(*r));
    assert(r);
    assert(psn_ota_parse_release_json(json, strlen(json), r) == 0);
    assert(strcmp(r->tag, "v1.2.0") == 0);
    assert(strcmp(r->html_url, "https://github.com/PXVLOMUSIC/partylink-ps5/releases/tag/v1.2.0") == 0);
    assert(strstr(r->notes, "\xc3\xa9") != NULL);
    assert(strstr(r->notes, "\xf0\x9f\x98\x80") != NULL);
    assert(strstr(r->notes, "\"ok\"") != NULL);
    assert(!r->notes_truncated);
    assert(r->has_eboot && r->has_elf && r->has_sums);
    assert(strcmp(r->eboot_url, "https://github.com/PXVLOMUSIC/partylink-ps5/releases/download/v1.2.0/eboot.bin") == 0);
    assert(strcmp(r->elf_url, "https://github.com/PXVLOMUSIC/partylink-ps5/releases/download/v1.2.0/partylink.elf") == 0);
    assert(strcmp(r->sums_url, "https://github.com/PXVLOMUSIC/partylink-ps5/releases/download/v1.2.0/SHA256SUMS.txt") == 0);
    assert(r->has_eboot_api_sha && strcmp(r->eboot_api_sha, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") == 0);
    assert(!r->has_elf_api_sha);
    /* Reject missing fields, truncated JSON, HTTP asset URLs and foreign tag. */
    assert(psn_ota_parse_release_json(json, strlen(json) - 1, r) != 0);
    const char *trailing = "{\"tag_name\":\"v1.2.0\",\"assets\":[]} trailing";
    assert(psn_ota_parse_release_json(trailing, strlen(trailing), r) != 0);
    const char *bad_tag = "{\"tag_name\":\"../evil\",\"assets\":[]}";
    assert(psn_ota_parse_release_json(bad_tag, strlen(bad_tag), r) != 0);
    const char *no_tag = "{\"assets\":[]}";
    assert(psn_ota_parse_release_json(no_tag, strlen(no_tag), r) != 0);
    const char *bad_escape = "{\"tag_name\":\"v1.2.0\",\"body\":\"\\uD800\",\"assets\":[]}";
    assert(psn_ota_parse_release_json(bad_escape, strlen(bad_escape), r) != 0);
    const char *null_body = "{\"tag_name\":\"v1.2.0\",\"body\":null,\"html_url\":\"https://evil.example/tag\",\"assets\":[]}";
    assert(psn_ota_parse_release_json(null_body, strlen(null_body), r) == 0);
    assert(r->notes[0] == '\0' && r->html_url[0] == '\0');

    const char *http_asset =
        "{\"tag_name\":\"v1.2.0\",\"assets\":[{\"name\":\"eboot.bin\",\"browser_download_url\":\"http://github.com/PXVLOMUSIC/partylink-ps5/releases/download/v1.2.0/eboot.bin\"}]}";
    assert(psn_ota_parse_release_json(http_asset, strlen(http_asset), r) == 0);
    assert(!r->has_eboot);
    const char *foreign_asset =
        "{\"tag_name\":\"v1.2.0\",\"assets\":[{\"name\":\"partylink.elf\",\"browser_download_url\":\"https://github.com/OTHER/partylink-ps5/releases/download/v1.2.0/partylink.elf\"}]}";
    assert(psn_ota_parse_release_json(foreign_asset, strlen(foreign_asset), r) == 0);
    assert(!r->has_elf);

    /* Oversized release body is kept up to capacity and flagged as truncated. */
    size_t big = (size_t)PSN_OTA_NOTES_CAP + 500u;
    char *doc = malloc(big + 256u);
    assert(doc);
    size_t pos = (size_t)sprintf(doc, "{\"tag_name\":\"v2.0.0\",\"body\":\"");
    memset(doc + pos, 'x', big);
    pos += big;
    strcpy(doc + pos, "\",\"assets\":[]}");
    pos += (size_t)strlen("\",\"assets\":[]}");
    assert(psn_ota_parse_release_json(doc, pos, r) == 0);
    assert(strcmp(r->tag, "v2.0.0") == 0);
    assert(r->notes_truncated == 1);
    assert(strlen(r->notes) == PSN_OTA_NOTES_CAP - 1u);
    free(doc);
    free(r);
}

static void test_files(void) {
    char tmpl[] = "/tmp/plnk_ota_test_XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir);
    char dirpath[256];
    snprintf(dirpath, sizeof(dirpath), "%s", dir);
    char assets[320], ro_stage[320];
    snprintf(assets, sizeof(assets), "%s/assets", dirpath);
    snprintf(ro_stage, sizeof(ro_stage), "%s/ro_stage", dirpath);
    assert(mkdir(assets, 0755) == 0);
    assert(mkdir(ro_stage, 0755) == 0);

    char elfpath[384], selfpath[384], sums[384], sparse[384], copy_src[384], copy_dst[384];
    snprintf(elfpath, sizeof(elfpath), "%s/elf.bin", dirpath);
    snprintf(selfpath, sizeof(selfpath), "%s/self.bin", dirpath);
    snprintf(sums, sizeof(sums), "%s/sums.txt", dirpath);
    snprintf(sparse, sizeof(sparse), "%s/sparse.bin", dirpath);
    snprintf(copy_src, sizeof(copy_src), "%s/copy_src.bin", dirpath);
    snprintf(copy_dst, sizeof(copy_dst), "%s/copy_dst.bin", dirpath);

    const size_t big_sz = 256u * 1000u;
    unsigned char *buf = malloc(big_sz);
    assert(buf);
    for (size_t i = 0; i < big_sz; ++i) buf[i] = (unsigned char)(i & 0xffu);
    memcpy(buf, "\x7f" "ELF", 4);
    write_bytes(elfpath, buf, big_sz);
    char sha[65], sha_buf[65];
    assert(psn_ota_sha256_file(elfpath, sha) == 0);
    assert(psn_ota_sha256_buf(buf, big_sz, sha_buf) == 0);
    assert(strcmp(sha, sha_buf) == 0);
    assert(psn_ota_sha256_file("/tmp/plnk_ota_does_not_exist_zz", sha) != 0);

    assert(psn_ota_verify_file(elfpath, 1, sha, 100u * 1024u) == 0);
    /* An unsigned ELF must never be accepted as eboot.bin. */
    assert(psn_ota_verify_file(elfpath, 0, sha, 100u * 1024u) == -3);
    assert(psn_ota_verify_file(elfpath, 1, "0000000000000000000000000000000000000000000000000000000000000000", 100u * 1024u) == -4);
    assert(psn_ota_verify_file(elfpath, 1, "not-a-sha", 100u * 1024u) == -4);
    assert(psn_ota_verify_file(elfpath, 1, sha, big_sz + 1u) == -2);
    assert(psn_ota_verify_file(dirpath, 1, sha, 1) == -1);
    assert(psn_ota_verify_file("/tmp/plnk_ota_does_not_exist_zz", 1, sha, 1) == -1);

    memcpy(buf, "\x4f\x15\x3d\x1d", 4);
    write_bytes(selfpath, buf, big_sz);
    assert(psn_ota_sha256_file(selfpath, sha) == 0);
    assert(psn_ota_verify_file(selfpath, 0, sha, 100u * 1024u) == 0);
    assert(psn_ota_verify_file(selfpath, 1, sha, 100u * 1024u) == -3);

    int sfd = open(sparse, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(sfd >= 0);
    assert(write(sfd, "\x7f" "ELF", 4) == 4);
    assert(ftruncate(sfd, 33 * 1024 * 1024) == 0);
    assert(close(sfd) == 0);
    assert(psn_ota_verify_file(sparse, 0, sha, 1) == -2);

    char content[256];
    snprintf(content, sizeof(content), "%s  eboot.bin\n%s  partylink.elf\n", sha, sha);
    write_bytes(sums, content, strlen(content));
    char *text = malloc(1024);
    assert(text);
    FILE *f = fopen(sums, "rb");
    assert(f);
    size_t n = fread(text, 1, 1024, f);
    fclose(f);
    char out[65];
    assert(psn_ota_parse_sums(text, n, "eboot.bin", out));
    free(text);
    free(buf);

    /* Copy applies exact mode even under a restrictive umask. */
    write_bytes_mode(copy_src, "COPY-ME", 7, 0700);
    mode_t old_umask = umask(0077);
    assert(psn_ota_copy_file(copy_src, copy_dst, 0755) == 0);
    umask(old_umask);
    char got[32];
    read_small(copy_dst, got, sizeof(got), 7);
    assert(strcmp(got, "COPY-ME") == 0);
    assert(file_mode(copy_dst) == 0755);
    unlink(copy_dst);
    assert(psn_ota_copy_file("/tmp/plnk_ota_does_not_exist_zz", copy_dst, 0644) != 0);
    assert(access(copy_dst, F_OK) != 0);

    /* Swap success. */
    char target_eboot[384], target_elf[384], stage_eboot[384], stage_elf[384];
    char bak_eboot[448], bak_elf[448], old_eboot[448], old_elf[448], restore_eboot[448];
    snprintf(target_eboot, sizeof(target_eboot), "%s/eboot.bin", dirpath);
    snprintf(target_elf, sizeof(target_elf), "%s/assets/partylink.elf", dirpath);
    snprintf(stage_eboot, sizeof(stage_eboot), "%s/eboot.bin.ota_new", dirpath);
    snprintf(stage_elf, sizeof(stage_elf), "%s/assets/partylink.elf.ota_new", dirpath);
    snprintf(bak_eboot, sizeof(bak_eboot), "%s.ota_bak", target_eboot);
    snprintf(bak_elf, sizeof(bak_elf), "%s.ota_bak", target_elf);
    snprintf(old_eboot, sizeof(old_eboot), "%s.ota_old", target_eboot);
    snprintf(old_elf, sizeof(old_elf), "%s.ota_old", target_elf);
    snprintf(restore_eboot, sizeof(restore_eboot), "%s.ota_restore", target_eboot);

    write_bytes_mode(target_eboot, "OLD-EBOOT", 9, 0755);
    write_bytes_mode(target_elf, "OLD-ELF", 7, 0755);
    write_bytes_mode(stage_eboot, "NEW-EBOOT", 9, 0755);
    write_bytes_mode(stage_elf, "NEW-ELF", 7, 0755);
    char err[128] = "";
    assert(psn_ota_swap_files(stage_eboot, target_eboot, stage_elf, target_elf, err, sizeof(err)) == 0);
    assert(err[0] == '\0');
    read_small(target_eboot, got, sizeof(got), 9);
    assert(strcmp(got, "NEW-EBOOT") == 0);
    read_small(target_elf, got, sizeof(got), 7);
    assert(strcmp(got, "NEW-ELF") == 0);
    assert(file_mode(target_eboot) == 0755 && file_mode(target_elf) == 0755);
    assert(access(bak_eboot, F_OK) != 0 && access(bak_elf, F_OK) != 0);
    assert(access(stage_eboot, F_OK) != 0 && access(stage_elf, F_OK) != 0);
    assert(access(old_eboot, F_OK) != 0 && access(old_elf, F_OK) != 0);

    /* Stage missing -> no original files touched. */
    err[0] = 0;
    assert(psn_ota_swap_files(stage_eboot, target_eboot, stage_elf, target_elf, err, sizeof(err)) != 0);
    assert(strlen(err) > 0);
    read_small(target_eboot, got, sizeof(got), 9);
    assert(strcmp(got, "NEW-EBOOT") == 0);
    assert(psn_ota_swap_files(NULL, target_eboot, stage_elf, target_elf, err, sizeof(err)) != 0);
    assert(strstr(err, "Rutas") != NULL);

    /* Second replacement failure must restore the first target with its mode. */
    mode_t old_umask2 = umask(0022);
    write_bytes_mode(target_eboot, "SAFE-EBOOT", 10, 0700);
    write_bytes_mode(target_elf, "SAFE-ELF", 8, 0750);
    snprintf(stage_eboot, sizeof(stage_eboot), "%s/eboot.bin.stage2", dirpath);
    snprintf(stage_elf, sizeof(stage_elf), "%s/partylink.elf.stage2", ro_stage);
    write_bytes_mode(stage_eboot, "BROKEN-EB", 9, 0755);
    write_bytes_mode(stage_elf, "FAIL-ELF", 8, 0755);
    assert(chmod(ro_stage, 0555) == 0);
    err[0] = 0;
    assert(psn_ota_swap_files(stage_eboot, target_eboot, stage_elf, target_elf, err, sizeof(err)) != 0);
    umask(old_umask2);
    assert(strstr(err, "partylink.elf") != NULL);
    read_small(target_eboot, got, sizeof(got), 10);
    assert(strcmp(got, "SAFE-EBOOT") == 0);
    read_small(target_elf, got, sizeof(got), 8);
    assert(strcmp(got, "SAFE-ELF") == 0);
    assert(file_mode(target_eboot) == 0700);
    assert(file_mode(target_elf) == 0750);
    assert(access(bak_eboot, F_OK) != 0 && access(bak_elf, F_OK) != 0);
    assert(access(old_eboot, F_OK) != 0 && access(old_elf, F_OK) != 0);
    assert(access(restore_eboot, F_OK) != 0);
    assert(access(stage_elf, F_OK) == 0);
    assert(access(stage_eboot, F_OK) != 0);
    assert(chmod(ro_stage, 0755) == 0);

    char cmd[512];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dirpath);
    assert(system(cmd) == 0);
}

int main(void) {
    const char *a="/data/homebrew/PSA99500", *b="/data/homebrew/PPSA99500";
    assert(!strcmp(psn_ota_root_from_link(a,strlen(a)),a));
    assert(!strcmp(psn_ota_root_from_link(b,strlen(b)+1),b));
    const char crlf[]="/data/homebrew/PSA99500/\r\n";
    assert(!strcmp(psn_ota_root_from_link(crlf,strlen(crlf)),a));
    const char *bad[]={"","/data/homebrew/other","/data/homebrew/PSA99500/../other","/data/homebrew/PSA99500x"};
    for (unsigned i=0;i<4;i++) assert(!psn_ota_root_from_link(bad[i],strlen(bad[i])));
    const char nul[]="/data/homebrew/PSA99500\0wrong";
    assert(!psn_ota_root_from_link(nul,sizeof(nul)));
    test_hash();
    test_version();
    test_sums();
    test_lang_sections();
    test_release_json();
    test_files();
    printf("psn_ota host tests: ALL PASS\n");
    return 0;
}
