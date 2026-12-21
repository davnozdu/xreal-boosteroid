#include "annexb.h"

#include <stdlib.h>
#include <string.h>

static const uint8_t H264_AUD[6] = {0x00, 0x00, 0x00, 0x01, 0x09, 0x10};

void annexb_init(struct annexb_state *st) {
    memset(st, 0, sizeof(*st));
}

void annexb_free(struct annexb_state *st) {
    if (!st) return;
    free(st->sps);
    free(st->pps);
    memset(st, 0, sizeof(*st));
}

static int find_sc(const uint8_t *buf, size_t from, size_t len, size_t *sc_len) {
    for (size_t i = from; i + 3 <= len; i++) {
        if (buf[i] == 0 && buf[i + 1] == 0) {
            if (buf[i + 2] == 1) { *sc_len = 3; return (int)i; }
            if (i + 3 < len && buf[i + 2] == 0 && buf[i + 3] == 1) { *sc_len = 4; return (int)i; }
        }
    }
    return -1;
}

static uint64_t fnv1a_hash(const uint8_t *data, size_t len) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < len; i++) {
        h = (h ^ data[i]) * UINT64_C(1099511628211);
    }
    return h ? h : 1;
}

bool annexb_process_h264(struct annexb_state *st, const uint8_t *au, size_t len,
                         struct annexb_frame *out) {
    memset(out, 0, sizeof(*out));
    if (!st || !au || len < 4) return false;

    bool has_sps = false, has_pps = false, is_idr = false, ends_with_aud = false;
    bool sps_changed = false;

    size_t sc_len = 0;
    int pos = find_sc(au, 0, len, &sc_len);
    while (pos >= 0 && (size_t)pos < len) {
        size_t nal_start = (size_t)pos + sc_len;
        size_t next_sc_len = 0;
        int next = find_sc(au, nal_start, len, &next_sc_len);
        size_t nal_end = next >= 0 ? (size_t)next : len;
        if (nal_start < nal_end) {
            uint8_t ntype = au[nal_start] & 0x1fU;
            if (ntype == 7) {
                has_sps = true;
                uint64_t sig = fnv1a_hash(au + nal_start, nal_end - nal_start);
                if (st->sps_sig && sig != st->sps_sig) sps_changed = true;
                st->sps_sig = sig;
                size_t slen = nal_end - (size_t)pos;
                uint8_t *copy = malloc(slen);
                if (copy) {
                    memcpy(copy, au + pos, slen);
                    free(st->sps);
                    st->sps = copy;
                    st->sps_len = slen;
                }
            } else if (ntype == 8) {
                has_pps = true;
                size_t plen = nal_end - (size_t)pos;
                uint8_t *copy = malloc(plen);
                if (copy) {
                    memcpy(copy, au + pos, plen);
                    free(st->pps);
                    st->pps = copy;
                    st->pps_len = plen;
                }
            } else if (ntype == 5) {
                is_idr = true;
            }
            ends_with_aud = (ntype == 9 && next < 0);
        }
        pos = next;
        sc_len = next_sc_len;
    }

    bool prepend = is_idr && (!has_sps || !has_pps) && st->sps && st->pps;
    bool append_aud = !ends_with_aud;
    size_t total = len + (prepend ? st->sps_len + st->pps_len : 0) + (append_aud ? sizeof(H264_AUD) : 0);
    uint8_t *buf = malloc(total);
    if (!buf) return false;

    size_t p = 0;
    if (prepend) {
        memcpy(buf + p, st->sps, st->sps_len); p += st->sps_len;
        memcpy(buf + p, st->pps, st->pps_len); p += st->pps_len;
    }
    memcpy(buf + p, au, len); p += len;
    if (append_aud) {
        memcpy(buf + p, H264_AUD, sizeof(H264_AUD));
    }

    out->data = buf;
    out->len = total;
    out->keyframe = is_idr;
    out->sps_changed = sps_changed;
    return true;
}
