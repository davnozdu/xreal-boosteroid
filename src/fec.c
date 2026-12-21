#include "fec.h"

#include <stdlib.h>
#include <string.h>

static uint8_t g_gf_exp[512];
static uint8_t g_gf_log[256];
static bool g_gf_ready = false;

static void gf_init(void) {
    if (g_gf_ready) return;
    uint16_t v = 1;
    for (int e = 0; e < 255; e++) {
        g_gf_exp[e] = (uint8_t)v;
        g_gf_log[v] = (uint8_t)e;
        v <<= 1;
        if (v & 0x100U) v ^= 0x11dU;
    }
    for (int e = 255; e < 512; e++) g_gf_exp[e] = g_gf_exp[e - 255];
    g_gf_ready = true;
}

static inline uint8_t gf_mul(uint8_t a, uint8_t b) {
    if (!a || !b) return 0;
    return g_gf_exp[(unsigned)g_gf_log[a] + (unsigned)g_gf_log[b]];
}

static inline uint8_t gf_inv(uint8_t a) {
    if (!a) return 0;
    return g_gf_exp[255U - g_gf_log[a]];
}

static inline uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static bool invert_gf_matrix(uint8_t *mat, size_t n, uint8_t *inv) {
    memset(inv, 0, n * n);
    for (size_t r = 0; r < n; r++) inv[r * n + r] = 1;

    for (size_t col = 0; col < n; col++) {
        size_t pivot = col;
        while (pivot < n && mat[pivot * n + col] == 0) pivot++;
        if (pivot == n) return false;
        if (pivot != col) {
            for (size_t k = 0; k < n; k++) {
                uint8_t t = mat[col * n + k];
                mat[col * n + k] = mat[pivot * n + k];
                mat[pivot * n + k] = t;
                t = inv[col * n + k];
                inv[col * n + k] = inv[pivot * n + k];
                inv[pivot * n + k] = t;
            }
        }
        uint8_t scale = gf_inv(mat[col * n + col]);
        for (size_t k = 0; k < n; k++) {
            mat[col * n + k] = gf_mul(mat[col * n + k], scale);
            inv[col * n + k] = gf_mul(inv[col * n + k], scale);
        }
        for (size_t row = 0; row < n; row++) {
            if (row == col) continue;
            uint8_t factor = mat[row * n + col];
            if (!factor) continue;
            for (size_t k = 0; k < n; k++) {
                mat[row * n + k] ^= gf_mul(factor, mat[col * n + k]);
                inv[row * n + k] ^= gf_mul(factor, inv[col * n + k]);
            }
        }
    }
    return true;
}

static void group_clear(struct fec_group *g) {
    free(g->shards);
    free(g->received);
    memset(g, 0, sizeof(*g));
}

void fec_init(struct fec_ctx *ctx) {
    gf_init();
    memset(ctx, 0, sizeof(*ctx));
    mbedtls_aes_init(&ctx->aes_dec);
}

