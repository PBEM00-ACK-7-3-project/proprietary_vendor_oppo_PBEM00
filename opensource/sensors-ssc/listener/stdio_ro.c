// SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause
// FastRPC interface notices: see LICENSE.fastrpc and NOTICE.
// Serialized apps_std callbacks over the preloaded sns-ro catalog only.
// Wire sizes: Qualcomm apps_std.idl / QAIC (cee3789); the dispatcher has
// already removed the extended method word from stat's primitive input.
#include "callback.h"
#include "sns-ro.h"
#include <errno.h>
#include <stdbool.h>
#include <string.h>

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "little-endian listener");

static uint32_t word(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void put32(unsigned char *p, uint32_t v) { memcpy(p, &v, sizeof v); }
static void put64(unsigned char *p, uint64_t v) { memcpy(p, &v, sizeof v); }

enum {
    OPEN = 0, CLOSE = 3, READ = 4, TELL = 8, SEEK = 9, LENGTH = 10,
    REWIND = 11, AT_EOF = 12, ERROR_FLAG = 13, CLEAR = 14, OPEN_ENV = 19,
    GETS = 20, EXISTS = 22, OPEN_DIR = 26, CLOSE_DIR = 27, READ_DIR = 28, STAT = 31
};

// Additional inputs are strings, additional outputs are byte sequences.
static const struct layout { unsigned ni, no, in0, out0; } wire[] = {
    [OPEN]       = {3, 1,  8,   4}, [OPEN_ENV]  = {5, 1, 16,   4},
    [CLOSE]      = {1, 0,  4,   0},
    [READ]       = {1, 2,  8,   8}, [GETS]      = {1, 2,  8,   4},
    [TELL]       = {1, 1,  4,   4}, [SEEK]      = {1, 0, 12,   0},
    [LENGTH]     = {1, 1,  4,   8}, [REWIND]    = {1, 0,  4,   0},
    [AT_EOF]     = {1, 1,  4,   4}, [ERROR_FLAG]= {1, 1,  4,   4},
    [CLEAR]      = {1, 0,  4,   0}, [EXISTS]    = {2, 1,  4,   1},
    [OPEN_DIR]   = {2, 1,  4,   8}, [CLOSE_DIR] = {1, 0,  8,   0},
    [READ_DIR]   = {1, 1,  8, 264}, [STAT]      = {2, 1,  4,  96},
};

static bool valid(const struct call *c, const struct layout *l)
{
    if (c->ni != l->ni || c->no != l->no || !c->in[0].p || c->in[0].n != l->in0 ||
        (l->no && (!c->out[0].p || c->out[0].n != l->out0))) return false;
    for (size_t i = 1; i < c->ni; ++i) {
        struct span s = c->in[i];
        if (!s.p || !s.n || s.n > 256 || s.n != word(c->in[0].p + 4 * (i - 1)) ||
            memchr(s.p, 0, s.n) != s.p + s.n - 1) return false;
    }
    if (l->no == 2) {
        struct span dst = c->out[1];
        if (dst.n > SNS_RO_LIMIT || dst.n != word(c->in[0].p + 4) ||
            (dst.n ? !dst.p : c->method == GETS)) return false;
    }
    return true;
}

// Never retain a wire pointer. A directory refers to a constant name below.
struct stream {
    uint32_t token;
    int id, size;
    const char *dir;
    size_t pos;  // byte offset or directory ordinal
    bool eof, error;
};
static struct stream slots[32];
static uint32_t serial = 0x10000;

void stdio_reset(void)
{
    memset(slots, 0, sizeof slots); // do not revive old tokens on session reset
}

static int allocate(int id, int size, const char *dir, unsigned char *out)
{
    if (serial == INT32_MAX) return RPC_FAILED;
    for (size_t i = 0; i < sizeof slots / sizeof slots[0]; ++i) {
        if (slots[i].token) continue;
        slots[i] = (struct stream){.token = ++serial, .id = id, .size = size, .dir = dir};
        if (dir) put64(out, serial);
        else put32(out, serial);
        return RPC_OK;
    }
    return RPC_FAILED;
}

static struct stream *lookup(const unsigned char *p, bool directory)
{
    uint32_t token = word(p);
    if (!token || (directory && word(p + 4))) return NULL;
    for (size_t i = 0; i < sizeof slots / sizeof slots[0]; ++i)
        if (slots[i].token == token && (slots[i].dir != NULL) == directory) return &slots[i];
    return NULL;
}

#define SENSORS "/vendor/etc/sensors"
#define META "/persist/sensors/registry"
#define CONFIG SENSORS "/config"
#define REGISTRY META "/registry"

static bool leaf_name(const char *s)
{
    static const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-";
    return *s && *s != '.' && !strstr(s, "..") && !s[strspn(s, allowed)];
}

// Even a catalog miss must not put arbitrary peer text into diagnostics.
static bool sensor_file(const char *path)
{
    static const char *const known[] = {
        "/sys/devices/soc0/hw_platform", "/sys/devices/soc0/platform_subtype",
        "/sys/devices/soc0/platform_subtype_id", "/sys/devices/soc0/platform_version",
        "/sys/devices/soc0/soc_id", "/sys/devices/soc0/revision",
        "/proc/oppoVersion/prjName", "/proc/oppoVersion/pcbVersion",
        "/sys/kernel/oppo_display/panel_id"
    };
    for (size_t i = 0; i < sizeof known / sizeof known[0]; ++i)
        if (!strcmp(path, known[i])) return true;
    static const char *const roots[] = {CONFIG "/", REGISTRY "/", SENSORS "/", META "/"};
    for (size_t i = 0; i < sizeof roots / sizeof roots[0]; ++i) {
        size_t n = strlen(roots[i]);
        if (!strncmp(path, roots[i], n)) return leaf_name(path + n);
    }
    return false;
}

static const char *directory(const char *path)
{
    if (!strcmp(path, CONFIG) || !strcmp(path, CONFIG "/")) return CONFIG;
    if (!strcmp(path, REGISTRY) || !strcmp(path, REGISTRY "/")) return REGISTRY;
    return NULL;
}

static int named(struct call *c)
{
    const uint32_t m = c->method;
    const bool opening = m == OPEN || m == OPEN_ENV;
    const char *path = (const char *)c->in[m == OPEN_ENV ? 3 : 1].p;
    const char *mode = opening ? (const char *)c->in[c->ni - 1].p : "r";
    unsigned char *out = c->out[0].p;
    if (strcmp(mode, "r") && strcmp(mode, "rb")) {
        // Classify the first failed check; never attempt a write or retry as read.
        c->rejected_open = (*mode == 'w' || *mode == 'a' || strchr(mode, '+')) ?
                           WRITE_MODE : OTHER_MODE;
        return RPC_UNSUPPORTED;
    }
    // The environment and delimiter are validated, but never consulted.
    if (m == OPEN_ENV && path[0] != '/') {
        c->rejected_open = RELATIVE_NAME;
        return RPC_UNSUPPORTED;
    }
    if (!strncmp(path, "/mnt/vendor/persist/", sizeof "/mnt/vendor/persist/" - 1))
        path += sizeof "/mnt/vendor" - 1;

    const char *dir = directory(path);
    int id = 0, size = 0, result = -EACCES;
    if (dir && !opening) {
        const char *leaf;
        result = sns_ro_entry(dir, strlen(dir) + 1, 0, &leaf);
    } else if (!dir && m != OPEN_DIR && sensor_file(path)) {
        result = sns_ro_open(path, strlen(path) + 1, mode, strlen(mode) + 1);
        if (result > 0) id = result;
    }
    // Only a known, explicitly absent selector may return exists=false.
    if (m == EXISTS && (result >= 0 || result == -ENOENT)) {
        out[0] = result >= 0;
        return RPC_OK;
    }
    if (result < 0) return RPC_NO_FILE;
    if (!dir) {
        size = sns_ro_size(id);
        if (size < 0 || size > SNS_RO_LIMIT) return RPC_FAILED;
    }
    if (m == STAT) {
        // Synthetic mode, link count and size. All other fields stay zero.
        put32(out + 24, dir ? 0040555 : 0100444);
        put32(out + 28, dir ? 2 : 1);
        put64(out + 40, (uint64_t)size);
        return RPC_OK;
    }
    return allocate(id, size, dir, out);
}

static int next_entry(struct stream *s, unsigned char *out)
{
    const char *leaf = NULL;
    int rc = sns_ro_entry(s->dir, strlen(s->dir) + 1, s->pos, &leaf);
    if (rc < 0) return RPC_FAILED;
    if (!rc) {
        put32(out + 260, 1);
        return RPC_OK;
    }
    // DIRENT: synthetic zero inode, char name[255], padding; then bEOF.
    if (!leaf || !leaf_name(leaf) || strlen(leaf) >= 255) return RPC_FAILED;
    memcpy(out + 4, leaf, strlen(leaf) + 1);
    ++s->pos;
    return RPC_OK;
}

static int read_bytes(struct stream *s, struct call *c)
{
    const bool line = c->method == GETS;
    unsigned char *out = c->out[0].p;
    struct span buf = c->out[1];
    size_t want = buf.n - (line ? 1 : 0);
    if (!want) return RPC_OK; // zero-length fread or just the NUL in fgets
    int got = sns_ro_read(s->id, s->pos, buf.p, want);
    if (got < 0 || (size_t)got > want || (size_t)got > (size_t)s->size - s->pos) {
        s->error = true;
        return RPC_FAILED;
    }
    size_t used = (size_t)got;
    bool eof = used < want; // consuming the last byte exactly is not EOF yet
    if (line) {
        const unsigned char *nl = memchr(buf.p, '\n', used);
        if (nl) {
            used = (size_t)(nl - buf.p) + 1;
            eof = false;
        }
        // Discard any lookahead; neither return nor consume the next line.
        memset(buf.p + used, 0, buf.n - used);
        put32(out, eof);
    } else {
        put32(out, (uint32_t)used);
        put32(out + 4, eof);
    }
    c->read_bytes = used;
    s->pos += used;
    s->eof = eof;
    return RPC_OK;
}

static int seek_to(struct stream *s, const unsigned char *p)
{
    int32_t delta;
    memcpy(&delta, p + 4, sizeof delta);
    int64_t pos = delta;
    switch (word(p + 8)) {
    case 0: break;
    case 1: pos += (int64_t)s->pos; break;
    case 2: pos += s->size; break;
    default: return RPC_BAD_PARAM;
    }
    if (pos < 0 || pos > s->size) return RPC_BAD_PARAM;
    s->pos = (size_t)pos;
    s->eof = false;
    return RPC_OK;
}

int stdio_ro(struct call *c)
{
    if (!c) return RPC_BAD_PARAM;
    uint32_t m = c->method;
    c->rejected_open = NORMAL;
    c->read_bytes = 0;
    if (m >= sizeof wire / sizeof wire[0] || !wire[m].ni) return RPC_UNSUPPORTED;
    if (!valid(c, &wire[m])) return RPC_BAD_PARAM;
    if (c->ni > 1) return named(c);

    struct stream *s = lookup(c->in[0].p, m == READ_DIR || m == CLOSE_DIR);
    if (!s) return RPC_BAD_PARAM;
    unsigned char *out = c->no ? c->out[0].p : NULL;
    switch (m) {
    case CLOSE: case CLOSE_DIR: *s = (struct stream){0}; break;
    case READ_DIR: return next_entry(s, out);
    case READ: case GETS: return read_bytes(s, c);
    case SEEK: return seek_to(s, c->in[0].p);
    case TELL: put32(out, (uint32_t)s->pos); break;
    case LENGTH: put64(out, (uint64_t)s->size); break;
    case AT_EOF: put32(out, s->eof); break;
    case ERROR_FLAG: put32(out, s->error); break;
    case REWIND: case CLEAR:
        if (m == REWIND) s->pos = 0;
        s->eof = s->error = false;
        break;
    default: return RPC_UNSUPPORTED;
    }
    return RPC_OK;
}
