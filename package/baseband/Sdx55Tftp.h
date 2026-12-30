/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Minimal QRTR TFTP server (service 0x1000, versions 1 & 3) for SDX55M on enuma.
 * Wire format aligned with Kerfand-UniXNU-fuxi/package/baseband/fuxi_tftp.h (BSD-2-Clause).
 *
 * HARD SAFETY INVARIANT:
 * - /readonly/ maps strictly READ-ONLY to modem_a FAT16 (/image/...).
 * - /readwrite/ is served strictly in volatile RAM (ZERO UFS writes ever).
 */
#ifndef ENUMA_SDX55_TFTP_H
#define ENUMA_SDX55_TFTP_H

#include <stdint.h>
#include <string.h>

#define SDX55_TFTP_SERVICE           0x1000u
#define SDX55_TFTP_VERSION_V1        1u
#define SDX55_TFTP_VERSION_V3        3u
#define SDX55_TFTP_PORT_V1           0x4003u
#define SDX55_TFTP_PORT_V3           0x4004u
#define SDX55_TFTP_XFER_PORT_BASE    0x4011u /* avoids 0x4010 (RMTFS) & 0x4020.. (probes) */
#define SDX55_TFTP_SLOTS             4u

#define SDX55_TFTP_OP_RRQ            1u
#define SDX55_TFTP_OP_WRQ            2u
#define SDX55_TFTP_OP_DATA           3u
#define SDX55_TFTP_OP_ACK            4u
#define SDX55_TFTP_OP_ERROR          5u
#define SDX55_TFTP_OP_OACK           6u

#define SDX55_TFTP_ENOENT            1u
#define SDX55_TFTP_EACCESS           2u
#define SDX55_TFTP_DEFAULT_BLKSIZE   512u
#define SDX55_TFTP_PACKET_BLKSIZE    2048u /* fits cleanly inside 4096 B IPCR TX/RX buffer */

struct sdx55_tftp_ops {
    int (*open_ro)(void *ctx, const char *path, uint32_t path_len, void **out_handle, uint64_t *out_size);
    int (*read_ro)(void *ctx, void *handle, uint64_t offset, uint8_t *dst, uint32_t len);
    void (*close_ro)(void *ctx, void *handle);
    void (*store_ram)(void *ctx, const char *path, uint32_t path_len, uint64_t offset, const uint8_t *src, uint32_t len);
    int (*send)(void *ctx, uint32_t src_port, uint32_t dst_node, uint32_t dst_port, const uint8_t *buf, uint32_t len);
};

struct sdx55_tftp_xfer {
    uint8_t used;
    uint8_t writer;
    uint8_t slot;
    uint32_t node;
    uint32_t port;
    uint32_t blksize;
    uint32_t wsize;
    uint32_t blocks;
    uint64_t seek;
    uint64_t limit;
    uint64_t written;
    uint16_t expected;
    void *handle;
    char name[192];
};

struct sdx55_tftp_state {
    struct sdx55_tftp_xfer xfer[SDX55_TFTP_SLOTS];
    uint8_t block[SDX55_TFTP_PACKET_BLKSIZE + 16u];
    uint8_t payload[SDX55_TFTP_PACKET_BLKSIZE];
    uint32_t reqs;
    uint32_t reads;
    uint32_t writes;
    uint32_t missing;
    uint32_t refused;
    uint32_t blocks_sent;
    uint32_t send_err;
};

struct sdx55_tftp_req {
    uint8_t opcode;
    uint8_t has_opts;
    uint8_t has_tsize;
    char path[192];
    uint32_t path_len;
    uint32_t blksize;
    uint32_t timeoutms;
    uint32_t wsize;
    uint64_t rsize;
    uint64_t seek;
};

static inline int sdx55_tftp_cstr(const uint8_t *p, uint32_t n, uint32_t at, const char **out, uint32_t *len)
{
    if (at >= n) return 0;
    uint32_t start = at;
    while (at < n && p[at]) at++;
    if (at >= n) return 0;
    *out = (const char *)(p + start);
    *len = at - start;
    return 1;
}

