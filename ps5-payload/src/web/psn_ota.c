#include "psn_ota.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* ------------------------------------------------------------------------- */
/* Version comparison                                                        */
/* ------------------------------------------------------------------------- */

// Only accept known PartyLink installations, never a caller-provided destination.
const char *psn_ota_root_from_link(const char *data, size_t len) {
    static const char *const roots[]={"/data/homebrew/PPSA99501","/data/PPSA99501","/data/homebrew/PPSA99500","/data/homebrew/PSA99500"};
    if (!data || len>=96) return NULL;
    if (len && !data[len-1]) --len;
    while (len && (data[len-1]=='\r' || data[len-1]=='\n' || data[len-1]=='/')) --len;
    for (size_t i=0;i<sizeof(roots)/sizeof(roots[0]);++i)
        if (len==strlen(roots[i]) && !memcmp(data,roots[i],len)) return roots[i];
    return NULL;
}
const char *psn_ota_active_root(void) {
    static const char *const links[]={"/user/app/PPSA99501/mount.lnk","/user/app/PPSA99500/mount.lnk"};
    for (size_t i=0;i<sizeof(links)/sizeof(links[0]);++i) {
        char link[96];
        FILE *f=fopen(links[i],"rb");
        if (!f) continue;
        size_t n=fread(link,1,sizeof(link),f);
        int ok=!ferror(f);
        fclose(f);
        const char *root = ok ? psn_ota_root_from_link(link,n) : NULL;
        if (root) return root;
    }
    return NULL;
}

static int parse_version(const char *s, unsigned long out[3]) {
    out[0] = out[1] = out[2] = 0;
    if (!s) return 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == 'v' || *s == 'V') s++;
    for (int comp = 0; comp < 3; ++comp) {
        if (!isdigit((unsigned char)*s)) {
            if (comp == 2) break; /* patch omitted is allowed */
            return 0;
        }
        unsigned long v = 0;
        int digits = 0;
        while (isdigit((unsigned char)*s)) {
            if (v > 100000000UL) return 0;
            v = v * 10UL + (unsigned long)(*s - '0');
            s++;
            digits++;
        }
        if (!digits) return 0;
        out[comp] = v;
        if (comp < 2) {
            if (*s != '.') break;
            s++;
        }
    }
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-' || *s == '+') return 1; /* pre-release/build suffix: base version */
    return *s == '\0';
}

int psn_ota_version_newer(const char *latest, const char *current) {
    unsigned long l[3], c[3];
    if (!parse_version(latest, l) || !parse_version(current, c)) return 0;
    for (int i = 0; i < 3; ++i) {
        if (l[i] != c[i]) return l[i] > c[i];
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* SHA-256 (self-contained so OTA helpers can also be tested on the host)     */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t data[64];
    size_t datalen;
} ota_sha256_ctx_t;

static const uint32_t k_sha256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static uint32_t rotr32(uint32_t x, int n) {
    return (x >> n) | (x << (32 - n));
}

static void sha256_transform(ota_sha256_ctx_t *ctx, const uint8_t data[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)data[i * 4] << 24) |
               ((uint32_t)data[i * 4 + 1] << 16) |
               ((uint32_t)data[i * 4 + 2] << 8) |
               (uint32_t)data[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k_sha256[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(ota_sha256_ctx_t *ctx) {
    ctx->datalen = 0;
    ctx->bitlen = 0;
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
}

static void sha256_update(ota_sha256_ctx_t *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == 64) {
            sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512u;
            ctx->datalen = 0;
        }
    }
}

static void sha256_final(ota_sha256_ctx_t *ctx, uint8_t hash[32]) {
    size_t i = ctx->datalen;
    ctx->data[i++] = 0x80u;
    if (i > 56) {
        while (i < 64) ctx->data[i++] = 0;
        sha256_transform(ctx, ctx->data);
        i = 0;
    }
    while (i < 56) ctx->data[i++] = 0;
    ctx->bitlen += (uint64_t)ctx->datalen * 8ULL;
    for (int j = 0; j < 8; ++j) {
        ctx->data[63 - j] = (uint8_t)(ctx->bitlen >> (j * 8));
    }
    sha256_transform(ctx, ctx->data);
    for (int j = 0; j < 8; ++j) {
        hash[j * 4] = (uint8_t)(ctx->state[j] >> 24);
        hash[j * 4 + 1] = (uint8_t)(ctx->state[j] >> 16);
        hash[j * 4 + 2] = (uint8_t)(ctx->state[j] >> 8);
        hash[j * 4 + 3] = (uint8_t)(ctx->state[j]);
    }
}

static void sha256_to_hex(const uint8_t hash[32], char out_hex[65]) {
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        out_hex[i * 2] = digits[hash[i] >> 4];
        out_hex[i * 2 + 1] = digits[hash[i] & 0x0fu];
    }
    out_hex[64] = '\0';
}

