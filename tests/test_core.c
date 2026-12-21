#include "annexb.h"
#include "fec.h"
#include "input.h"
#include "json.h"
#include "ws.h"

#include <mbedtls/aes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void test_json(void) {
    const char *raw = "{\"type\":\"queues\",\"action\":\"start\",\"value\":{\"appId\":101,"
                      "\"sessionToken\":\"tok_abc\\u0031\",\"position\":\"3\"}}";
    char buf[128];
    CHECK(json_get_string(raw, "type", buf, sizeof(buf)) && strcmp(buf, "queues") == 0);
    CHECK(json_find_string(raw, "sessionToken", buf, sizeof(buf)) && strcmp(buf, "tok_abc1") == 0);
    int64_t app_id = 0, pos = 0;
    CHECK(json_find_int(raw, "appId", &app_id) && app_id == 101);
    CHECK(json_find_int(raw, "position", &pos) && pos == 3);

    char esc[64];
    json_escape("a\"b\\c\nd", esc, sizeof(esc));
    CHECK(strcmp(esc, "a\\\"b\\\\c\\nd") == 0);
    puts("[PASS] test_json");
}

static void test_fec_aes_recovery(void) {
    const char *hex_key = "00112233445566778899aabbccddeeff";
    struct fec_ctx ctx;
    fec_init(&ctx);
    CHECK(fec_set_hex_key(&ctx, hex_key));

    /* Synthetic 5000-byte Annex B H.264 IDR spanning 4 data + 2 parity shards */
    uint8_t plain[5000];
    plain[0] = 0; plain[1] = 0; plain[2] = 0; plain[3] = 1; plain[4] = 0x65;
    for (size_t i = 5; i < sizeof(plain); i++) plain[i] = (uint8_t)((i * 31 + 7) & 0xff);

    const uint16_t gid = 4321, dc = 4, pc = 2, tc = 6;
    uint8_t data_shards[4 * BSTR_SHARD_SIZE];
    memset(data_shards, 0, sizeof(data_shards));

    mbedtls_aes_context aes_enc;
    mbedtls_aes_init(&aes_enc);
    CHECK(mbedtls_aes_setkey_enc(&aes_enc, ctx.key, 128) == 0);

    size_t off = 0;
    for (uint16_t i = 0; i < dc; i++) {
        size_t chunk_len = sizeof(plain) - off;
        if (chunk_len > BSTR_CIPHER_SIZE) chunk_len = BSTR_CIPHER_SIZE;
        uint8_t padded[BSTR_CIPHER_SIZE] = {0};
        memcpy(padded, plain + off, chunk_len);
        off += chunk_len;

        uint8_t iv[16];
        fec_build_iv(gid, i, iv);
        uint8_t *sh = data_shards + (size_t)i * BSTR_SHARD_SIZE;
        sh[0] = (uint8_t)(chunk_len & 0xff);
        sh[1] = (uint8_t)(chunk_len >> 8);
        CHECK(mbedtls_aes_crypt_cbc(&aes_enc, MBEDTLS_AES_ENCRYPT, BSTR_CIPHER_SIZE, iv, padded, sh + 2) == 0);
    }
    mbedtls_aes_free(&aes_enc);

    uint8_t all_shards[6 * BSTR_SHARD_SIZE];
    memcpy(all_shards, data_shards, sizeof(data_shards));
    for (uint16_t p = 0; p < pc; p++) {
        fec_encode_parity_shard(data_shards, dc, pc, p, all_shards + (size_t)(dc + p) * BSTR_SHARD_SIZE);
    }

    /* Drop data shards 0 and 2; deliver 1, 3, 4 (parity 0), 5 (parity 1) */
    const uint16_t deliver[4] = {1, 3, 4, 5};
    uint8_t *recovered = NULL;
    size_t rec_len = 0;
    for (int k = 0; k < 4; k++) {
        uint16_t idx = deliver[k];
        uint8_t pkt[BSTR_PKT_SIZE] = {0};
        pkt[2] = (uint8_t)(gid & 0xff); pkt[3] = (uint8_t)(gid >> 8);
        pkt[4] = (uint8_t)(idx & 0xff); pkt[5] = (uint8_t)(idx >> 8);
        pkt[6] = (uint8_t)(dc & 0xff);  pkt[7] = (uint8_t)(dc >> 8);
        pkt[8] = (uint8_t)(tc & 0xff);  pkt[9] = (uint8_t)(tc >> 8);
        memcpy(pkt + BSTR_HDR_SIZE, all_shards + (size_t)idx * BSTR_SHARD_SIZE, BSTR_SHARD_SIZE);
        uint8_t *au = NULL;
        size_t n = fec_feed_video(&ctx, pkt, sizeof(pkt), &au);
        if (n > 0) { recovered = au; rec_len = n; }
    }
    CHECK(recovered != NULL);
    CHECK(rec_len == sizeof(plain));
    CHECK(memcmp(recovered, plain, sizeof(plain)) == 0);
    CHECK(ctx.fec_recovered == 2);
    free(recovered);
    fec_free(&ctx);
    puts("[PASS] test_fec_aes_recovery");
}

