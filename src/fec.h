#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <mbedtls/aes.h>

enum {
    BSTR_PKT_SIZE = 1420,
    BSTR_HDR_SIZE = 10,
    BSTR_SHARD_SIZE = 1410,
    BSTR_CIPHER_SIZE = 1408,
    BSTR_MAX_GROUPS = 8,
    BSTR_MAX_SHARDS = 255
};

struct fec_group {
    bool active;
    uint16_t id;
    uint16_t data_packets;
    uint16_t total_packets;
    uint16_t received_count;
    uint64_t seq_order;
    uint8_t *shards;      /* total_packets * BSTR_SHARD_SIZE */
    uint8_t *received;    /* total_packets bytes (0/1) */
};

struct fec_ctx {
    struct fec_group groups[BSTR_MAX_GROUPS];
    uint64_t next_order;
    uint8_t key[32];
    size_t key_len;
    bool has_key;
    mbedtls_aes_context aes_dec;
    uint64_t frames_assembled;
    uint64_t fec_recovered;
    uint64_t groups_dropped;
};

void fec_init(struct fec_ctx *ctx);
void fec_free(struct fec_ctx *ctx);
bool fec_set_hex_key(struct fec_ctx *ctx, const char *hex_key);

/* Feeds one 1420-byte UDP packet. If a full Access Unit is recovered & decrypted,
 * allocates *out_au (caller must free) and returns its byte length (>0); else returns 0. */
size_t fec_feed_video(struct fec_ctx *ctx, const uint8_t *pkt, size_t len, uint8_t **out_au);

/* Helper for unit tests: computes Cauchy GF(2^8) parity shard matching Boosteroid. */
void fec_encode_parity_shard(const uint8_t *data_shards, uint16_t data_count,
                             uint16_t parity_count, uint16_t parity_row, uint8_t *out_shard);

/* Helper for IV construction (group_id LE @ [6..7], shard_idx LE @ [14..15]). */
void fec_build_iv(uint16_t group_id, uint16_t shard_idx, uint8_t iv[16]);

/* Parses RTP v2 PT=97 Opus audio packet. Returns payload pointer and sets *out_len, *out_seq. */
const uint8_t *rtp_parse_audio_opus(const uint8_t *pkt, size_t len, size_t *out_len, uint16_t *out_seq);