int psn_ota_sha256_buf(const void *data, size_t len, char out_hex[65]) {
    if (!out_hex || (!data && len)) return -1;
    ota_sha256_ctx_t ctx;
    uint8_t hash[32];
    sha256_init(&ctx);
    if (len) sha256_update(&ctx, (const uint8_t *)data, len);
    sha256_final(&ctx, hash);
    sha256_to_hex(hash, out_hex);
    return 0;
}

int psn_ota_sha256_file(const char *path, char out_hex[65]) {
    if (!path || !out_hex) return -1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    uint8_t *buf = (uint8_t *)malloc(32768u);
    if (!buf) { close(fd); return -1; }
    ota_sha256_ctx_t ctx;
    uint8_t hash[32];
    sha256_init(&ctx);
    int rc = 0;
    for (;;) {
        ssize_t n = read(fd, buf, 32768u);
        if (n < 0) {
            if (errno == EINTR) continue;
            rc = -1;
            break;
        }
        if (n == 0) break;
        sha256_update(&ctx, buf, (size_t)n);
    }
    free(buf);
    if (close(fd) != 0) rc = -1;
    if (rc == 0) {
        sha256_final(&ctx, hash);
        sha256_to_hex(hash, out_hex);
    }
    return rc;
}

int psn_ota_hex_valid(const char *hex) {
    if (!hex || strlen(hex) != 64u) return 0;
    for (int i = 0; i < 64; ++i) {
        if (!isxdigit((unsigned char)hex[i])) return 0;
    }
    return 1;
}

static char lower_hex_char(char c) {
    if (c >= 'A' && c <= 'F') return (char)(c - 'A' + 'a');
    return c;
}

static void normalize_hex(const char *in, char out[65]) {
    for (int i = 0; i < 64; ++i) out[i] = lower_hex_char(in[i]);
    out[64] = '\0';
}

int psn_ota_hex_equal(const char *a, const char *b) {
    if (!psn_ota_hex_valid(a) || !psn_ota_hex_valid(b)) return 0;
    unsigned diff = 0;
    for (int i = 0; i < 64; ++i) {
        diff |= (unsigned)(unsigned char)lower_hex_char(a[i]) ^
                (unsigned)(unsigned char)lower_hex_char(b[i]);
    }
    return diff == 0;
}

/* ------------------------------------------------------------------------- */
/* Minimal strict JSON reader (release response, assets and body)             */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *p;
    const char *end;
    int depth;
} json_ctx_t;

static void j_ws(json_ctx_t *c) {
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')) {
        c->p++;
    }
}

static int j_peek(json_ctx_t *c, char ch) {
    j_ws(c);
    return c->p < c->end && *c->p == ch;
}

static int j_expect(json_ctx_t *c, char ch) {
    j_ws(c);
    if (c->p >= c->end || *c->p != ch) return 0;
    c->p++;
    return 1;
}

static int j_hex4(json_ctx_t *c, unsigned *out) {
    if (c->end - c->p < 4) return 0;
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
        char ch = c->p[i];
        unsigned d;
        if (ch >= '0' && ch <= '9') d = (unsigned)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') d = (unsigned)(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') d = (unsigned)(ch - 'A' + 10);
        else return 0;
        v = (v << 4) | d;
    }
    c->p += 4;
    *out = v;
    return 1;
}

typedef struct {
    char *out;
    size_t cap;
    size_t len;
    int truncated;
} j_out_t;

static void j_put_bytes(j_out_t *o, const char *bytes, size_t n) {
    if (!o || !o->out || o->cap == 0) return;
    for (size_t i = 0; i < n; ++i) {
        if (o->len + 1 < o->cap) {
            o->out[o->len++] = bytes[i];
        } else {
            o->truncated = 1;
        }
    }
}