static inline int sdx55_tftp_parse(const uint8_t *p, uint32_t n, struct sdx55_tftp_req *r)
{
    if (!p || !r || n < 4u) return 0;
    memset(r, 0, sizeof(*r));
    r->blksize = SDX55_TFTP_DEFAULT_BLKSIZE;
    r->timeoutms = 1000u;
    r->wsize = 1u;
    if (p[1] >= SDX55_TFTP_OP_RRQ && p[1] <= SDX55_TFTP_OP_OACK) r->opcode = p[1];
    else if (p[0] >= SDX55_TFTP_OP_RRQ && p[0] <= SDX55_TFTP_OP_OACK && p[1] == 0u) r->opcode = p[0];
    else return 0;

    uint32_t at = 2u;
    const char *path = 0, *mode = 0;
    uint32_t plen = 0, mlen = 0;
    if (!sdx55_tftp_cstr(p, n, at, &path, &plen) || plen == 0u || plen >= sizeof(r->path)) return 0;
    memcpy(r->path, path, plen);
    r->path[plen] = '\0';
    r->path_len = plen;
    at += plen + 1u;

    if (!sdx55_tftp_cstr(p, n, at, &mode, &mlen) || mlen != 5u) return 0;
    for (uint32_t i = 0u; i < 5u; ++i) {
        if ((mode[i] | 0x20) != "octet"[i]) return 0;
    }
    at += mlen + 1u;

    while (at < n) {
        const char *k = 0, *v = 0;
        uint32_t kl = 0, vl = 0;
        if (!sdx55_tftp_cstr(p, n, at, &k, &kl)) return 0;
        at += kl + 1u;
        if (!sdx55_tftp_cstr(p, n, at, &v, &vl)) return 0;
        at += vl + 1u;
        r->has_opts = 1u;
        uint64_t num = 0;
        int ok = vl > 0u;
        for (uint32_t i = 0u; i < vl; ++i) {
            if (v[i] < '0' || v[i] > '9') { ok = 0; break; }
            num = num * 10u + (uint64_t)(v[i] - '0');
            if (num > 0xffffffffULL) { ok = 0; break; }
        }
        if (!ok) continue;
        if (kl == 7u && memcmp(k, "blksize", 7u) == 0 && num >= 8u && num <= 65464u) {
            r->blksize = (num > SDX55_TFTP_PACKET_BLKSIZE) ? SDX55_TFTP_PACKET_BLKSIZE : (uint32_t)num;
        } else if (kl == 9u && memcmp(k, "timeoutms", 9u) == 0 && num >= 1u && num <= 255000u) {
            r->timeoutms = (uint32_t)num;
        } else if (kl == 5u && memcmp(k, "tsize", 5u) == 0) {
            r->has_tsize = 1u;
        } else if (kl == 5u && memcmp(k, "rsize", 5u) == 0 && num >= 1u && num <= (100ULL << 20)) {
            r->rsize = num;
        } else if (kl == 5u && memcmp(k, "wsize", 5u) == 0 && num >= 1u && num <= 65535u) {
            r->wsize = 1u; /* window=1 keeps IPCR rings lossless */
        } else if (kl == 4u && memcmp(k, "seek", 4u) == 0) {
            r->seek = num;
        }
    }
    return 1;
}

static inline int sdx55_tftp_put_opt(uint8_t *out, uint32_t cap, uint32_t *at, const char *k, uint64_t val)
{
    uint32_t kl = (uint32_t)strlen(k);
    char d[24];
    uint32_t n = 0;
    do { d[n++] = (char)('0' + (val % 10u)); val /= 10u; } while (val);
    if (*at + kl + 1u + n + 1u > cap) return 0;
    memcpy(out + *at, k, kl); *at += kl; out[(*at)++] = 0;
    while (n) out[(*at)++] = (uint8_t)d[--n];
    out[(*at)++] = 0;
    return 1;
}

