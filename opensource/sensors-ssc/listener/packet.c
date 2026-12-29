// SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause
// FastRPC interface notices: see LICENSE.fastrpc and NOTICE.
// FastRPC listener v2. Wire references: qualcomm/fastrpc cee3789f, listener_buf.h,
// remotectl.idl and apps_std.idl. This listener exposes no dynamic modules.
#include "packet.h"
#include <string.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error This listener requires a little endian target
#endif

static uint32_t word(const unsigned char *p)
{
    uint32_t x;
    memcpy(&x, p, sizeof(x));
    return x;
}

static int layout(struct call *c, unsigned char *p, size_t n, struct response *r)
{
    size_t at = 0, pos = 0;
    if (n > REQ_MAX || c->ni > 8 || c->no > 4) return RPC_BAD_PARAM;
    for (size_t i = 0; i < c->ni; ++i) {
        if (n - at < 4) return RPC_BAD_PARAM;
        uint32_t len = word(p + at);
        at += 4;
        if (len) at = (at + 7) & ~(size_t)7;
        if (at > n || len > n - at) return RPC_BAD_PARAM;
        c->in[i] = (struct span){p + at, len};
        at += len;
    }
    if (c->method == 31) {
        if (!c->ni || c->in[0].n < 4) return RPC_BAD_PARAM;
        c->method = word(c->in[0].p);
        if (c->method < 31) return RPC_BAD_PARAM;
        c->in[0].p += 4;
        c->in[0].n -= 4;
    }
    // The request ends in unaligned lengths, not host pointers. Reserve only
    // the reply slots described by that table, including zero-length slots.
    if (n - at != c->no * 4) return RPC_BAD_PARAM;
    for (size_t i = 0; i < c->no; ++i) {
        uint32_t len = word(p + at);
        at += 4;
        if (REPLY_MAX - pos < 4) return RPC_BAD_PARAM;
        memcpy(r->data + pos, &len, 4);
        pos += 4;
        size_t start = pos;
        if (len) pos = (pos + 7) & ~(size_t)7;
        if (pos > REPLY_MAX || len > REPLY_MAX - pos) return RPC_BAD_PARAM;
        // Clear payload and alignment padding, not 20 KiB for each small call.
        memset(r->data + start, 0, pos - start + len);
        c->out[i] = (struct span){r->data + pos, len};
        pos += len;
    }
    r->used = (uint32_t)pos;
    return 0;
}

static int control(struct session *s, const struct call *c)
{
    if (c->no != 2 || c->out[1].n > 1024 || !c->ni || c->in[0].n != 8 ||
        word(c->in[0].p + 4) != c->out[1].n) return RPC_BAD_PARAM;
    uint32_t arg = word(c->in[0].p);
    if (c->method == 0) {
        if (c->ni != 2 || c->in[1].n != arg || c->out[0].n != 8) return RPC_BAD_PARAM;
        if (arg != sizeof("apps_std") || memcmp(c->in[1].p, "apps_std", arg))
            return RPC_UNSUPPORTED;
        uint32_t id = 1;
        if (s->opens >= 32) return RPC_FAILED;
        ++s->opens;
        memcpy(c->out[0].p, &id, 4);
        return 0;
    }
    if (c->method == 1) {
        if (c->ni != 1 || arg != 1 || c->out[0].n != 4 || !s->opens) return RPC_BAD_PARAM;
        if (!--s->opens) stdio_reset();
        return 0;
    }
    return RPC_UNSUPPORTED;
}

int respond(struct session *s, uint32_t handle, uint32_t scalar, unsigned char *packet,
            size_t n, struct response *reply)
{
    struct call c = {.method=(scalar >> 24) & 31, .ni=(scalar >> 16) & 255, .no=(scalar >> 8) & 255};
    reply->used = 0;
    int result = (scalar & 0xe00000ff) ? RPC_BAD_PARAM : layout(&c, packet, n, reply);
    ++s->calls;
    if (handle) ++s->requests;
    if (!result) {
        if (!handle) result = control(s, &c);
        else if (handle == 1 && s->opens) {
            result = stdio_ro(&c);
            if (!result && (c.method == 4 || c.method == 20)) {
                if (c.read_bytes) ++s->reads;
                else ++s->empty_reads;
                s->read_bytes += c.read_bytes;
            }
            if (c.method == 19) {
                ++s->m19;
                if (result) ++s->denied19;
                if (c.rejected_open == WRITE_MODE) ++s->write19;
                if (c.rejected_open == OTHER_MODE) ++s->mode19;
                if (c.rejected_open == RELATIVE_NAME) ++s->relative19;
                if (result == RPC_NO_FILE) ++s->no_file19;
            }
        } else result = RPC_UNSUPPORTED;
    }
    if (result) {
        reply->used = 0;
        ++s->denials;
        switch (result) {
        case RPC_BAD_PARAM: ++s->bad_param; break;
        case RPC_UNSUPPORTED: ++s->unsupported; break;
        case RPC_NO_FILE: ++s->no_file; break;
        default: ++s->failed; break;
        }
    }
    return result;
}