void fec_free(struct fec_ctx *ctx) {
    if (!ctx) return;
    for (int i = 0; i < BSTR_MAX_GROUPS; i++) group_clear(&ctx->groups[i]);
    mbedtls_aes_free(&ctx->aes_dec);
    memset(ctx, 0, sizeof(*ctx));
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool fec_set_hex_key(struct fec_ctx *ctx, const char *hex_key) {
    if (!ctx || !hex_key) return false;
    size_t slen = strlen(hex_key);
    if (slen == 0 || (slen & 1) != 0) return false;
    size_t klen = slen / 2;
    if (klen != 16 && klen != 24 && klen != 32) return false;
    uint8_t raw[32];
    for (size_t i = 0; i < klen; i++) {
        int hi = hex_nibble(hex_key[i * 2]);
        int lo = hex_nibble(hex_key[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        raw[i] = (uint8_t)((hi << 4) | lo);
    }
    if (mbedtls_aes_setkey_dec(&ctx->aes_dec, raw, (unsigned)(klen * 8)) != 0) return false;
    memcpy(ctx->key, raw, klen);
    ctx->key_len = klen;
    ctx->has_key = true;
    return true;
}

void fec_build_iv(uint16_t group_id, uint16_t shard_idx, uint8_t iv[16]) {
    memset(iv, 0, 16);
    iv[6] = (uint8_t)(group_id & 0xff);
    iv[7] = (uint8_t)(group_id >> 8);
    iv[14] = (uint8_t)(shard_idx & 0xff);
    iv[15] = (uint8_t)(shard_idx >> 8);
}

void fec_encode_parity_shard(const uint8_t *data_shards, uint16_t data_count,
                             uint16_t parity_count, uint16_t parity_row, uint8_t *out_shard) {
    gf_init();
    memset(out_shard, 0, BSTR_SHARD_SIZE);
    for (uint16_t col = 0; col < data_count; col++) {
        uint8_t denom = (uint8_t)((parity_count + col) ^ parity_row);
        uint8_t coeff = gf_inv(denom);
        const uint8_t *src = data_shards + (size_t)col * BSTR_SHARD_SIZE;
        for (size_t b = 0; b < BSTR_SHARD_SIZE; b++) {
            out_shard[b] ^= gf_mul(coeff, src[b]);
        }
    }
}

static bool group_all_data_present(const struct fec_group *g) {
    for (uint16_t i = 0; i < g->data_packets; i++) {
        if (!g->received[i]) return false;
    }
    return true;
}

static bool recover_group(struct fec_ctx *ctx, struct fec_group *g) {
    size_t dc = g->data_packets;
    size_t tc = g->total_packets;
    if (dc == 0 || tc <= dc || g->received_count < dc) return false;

    uint16_t avail[BSTR_MAX_SHARDS];
    size_t found = 0;
    for (size_t i = 0; i < tc && found < dc; i++) {
        if (g->received[i]) avail[found++] = (uint16_t)i;
    }
    if (found != dc) return false;

    uint8_t *mat = calloc(dc * dc, 1);
    uint8_t *inv = malloc(dc * dc);
    if (!mat || !inv) {
        free(mat);
        free(inv);
        return false;
    }

    size_t pc = tc - dc;
    for (size_t row = 0; row < dc; row++) {
        size_t sh = avail[row];
        if (sh < dc) {
            mat[row * dc + sh] = 1;
        } else {
            size_t prow = sh - dc;
            for (size_t col = 0; col < dc; col++) {
                uint8_t denom = (uint8_t)((pc + col) ^ prow);
                if (!denom) { free(mat); free(inv); return false; }
                mat[row * dc + col] = gf_inv(denom);
            }
        }
    }

    bool ok = invert_gf_matrix(mat, dc, inv);
    free(mat);
    if (!ok) {
        free(inv);
        return false;
    }

    for (size_t missing = 0; missing < dc; missing++) {
        if (g->received[missing]) continue;
        uint8_t *dst = g->shards + missing * BSTR_SHARD_SIZE;
        memset(dst, 0, BSTR_SHARD_SIZE);
        for (size_t s = 0; s < dc; s++) {
            uint8_t coeff = inv[missing * dc + s];
            if (!coeff) continue;
            const uint8_t *src = g->shards + (size_t)avail[s] * BSTR_SHARD_SIZE;
            if (coeff == 1) {
                for (size_t b = 0; b < BSTR_SHARD_SIZE; b++) dst[b] ^= src[b];
            } else {
                for (size_t b = 0; b < BSTR_SHARD_SIZE; b++) dst[b] ^= gf_mul(coeff, src[b]);
            }
        }
        g->received[missing] = 1;
        ctx->fec_recovered++;
    }
    free(inv);
    return group_all_data_present(g);
}

static size_t decrypt_group(struct fec_ctx *ctx, const struct fec_group *g, uint8_t **out_au) {
    size_t total_plain = 0;
    uint16_t lens[BSTR_MAX_SHARDS];
    for (uint16_t i = 0; i < g->data_packets; i++) {
        const uint8_t *sh = g->shards + (size_t)i * BSTR_SHARD_SIZE;
        uint16_t plen = read_le16(sh);
        if (plen > BSTR_CIPHER_SIZE) return 0;
        lens[i] = plen;
        total_plain += plen;
    }
    if (total_plain == 0) return 0;

    uint8_t *au = malloc(total_plain);
    if (!au) return 0;

    uint8_t scratch[BSTR_CIPHER_SIZE];
    size_t pos = 0;
    for (uint16_t i = 0; i < g->data_packets; i++) {
        const uint8_t *sh = g->shards + (size_t)i * BSTR_SHARD_SIZE;
        uint8_t iv[16];
        fec_build_iv(g->id, i, iv);
        if (mbedtls_aes_crypt_cbc(&ctx->aes_dec, MBEDTLS_AES_DECRYPT,
                                  BSTR_CIPHER_SIZE, iv, sh + 2, scratch) != 0) {
            free(au);
            return 0;
        }
        if (i == 0 && (lens[0] < 4 || scratch[0] != 0 || scratch[1] != 0 ||
                       (scratch[2] != 0 && scratch[2] != 1))) {
            free(au);
            return 0;
        }
        memcpy(au + pos, scratch, lens[i]);
        pos += lens[i];
    }
    *out_au = au;
    return total_plain;
}

size_t fec_feed_video(struct fec_ctx *ctx, const uint8_t *pkt, size_t len, uint8_t **out_au) {
    *out_au = NULL;
    if (!ctx || !pkt || len != BSTR_PKT_SIZE) return 0;
    uint16_t gid = read_le16(pkt + 2);
    uint16_t idx = read_le16(pkt + 4);
    uint16_t dc = read_le16(pkt + 6);
    uint16_t tc = read_le16(pkt + 8);
    if (dc == 0 || tc < dc || tc > BSTR_MAX_SHARDS || idx >= tc) return 0;

    struct fec_group *g = NULL;
    int free_slot = -1;
    int oldest_slot = 0;
    for (int i = 0; i < BSTR_MAX_GROUPS; i++) {
        if (ctx->groups[i].active) {
            if (ctx->groups[i].id == gid) { g = &ctx->groups[i]; break; }
            if (ctx->groups[i].seq_order < ctx->groups[oldest_slot].seq_order) oldest_slot = i;
        } else if (free_slot < 0) {
            free_slot = i;
        }
    }

    if (!g) {
        int slot = free_slot >= 0 ? free_slot : oldest_slot;
        if (ctx->groups[slot].active) {
            group_clear(&ctx->groups[slot]);
            ctx->groups_dropped++;
        }
        g = &ctx->groups[slot];
    } else if (g->data_packets != dc || g->total_packets != tc) {
        group_clear(g);
    }

    if (!g->active) {
        g->shards = malloc((size_t)tc * BSTR_SHARD_SIZE);
        g->received = calloc(tc, 1);
        if (!g->shards || !g->received) {
            group_clear(g);
            return 0;
        }
        g->active = true;
        g->id = gid;
        g->data_packets = dc;
        g->total_packets = tc;
        g->seq_order = ++ctx->next_order;
    }

    if (!g->received[idx]) {
        memcpy(g->shards + (size_t)idx * BSTR_SHARD_SIZE, pkt + BSTR_HDR_SIZE, BSTR_SHARD_SIZE);
        g->received[idx] = 1;
        g->received_count++;
    }

    bool all_orig = group_all_data_present(g);
    if ((!all_orig && g->received_count < g->data_packets) || !ctx->has_key) {
        return 0;
    }

    size_t out_len = 0;
    if (all_orig || recover_group(ctx, g)) {
        out_len = decrypt_group(ctx, g, out_au);
        if (out_len > 0) ctx->frames_assembled++;
    } else {
        ctx->groups_dropped++;
    }
    group_clear(g);
    return out_len;
}

const uint8_t *rtp_parse_audio_opus(const uint8_t *pkt, size_t len, size_t *out_len, uint16_t *out_seq) {
    if (!pkt || len < 12) return NULL;
    if ((pkt[0] & 0xc0U) != 0x80U) return NULL;
    if ((pkt[1] & 0x7fU) != 97U) return NULL;

    size_t csrc = pkt[0] & 0x0fU;
    bool ext = (pkt[0] & 0x10U) != 0;
    bool pad = (pkt[0] & 0x20U) != 0;
    uint16_t seq = (uint16_t)(((uint16_t)pkt[2] << 8) | pkt[3]);
    size_t off = 12 + csrc * 4;
    if (ext) {
        if (off + 4 > len) return NULL;
        size_t words = (size_t)(((uint16_t)pkt[off + 2] << 8) | pkt[off + 3]);
        off += 4 + words * 4;
    }
    size_t end = len;
    if (pad && end > off) {
        size_t pad_bytes = pkt[end - 1];
        if (pad_bytes <= end - off) end -= pad_bytes;
    }
    if (off >= end) return NULL;
    if (out_len) *out_len = end - off;
    if (out_seq) *out_seq = seq;
    return pkt + off;
}