static inline uint32_t sdx55_tftp_oack(uint8_t *out, uint32_t cap, const struct sdx55_tftp_req *r, uint64_t sz)
{
    uint32_t at = 2u;
    out[0] = 0u; out[1] = SDX55_TFTP_OP_OACK;
    if (!sdx55_tftp_put_opt(out, cap, &at, "blksize", r->blksize)) return 0;
    if (!sdx55_tftp_put_opt(out, cap, &at, "timeoutms", r->timeoutms)) return 0;
    if (r->has_tsize && !sdx55_tftp_put_opt(out, cap, &at, "tsize", sz)) return 0;
    if (!sdx55_tftp_put_opt(out, cap, &at, "wsize", r->wsize)) return 0;
    if (r->rsize && !sdx55_tftp_put_opt(out, cap, &at, "rsize", r->rsize)) return 0;
    if (r->seek && !sdx55_tftp_put_opt(out, cap, &at, "seek", r->seek)) return 0;
    return at;
}

static inline uint32_t sdx55_tftp_ack(uint8_t *out, uint32_t cap, uint16_t blk)
{
    if (cap < 4u) return 0;
    out[0] = 0u; out[1] = SDX55_TFTP_OP_ACK;
    out[2] = (uint8_t)(blk >> 8); out[3] = (uint8_t)(blk & 0xFFu);
    return 4u;
}

static inline uint32_t sdx55_tftp_err(uint8_t *out, uint32_t cap, uint16_t code, const char *msg)
{
    uint32_t l = msg ? (uint32_t)strlen(msg) + 1u : 0u;
    if (cap < 4u + l) return 0;
    out[0] = 0u; out[1] = SDX55_TFTP_OP_ERROR;
    out[2] = (uint8_t)(code >> 8); out[3] = (uint8_t)(code & 0xFFu);
    if (l) memcpy(out + 4u, msg, l);
    return 4u + l;
}

static inline int sdx55_tftp_send_blk(struct sdx55_tftp_state *st, struct sdx55_tftp_xfer *t,
                                      const struct sdx55_tftp_ops *ops, void *ctx, uint32_t blk)
{
    uint64_t off = (uint64_t)(blk - 1u) * t->blksize;
    uint32_t n = (off >= t->limit) ? 0u : (uint32_t)((t->limit - off < t->blksize) ? (t->limit - off) : t->blksize);
    if (n > 0u && (!ops->read_ro || ops->read_ro(ctx, t->handle, t->seek + off, st->payload, n) != 0)) {
        return -1;
    }
    st->block[0] = 0u; st->block[1] = SDX55_TFTP_OP_DATA;
    st->block[2] = (uint8_t)((blk >> 8) & 0xFFu); st->block[3] = (uint8_t)(blk & 0xFFu);
    if (n > 0u) memcpy(st->block + 4u, st->payload, n);
    if (!ops->send || ops->send(ctx, SDX55_TFTP_XFER_PORT_BASE + t->slot, t->node, t->port, st->block, 4u + n) != 0) {
        st->send_err++;
        return -1;
    }
    st->blocks_sent++;
    return (n < t->blksize) ? 1 : 0;
}