static void test_rtp_audio(void) {
    uint8_t pkt[12 + 4 + 8 + 5 + 2] = {0};
    pkt[0] = 0x80 | 0x20 | 0x10 | 0x01; /* V=2, P=1, X=1, CC=1 */
    pkt[1] = 97;
    pkt[2] = 0x12; pkt[3] = 0x34;
    pkt[18] = 0; pkt[19] = 1; /* 1 ext word */
    for (int i = 0; i < 5; i++) pkt[24 + i] = (uint8_t)(0xA0 + i);
    pkt[sizeof(pkt) - 1] = 2; /* 2 bytes padding */

    size_t olen = 0;
    uint16_t seq = 0;
    const uint8_t *opus = rtp_parse_audio_opus(pkt, sizeof(pkt), &olen, &seq);
    CHECK(opus != NULL && olen == 5 && seq == 0x1234 && opus[0] == 0xA0);
    puts("[PASS] test_rtp_audio");
}

static void test_annexb(void) {
    struct annexb_state st;
    annexb_init(&st);

    const uint8_t sps_pps[] = {0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1e, 0, 0, 0, 1, 0x68, 0xce, 0x3c, 0x80};
    struct annexb_frame f0;
    CHECK(annexb_process_h264(&st, sps_pps, sizeof(sps_pps), &f0));
    CHECK(!f0.sps_changed && st.sps_len == 8 && st.pps_len == 8);
    free(f0.data);

    const uint8_t idr[] = {0, 0, 0, 1, 0x65, 0x88, 0x11, 0x22};
    struct annexb_frame f1;
    CHECK(annexb_process_h264(&st, idr, sizeof(idr), &f1));
    CHECK(f1.keyframe && f1.len == sizeof(sps_pps) + sizeof(idr) + 6);
    CHECK(f1.data[f1.len - 2] == 0x09 && f1.data[f1.len - 1] == 0x10);
    free(f1.data);

    const uint8_t sps2[] = {0, 0, 0, 1, 0x67, 0x64, 0x00, 0x28};
    struct annexb_frame f2;
    CHECK(annexb_process_h264(&st, sps2, sizeof(sps2), &f2));
    CHECK(f2.sps_changed);
    free(f2.data);

    annexb_free(&st);
    puts("[PASS] test_annexb");
}

static void count_cb(const char *json, void *user) {
    (void)json;
    (*(int *)user)++;
}

static void test_input(void) {
    struct input_ctx in;
    memset(&in, 0, sizeof(in));
    in.js_fd = in.udp_fd = -1;
    in.cur.l2 = in.cur.r2 = in.prev.l2 = in.prev.r2 = -32767;

    int cnt = 0;
    CHECK(input_diff_emit(&in, 5, count_cb, &cnt) > 10);
    cnt = 0;
    CHECK(input_diff_emit(&in, 5, count_cb, &cnt) == 0);

    uint8_t xpad[21] = {0};
    memcpy(xpad, "XPAD", 4);
    xpad[4] = 1; /* BTN_A */
    xpad[8] = 0x00; xpad[9] = 0x40; /* lx = 16384 */
    xpad[16] = 0x01; xpad[17] = 0x80; /* l2 = -32767 */
    xpad[18] = 0x01; xpad[19] = 0x80; /* r2 = -32767 */
    xpad[20] = 3; /* UP+RIGHT */
    CHECK(input_parse_xpad(xpad, sizeof(xpad), &in.cur));
    cnt = 0;
    CHECK(input_diff_emit(&in, 5, count_cb, &cnt) == 3 && cnt == 3);
    puts("[PASS] test_input");
}

int main(void) {
    test_json();
    test_fec_aes_recovery();
    test_rtp_audio();
    test_annexb();
    test_input();
    puts("ALL C CORE TESTS PASSED!");
    return 0;
}