static void j_put_byte(j_out_t *o, char ch) {
    j_put_bytes(o, &ch, 1);
}

static void j_put_cp(j_out_t *o, unsigned cp) {
    char buf[4];
    size_t n = 0;
    if (cp == 0) {
        /* C strings cannot represent U+0000; keep parsing and drop it. */
        return;
    } else if (cp <= 0x7Fu) {
        buf[n++] = (char)cp;
    } else if (cp <= 0x7FFu) {
        buf[n++] = (char)(0xC0u | (cp >> 6));
        buf[n++] = (char)(0x80u | (cp & 0x3Fu));
    } else if (cp <= 0xFFFFu) {
        buf[n++] = (char)(0xE0u | (cp >> 12));
        buf[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[n++] = (char)(0x80u | (cp & 0x3Fu));
    } else {
        buf[n++] = (char)(0xF0u | (cp >> 18));
        buf[n++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        buf[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[n++] = (char)(0x80u | (cp & 0x3Fu));
    }
    j_put_bytes(o, buf, n);
}

/* out may be NULL/cap 0 to validate and skip a string. */
static int j_string(json_ctx_t *c, char *out, size_t cap, int *truncated) {
    if (truncated) *truncated = 0;
    if (out && cap) out[0] = '\0';
    j_ws(c);
    if (c->p >= c->end || *c->p != '"') return 0;
    c->p++;
    j_out_t o = { out, cap, 0, 0 };
    while (c->p < c->end) {
        unsigned char ch = (unsigned char)*c->p++;
        if (ch == '"') {
            if (o.out && o.cap) o.out[o.len] = '\0';
            if (truncated) *truncated = o.truncated;
            return 1;
        }
        if (ch < 0x20u) return 0;
        if (ch != '\\') {
            j_put_byte(&o, (char)ch);
            continue;
        }
        if (c->p >= c->end) return 0;
        char esc = *c->p++;
        switch (esc) {
            case '"': j_put_byte(&o, '"'); break;
            case '\\': j_put_byte(&o, '\\'); break;
            case '/': j_put_byte(&o, '/'); break;
            case 'b': j_put_byte(&o, '\b'); break;
            case 'f': j_put_byte(&o, '\f'); break;
            case 'n': j_put_byte(&o, '\n'); break;
            case 'r': j_put_byte(&o, '\r'); break;
            case 't': j_put_byte(&o, '\t'); break;
            case 'u': {
                unsigned cp = 0;
                if (!j_hex4(c, &cp)) return 0;
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    if (c->end - c->p < 2 || c->p[0] != '\\' || c->p[1] != 'u') return 0;
                    c->p += 2;
                    unsigned low = 0;
                    if (!j_hex4(c, &low) || low < 0xDC00u || low > 0xDFFFu) return 0;
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    return 0;
                }
                j_put_cp(&o, cp);
                break;
            }
            default:
                return 0;
        }
    }
    return 0;
}

static int j_skip_value(json_ctx_t *c);

static int j_skip_object(json_ctx_t *c) {
    if (!j_expect(c, '{')) return 0;
    if (j_peek(c, '}')) { c->p++; return 1; }
    if (++c->depth > 32) return 0;
    for (;;) {
        if (!j_string(c, NULL, 0, NULL)) return 0;
        if (!j_expect(c, ':')) return 0;
        if (!j_skip_value(c)) return 0;
        if (j_peek(c, ',')) { c->p++; continue; }
        if (j_expect(c, '}')) { c->depth--; return 1; }
        return 0;
    }
}

static int j_skip_array(json_ctx_t *c) {
    if (!j_expect(c, '[')) return 0;
    if (j_peek(c, ']')) { c->p++; return 1; }
    if (++c->depth > 32) return 0;
    for (;;) {
        if (!j_skip_value(c)) return 0;
        if (j_peek(c, ',')) { c->p++; continue; }
        if (j_expect(c, ']')) { c->depth--; return 1; }
        return 0;
    }
}

static int j_skip_number(json_ctx_t *c) {
    j_ws(c);
    if (c->p < c->end && *c->p == '-') c->p++;
    if (c->p >= c->end || !isdigit((unsigned char)*c->p)) return 0;
    if (*c->p == '0') {
        c->p++;
    } else {
        while (c->p < c->end && isdigit((unsigned char)*c->p)) c->p++;
    }
    if (c->p < c->end && *c->p == '.') {
        c->p++;
        if (c->p >= c->end || !isdigit((unsigned char)*c->p)) return 0;
        while (c->p < c->end && isdigit((unsigned char)*c->p)) c->p++;
    }
    if (c->p < c->end && (*c->p == 'e' || *c->p == 'E')) {
        c->p++;
        if (c->p < c->end && (*c->p == '+' || *c->p == '-')) c->p++;
        if (c->p >= c->end || !isdigit((unsigned char)*c->p)) return 0;
        while (c->p < c->end && isdigit((unsigned char)*c->p)) c->p++;
    }
    return 1;
}

static int j_literal(json_ctx_t *c, const char *lit) {
    size_t n = strlen(lit);
    if ((size_t)(c->end - c->p) < n || memcmp(c->p, lit, n) != 0) return 0;
    c->p += n;
    return 1;
}

static int j_skip_value(json_ctx_t *c) {
    j_ws(c);
    if (c->p >= c->end) return 0;
    switch (*c->p) {
        case '"': return j_string(c, NULL, 0, NULL);
        case '{': return j_skip_object(c);
        case '[': return j_skip_array(c);
        case 't': return j_literal(c, "true");
        case 'f': return j_literal(c, "false");
        case 'n': return j_literal(c, "null");
        default: return j_skip_number(c);
    }
}

static int valid_release_tag(const char *tag) {
    size_t n = strlen(tag);
    if (n < 2 || n >= 32 || (tag[0] != 'v' && tag[0] != 'V')) return 0;
    for (size_t i = 0; i < n; ++i) {
        char ch = tag[i];
        if (!(isalnum((unsigned char)ch) || ch == '.' || ch == '-' || ch == '_' || ch == '+')) return 0;
    }
    return 1;
}

static int allowed_download_url(const char *url) {
    static const char prefix[] = "https://github.com/PXVLOMUSIC/partylink-ps5/releases/download/";
    return strncmp(url, prefix, sizeof(prefix) - 1u) == 0 && strlen(url) > sizeof(prefix) - 1u;
}

static int parse_digest_sha256(const char *digest, char out_hex[65]) {
    if (!digest) return 0;
    if (strncmp(digest, "sha256:", 7) != 0) return 0;
    if (!psn_ota_hex_valid(digest + 7)) return 0;
    normalize_hex(digest + 7, out_hex);
    return 1;
}

static void release_set_asset(psn_ota_release_t *out, const char *name, const char *url,
                              const char *digest) {
    char sha[65] = "";
    int has_sha = parse_digest_sha256(digest, sha);
    if (strcmp(name, "eboot.bin") == 0) {
        if (!allowed_download_url(url)) return;
        snprintf(out->eboot_url, sizeof(out->eboot_url), "%s", url);
        out->has_eboot = 1;
        if (has_sha) {
            snprintf(out->eboot_api_sha, sizeof(out->eboot_api_sha), "%s", sha);
            out->has_eboot_api_sha = 1;
        }
    } else if (strcmp(name, "partylink.elf") == 0) {
        if (!allowed_download_url(url)) return;
        snprintf(out->elf_url, sizeof(out->elf_url), "%s", url);
        out->has_elf = 1;
        if (has_sha) {
            snprintf(out->elf_api_sha, sizeof(out->elf_api_sha), "%s", sha);
            out->has_elf_api_sha = 1;
        }
    } else if (strcmp(name, "SHA256SUMS.txt") == 0) {
        if (!allowed_download_url(url)) return;
        snprintf(out->sums_url, sizeof(out->sums_url), "%s", url);
        out->has_sums = 1;
    }
}

static int parse_assets_array(json_ctx_t *c, psn_ota_release_t *out) {
    if (!j_expect(c, '[')) return 0;
    if (j_peek(c, ']')) { c->p++; return 1; }
    if (++c->depth > 32) return 0;
    for (;;) {
        if (!j_expect(c, '{')) return 0;
        if (++c->depth > 32) return 0;
        char name[128] = "", url[PSN_OTA_URL_CAP] = "", digest[96] = "";
        int has_name = 0, has_url = 0, name_trunc = 0, url_trunc = 0, digest_trunc = 0;
        if (!j_peek(c, '}')) {
            for (;;) {
                char key[64];
                int key_trunc = 0;
                if (!j_string(c, key, sizeof(key), &key_trunc)) return 0;
                if (!j_expect(c, ':')) return 0;
                if (!key_trunc && strcmp(key, "name") == 0) {
                    if (!j_string(c, name, sizeof(name), &name_trunc)) return 0;
                    has_name = !name_trunc;
                } else if (!key_trunc && strcmp(key, "browser_download_url") == 0) {
                    if (!j_string(c, url, sizeof(url), &url_trunc)) return 0;
                    has_url = !url_trunc;
                } else if (!key_trunc && strcmp(key, "digest") == 0) {
                    j_ws(c);
                    if (j_peek(c, 'n')) {
                        if (!j_literal(c, "null")) return 0;
                        digest[0] = '\0';
                        digest_trunc = 0;
                    } else {
                        if (!j_string(c, digest, sizeof(digest), &digest_trunc)) return 0;
                        if (digest_trunc) digest[0] = '\0';
                    }
                } else {
                    if (!j_skip_value(c)) return 0;
                }
                if (j_peek(c, ',')) { c->p++; continue; }
                if (j_expect(c, '}')) break;
                return 0;
            }
        } else {
            c->p++;
        }
        if (has_name && has_url) release_set_asset(out, name, url, digest);
        c->depth--;
        if (j_peek(c, ',')) { c->p++; continue; }
        if (j_expect(c, ']')) { c->depth--; return 1; }
        return 0;
    }
}

int psn_ota_parse_release_json(const char *json, size_t len, psn_ota_release_t *out) {
    if (!json || !out) return -1;
    memset(out, 0, sizeof(*out));
    json_ctx_t c;
    c.p = json;
    c.end = json + len;
    c.depth = 0;
    if (!j_expect(&c, '{')) return -1;
    if (j_peek(&c, '}')) return -1;
    for (;;) {
        char key[64];
        int key_trunc = 0;
        if (!j_string(&c, key, sizeof(key), &key_trunc)) return -1;
        if (!j_expect(&c, ':')) return -1;
        if (!key_trunc && strcmp(key, "tag_name") == 0) {
            int trunc = 0;
            if (!j_string(&c, out->tag, sizeof(out->tag), &trunc) || trunc) return -1;
        } else if (!key_trunc && strcmp(key, "html_url") == 0) {
            int trunc = 0;
            j_ws(&c);
            if (j_peek(&c, 'n')) {
                if (!j_literal(&c, "null")) return -1;
            } else {
                if (!j_string(&c, out->html_url, sizeof(out->html_url), &trunc)) return -1;
                if (trunc) out->html_url[0] = '\0';
            }
        } else if (!key_trunc && strcmp(key, "body") == 0) {
            j_ws(&c);
            if (j_peek(&c, 'n')) {
                if (!j_literal(&c, "null")) return -1;
                out->notes[0] = '\0';
            } else {
                int trunc = 0;
                if (!j_string(&c, out->notes, sizeof(out->notes), &trunc)) return -1;
                out->notes_truncated = trunc;
            }
        } else if (!key_trunc && strcmp(key, "assets") == 0) {
            if (!parse_assets_array(&c, out)) return -1;
        } else {
            if (!j_skip_value(&c)) return -1;
        }
        if (j_peek(&c, ',')) { c.p++; continue; }
        if (j_expect(&c, '}')) break;
        return -1;
    }
    j_ws(&c);
    if (c.p != c.end) return -1;
    if (!valid_release_tag(out->tag)) return -1;
    if (out->html_url[0]) {
        static const char prefix[] = "https://github.com/PXVLOMUSIC/partylink-ps5/releases/tag/";
        if (strncmp(out->html_url, prefix, sizeof(prefix) - 1u) != 0) out->html_url[0] = '\0';
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* SHA256SUMS.txt parser                                                     */
/* ------------------------------------------------------------------------- */

int psn_ota_parse_sums(const char *text, size_t len, const char *filename, char out_hex[65]) {
    if (!text || !filename || !filename[0] || !out_hex) return 0;
    size_t fname_len = strlen(filename);
    int found = 0;
    char found_hex[65] = "";
    size_t pos = 0;
    while (pos < len) {
        size_t line_start = pos;
        while (pos < len && text[pos] != '\n') pos++;
        size_t line_end = pos;
        if (pos < len && text[pos] == '\n') pos++;
        if (line_end > line_start && text[line_end - 1] == '\r') line_end--;
        const char *p = text + line_start;
        const char *end = text + line_end;
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        if (p >= end || *p == '#') continue;
        if ((size_t)(end - p) < 64u + 1u + fname_len) continue;
        char hex[65];
        memcpy(hex, p, 64);
        hex[64] = '\0';
        if (!psn_ota_hex_valid(hex)) continue;
        p += 64;
        if (p >= end || (*p != ' ' && *p != '\t')) continue;
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        if (p < end && *p == '*') p++;
        const char *fstart = p;
        const char *fend = end;
        while (fend > fstart && (fend[-1] == ' ' || fend[-1] == '\t')) fend--;
        if ((size_t)(fend - fstart) != fname_len || memcmp(fstart, filename, fname_len) != 0) continue;
        char norm[65];
        normalize_hex(hex, norm);
        if (found && !psn_ota_hex_equal(found_hex, norm)) return 0; /* conflicting entries */
        snprintf(found_hex, sizeof(found_hex), "%s", norm);
        found = 1;
    }
    if (!found) return 0;
    snprintf(out_hex, 65, "%s", found_hex);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Artifact verification and file installation                               */
/* ------------------------------------------------------------------------- */

int psn_ota_verify_file(const char *path, int require_elf, const char *expected_sha, size_t min_bytes) {
    if (!path || !expected_sha || !psn_ota_hex_valid(expected_sha)) return -4;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    if (st.st_size < 0 || (uint64_t)st.st_size < (uint64_t)min_bytes) return -2;
    if ((uint64_t)st.st_size > 32ULL * 1024ULL * 1024ULL) return -2;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    uint8_t magic[4] = {0, 0, 0, 0};
    ssize_t got = read(fd, magic, sizeof(magic));
    close(fd);
    if (got != (ssize_t)sizeof(magic)) return -5;
    int is_elf = (magic[0] == 0x7Fu && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F');
    int is_self = (magic[0] == 0x4Fu && magic[1] == 0x15u && magic[2] == 0x3Du && magic[3] == 0x1Du);
    if (require_elf) {
        if (!is_elf) return -3;
    } else {
        /* eboot.bin must be a signed PS5 SELF; an unsigned ELF will not launch. */
        if (!is_self) return -3;
    }
    char actual[65];
    if (psn_ota_sha256_file(path, actual) != 0) return -5;
    if (!psn_ota_hex_equal(actual, expected_sha)) return -4;
    return 0;
}

int psn_ota_copy_file(const char *src, const char *dst, unsigned mode) {
    if (!src || !dst) return -1;
    int in = open(src, O_RDONLY);
    if (in < 0) return -1;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, (mode_t)mode);
    if (out < 0) { close(in); return -1; }
    /* open() honors umask; force the intended mode for executable artifacts. */
    (void)fchmod(out, (mode_t)mode);
    uint8_t *buf = (uint8_t *)malloc(32768u);
    if (!buf) { close(in); close(out); (void)unlink(dst); return -1; }
    int rc = 0;
    for (;;) {
        ssize_t n = read(in, buf, 32768u);
        if (n < 0) {
            if (errno == EINTR) continue;
            rc = -1;
            break;
        }
        if (n == 0) break;
        size_t off = 0;
        while (off < (size_t)n) {
            ssize_t w = write(out, buf + off, (size_t)n - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                rc = -1;
                break;
            }
            if (w == 0) { rc = -1; break; }
            off += (size_t)w;
        }
        if (rc != 0) break;
    }
    free(buf);
    if (rc == 0 && fsync(out) != 0) rc = -1;
    if (close(out) != 0) rc = -1;
    if (close(in) != 0) rc = -1;
    if (rc != 0) (void)unlink(dst);
    return rc;
}

static void set_err(char *err, size_t cap, const char *msg) {
    if (err && cap) snprintf(err, cap, "%s", msg);
}

/*
 * Replace target with stage. Prefer an atomic overwrite rename; if the target
 * filesystem rejects rename-over-existing, move the old file aside first and
 * restore it if the replacement still fails.
 */
static int replace_file(const char *stage, const char *target) {
    if (rename(stage, target) == 0) return 0;
    char old_path[640];
    if (snprintf(old_path, sizeof(old_path), "%s.ota_old", target) >= (int)sizeof(old_path)) return -1;
    (void)unlink(old_path);
    if (rename(target, old_path) != 0) return -1;
    if (rename(stage, target) == 0) {
        (void)unlink(old_path);
        return 0;
    }
    (void)rename(old_path, target);
    return -1;
}

static unsigned file_mode_or(const char *path, unsigned fallback) {
    struct stat st;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
        unsigned mode = (unsigned)(st.st_mode & 0777u);
        if (mode != 0) return mode;
    }
    return fallback;
}

static int restore_from_backup(const char *backup, const char *target, unsigned mode) {
    char temp[640];
    if (snprintf(temp, sizeof(temp), "%s.ota_restore", target) >= (int)sizeof(temp)) return -1;
    (void)unlink(temp);
    if (psn_ota_copy_file(backup, temp, mode) != 0) return -1;
    if (replace_file(temp, target) != 0) {
        (void)unlink(temp);
        return -1;
    }
    return 0;
}

int psn_ota_swap_files(const char *staged_eboot, const char *target_eboot,
                       const char *staged_elf, const char *target_elf,
                       char *err, size_t err_cap) {
    set_err(err, err_cap, "");
    if (!staged_eboot || !target_eboot || !staged_elf || !target_elf) {
        set_err(err, err_cap, "Rutas de actualización inválidas.");
        return -1;
    }
    if (access(staged_eboot, R_OK) != 0 || access(staged_elf, R_OK) != 0 ||
        access(target_eboot, F_OK) != 0 || access(target_elf, F_OK) != 0) {
        set_err(err, err_cap, "Faltan archivos para instalar la actualización.");
        return -1;
    }
    char bak_eboot[512], bak_elf[512];
    if (snprintf(bak_eboot, sizeof(bak_eboot), "%s.ota_bak", target_eboot) >= (int)sizeof(bak_eboot) ||
        snprintf(bak_elf, sizeof(bak_elf), "%s.ota_bak", target_elf) >= (int)sizeof(bak_elf)) {
        set_err(err, err_cap, "Ruta de respaldo demasiado larga.");
        return -1;
    }
    unsigned eboot_mode = file_mode_or(target_eboot, 0755u);
    unsigned elf_mode = file_mode_or(target_elf, 0755u);
    (void)unlink(bak_eboot);
    (void)unlink(bak_elf);
    if (psn_ota_copy_file(target_eboot, bak_eboot, eboot_mode) != 0) {
        set_err(err, err_cap, "No se pudo respaldar eboot.bin.");
        return -1;
    }
    if (psn_ota_copy_file(target_elf, bak_elf, elf_mode) != 0) {
        (void)unlink(bak_eboot);
        set_err(err, err_cap, "No se pudo respaldar partylink.elf.");
        return -1;
    }
    if (replace_file(staged_eboot, target_eboot) != 0) {
        int restored = 1;
        if (access(target_eboot, F_OK) != 0) {
            restored = (restore_from_backup(bak_eboot, target_eboot, eboot_mode) == 0);
        }
        if (restored) (void)unlink(bak_eboot);
        (void)unlink(bak_elf);
        set_err(err, err_cap, "No se pudo reemplazar eboot.bin.");
        return -1;
    }
    if (replace_file(staged_elf, target_elf) != 0) {
        int restored_eboot = (restore_from_backup(bak_eboot, target_eboot, eboot_mode) == 0);
        if (restored_eboot) {
            (void)unlink(bak_eboot);
        }
        if (access(target_elf, F_OK) != 0) {
            if (restore_from_backup(bak_elf, target_elf, elf_mode) == 0) {
                (void)unlink(bak_elf);
            }
        } else {
            (void)unlink(bak_elf);
        }
        set_err(err, err_cap, "No se pudo reemplazar partylink.elf.");
        return -1;
    }
    (void)unlink(bak_eboot);
    (void)unlink(bak_elf);
    return 0;
}