static inline int sdx55_tftp_serve(struct sdx55_tftp_state *st, uint32_t dst_port,
                                   uint32_t src_node, uint32_t src_port,
                                   const uint8_t *body, uint32_t len,
                                   const struct sdx55_tftp_ops *ops, void *ctx)
{
    if (!st || !body || !ops) return 0;

    if (dst_port >= SDX55_TFTP_XFER_PORT_BASE &&
        dst_port < SDX55_TFTP_XFER_PORT_BASE + SDX55_TFTP_SLOTS) {
        unsigned slot = dst_port - SDX55_TFTP_XFER_PORT_BASE;
        struct sdx55_tftp_xfer *t = &st->xfer[slot];
        if (!t->used || t->node != src_node || len < 4u) return 0;
        uint8_t op = body[1] ? body[1] : body[0];
        uint16_t blk = (uint16_t)(((uint16_t)body[2] << 8) | body[3]);
        st->reqs++;
        if (op == SDX55_TFTP_OP_ACK) {
            if (t->writer) return 1;
            if ((uint32_t)blk >= t->blocks) {
                if (t->handle && ops->close_ro) ops->close_ro(ctx, t->handle);
                memset(t, 0, sizeof(*t));
                return 1;
            }
            (void)sdx55_tftp_send_blk(st, t, ops, ctx, (uint32_t)blk + 1u);
            return 1;
        }
        if (op == SDX55_TFTP_OP_DATA && t->writer) {
            if (blk != t->expected) return 1;
            t->expected++;
            uint32_t n = len - 4u;
            if (n > 0u && ops->store_ram) {
                ops->store_ram(ctx, t->name, (uint32_t)strlen(t->name), t->written, body + 4u, n);
            }
            t->written += n;
            uint8_t ack[8];
            uint32_t al = sdx55_tftp_ack(ack, sizeof(ack), blk);
            if (al && ops->send) (void)ops->send(ctx, dst_port, t->node, t->port, ack, al);
            if (n < t->blksize) memset(t, 0, sizeof(*t));
            return 1;
        }
        if (op == SDX55_TFTP_OP_ERROR) {
            if (t->handle && ops->close_ro) ops->close_ro(ctx, t->handle);
            memset(t, 0, sizeof(*t));
            return 1;
        }
        return 0;
    }

    if (dst_port != SDX55_TFTP_PORT_V1 && dst_port != SDX55_TFTP_PORT_V3) return 0;
    struct sdx55_tftp_req r;
    if (!sdx55_tftp_parse(body, len, &r)) { st->refused++; return 0; }
    st->reqs++;
    uint8_t out[384];

    if (r.opcode == SDX55_TFTP_OP_WRQ) {
        st->writes++;
        unsigned slot = 0;
        while (slot < SDX55_TFTP_SLOTS && st->xfer[slot].used) slot++;
        if (slot == SDX55_TFTP_SLOTS) { st->refused++; return 1; }
        struct sdx55_tftp_xfer *w = &st->xfer[slot];
        memset(w, 0, sizeof(*w));
        w->used = 1u; w->writer = 1u; w->slot = (uint8_t)slot;
        w->node = src_node; w->port = src_port; w->expected = 1u;
        w->blksize = r.blksize; w->wsize = 1u;
        memcpy(w->name, r.path, r.path_len + 1u);
        uint32_t ol = r.has_opts ? sdx55_tftp_oack(out, sizeof(out), &r, 0) : sdx55_tftp_ack(out, sizeof(out), 0);
        if (ol && ops->send) (void)ops->send(ctx, SDX55_TFTP_XFER_PORT_BASE + slot, src_node, src_port, out, ol);
        return 1;
    }
    if (r.opcode != SDX55_TFTP_OP_RRQ) { st->refused++; return 1; }

    void *h = 0;
    uint64_t sz = 0;
    if (!ops->open_ro || ops->open_ro(ctx, r.path, r.path_len, &h, &sz) != 0) {
        st->missing++;
        uint32_t el = sdx55_tftp_err(out, sizeof(out), SDX55_TFTP_ENOENT, "file not found");
        if (el && ops->send) (void)ops->send(ctx, dst_port, src_node, src_port, out, el);
        return 1;
    }
    unsigned slot = 0;
    while (slot < SDX55_TFTP_SLOTS && st->xfer[slot].used) slot++;
    if (slot == SDX55_TFTP_SLOTS) {
        if (ops->close_ro) ops->close_ro(ctx, h);
        uint32_t el = sdx55_tftp_err(out, sizeof(out), SDX55_TFTP_EACCESS, "busy");
        if (el && ops->send) (void)ops->send(ctx, dst_port, src_node, src_port, out, el);
        return 1;
    }
    struct sdx55_tftp_xfer *t = &st->xfer[slot];
    memset(t, 0, sizeof(*t));
    t->used = 1u; t->slot = (uint8_t)slot;
    t->node = src_node; t->port = src_port;
    t->blksize = r.blksize; t->wsize = 1u; t->seek = r.seek;
    t->limit = (sz > r.seek) ? (sz - r.seek) : 0;
    if (r.rsize && r.rsize < t->limit) t->limit = r.rsize;
    t->blocks = (uint32_t)(t->limit / t->blksize + 1u);
    t->handle = h;
    st->reads++;
    if (r.has_opts) {
        uint32_t ol = sdx55_tftp_oack(out, sizeof(out), &r, sz);
        if (ol && ops->send) (void)ops->send(ctx, SDX55_TFTP_XFER_PORT_BASE + slot, src_node, src_port, out, ol);
    } else {
        (void)sdx55_tftp_send_blk(st, t, ops, ctx, 1u);
    }
    return 1;
}

#endif /* ENUMA_SDX55_TFTP_H */
