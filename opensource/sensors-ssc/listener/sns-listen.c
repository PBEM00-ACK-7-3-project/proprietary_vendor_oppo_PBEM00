// SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause
// FastRPC interface notices: see LICENSE.fastrpc and NOTICE.
// PBEM00 Sensors PD read-only Registry transport; no Binder service.
// linux-msm/hexagonrpc 3702396f (startup), qualcomm/fastrpc cee3789f
// (remotectl, adsp_default_listener and adsp_listener v2).
#define _GNU_SOURCE
#include "packet.h"
#include "sns-ro.h"
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <inttypes.h>
#include <misc/fastrpc.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/capability.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>
#include <sys/file.h>
#include <limits.h>

#if defined(PBEM00_REGISTRY_SERVICE) && defined(__ANDROID__)
#include <android/log.h>
#include <sys/system_properties.h>
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "PBEM00Registry", __VA_ARGS__)
#else
#define LOG(...) fprintf(stderr, __VA_ARGS__)
#endif

_Static_assert(FASTRPC_IOCTL_INIT_ATTACH_SNS == _IO('R', 8), "Sensors PD ABI");
_Static_assert(sizeof(struct fastrpc_invoke_args) == 24, "FastRPC argument ABI");

enum { NOBODY = 9999, BURST = 2048, PER_SEC = 64 };
struct observation {
    struct session stats;
    unsigned connections, losses, retries;
    int64_t credit, updated, reported;
};

static volatile sig_atomic_t stopped, grace;

// No SA_RESTART. One extra interrupt covers a stop just before entering ioctl.
// Use only async-signal-safe functions. Never close/reuse the fd in a handler.
static void stop(int sig)
{
    int saved = errno;
    if (!stopped) stopped = sig;
    else if (sig == SIGALRM && ++grace >= 3) _exit(124);
    alarm(1);
    errno = saved;
}

static int64_t stamp(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_BOOTTIME, &t)) return -1;
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

// One budget for preload, attachment, blocking next2, retries and teardown.
// BOOTTIME accounts for suspend but does not wake the phone from suspend.
static int arm(unsigned seconds, timer_t *timer)
{
    const int signals[] = {SIGALRM, SIGINT, SIGTERM, SIGHUP, SIGPIPE};
    struct sigaction sa = {.sa_handler = stop};
    sigemptyset(&sa.sa_mask);
    for (size_t i = 0; i < sizeof signals / sizeof signals[0]; ++i)
        sigaddset(&sa.sa_mask, signals[i]);
    for (size_t i = 0; i < sizeof signals / sizeof signals[0]; ++i)
        if (sigaction(signals[i], &sa, NULL)) return -1;
    if (sigprocmask(SIG_UNBLOCK, &sa.sa_mask, NULL)) return -1;
    if (!seconds) return 0; // init owns service lifetime; no periodic timer or lease
    struct sigevent event = {.sigev_notify = SIGEV_SIGNAL, .sigev_signo = SIGALRM};
    struct itimerspec when = {.it_value.tv_sec = seconds};
    if (timer_create(CLOCK_BOOTTIME, &event, timer)) return -1;
    return timer_settime(*timer, 0, &when, NULL);
}

static bool restricted(void)
{
    uid_t u, e, s;
    gid_t g, eg, sg;
    struct __user_cap_header_struct h = {.version = _LINUX_CAPABILITY_VERSION_3};
    struct __user_cap_data_struct caps[_LINUX_CAPABILITY_U32S_3];
    if (getresuid(&u, &e, &s) || u != NOBODY || e != u || s != u ||
        getresgid(&g, &eg, &sg) || g != NOBODY || eg != g || sg != g ||
        getgroups(0, NULL) != 0 || prctl(PR_GET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L) != 1 ||
        prctl(PR_GET_DUMPABLE, 0L, 0L, 0L, 0L) != 0 || capget(&h, caps)) return false;
    for (size_t i = 0; i < _LINUX_CAPABILITY_U32S_3; ++i)
        if (caps[i].effective || caps[i].permitted || caps[i].inheritable) return false;
    return true;
}

static bool drop_privileges(void)
{
    struct __user_cap_header_struct h = {.version = _LINUX_CAPABILITY_VERSION_3};
    struct __user_cap_data_struct empty[_LINUX_CAPABILITY_U32S_3] = {0};
    if (getuid() != NOBODY && (setgroups(0, NULL) || setresgid(NOBODY, NOBODY, NOBODY) ||
                          setresuid(NOBODY, NOBODY, NOBODY))) return false;
    return !capset(&h, empty) && !prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) && restricted();
}

static int open_node(void)
{
    static const char node[] = "/dev/fastrpc-adsp-secure";
    struct stat a, b;
    if (lstat(node, &a)) return -1;
    if (!S_ISCHR(a.st_mode) || a.st_uid != 0 || major(a.st_rdev) != 10) {
        errno = EINVAL;
        return -1;
    }
#ifdef PBEM00_REGISTRY_SERVICE
    // init publishes ANDROID_FILE_ + the path with punctuation replaced by '_'.
    // Never fall back to a privileged open or accept a different device inode.
    const char *value = getenv("ANDROID_FILE__dev_fastrpc_adsp_secure");
    if (!value || !*value || strspn(value, "0123456789") != strlen(value)) { errno = EINVAL; return -1; }
    errno = 0;
    long number = strtol(value, NULL, 10);
    if (errno || number <= STDERR_FILENO || number > INT_MAX) { errno = EBADF; return -1; }
    int fd = (int)number;
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) ||
        (fcntl(fd, F_GETFL) & O_ACCMODE) != O_RDWR) return -1;
#else
    int fd = open(node, O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY);
    if (fd < 0) return -1;
#endif
    if (flock(fd, LOCK_EX | LOCK_NB) || fstat(fd, &b) || b.st_dev != a.st_dev || b.st_ino != a.st_ino ||
        b.st_rdev != a.st_rdev || b.st_uid != 0 || !S_ISCHR(b.st_mode)) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    return fd;
}

static struct fastrpc_invoke_args arg(const void *p, size_t n)
{
    return (struct fastrpc_invoke_args){.ptr = n ? (uintptr_t)p : 0, .length = n, .fd = -1};
}

static int invoke(int fd, const char *label, uint32_t h, uint32_t sc, struct fastrpc_invoke_args *a)
{
    struct fastrpc_invoke v = {.handle = h, .sc = sc, .args = (uintptr_t)a};
    if (stopped) { errno = EINTR; return -1; }
    int status = ioctl(fd, FASTRPC_IOCTL_INVOKE, &v);
    int e = status < 0 ? errno : 0;
    if (label || (status && !(stopped && e == EINTR)))
        LOG("ms=%" PRId64 " op=%s status=%d errno=%d\n",
                stamp(), label ? label : "next2", status, e);
    errno = e;
    return status;
}

static int start(int fd)
{
    if (stopped || ioctl(fd, FASTRPC_IOCTL_INIT_ATTACH_SNS, NULL)) {
        LOG("op=attach failed errno=%d\n", stopped ? EINTR : errno);
        return 3;
    }
    LOG("ms=%" PRId64 " attached=sensors uid=%u gid=%u groups=0 caps=0 nnp=1\n",
            stamp(), (unsigned)getuid(), (unsigned)getgid());
    const char name[] = "adsp_default_listener";
    char text[256] = {0};
    uint32_t params[] = {sizeof(name), sizeof(text)}, handle[2] = {0};
    struct fastrpc_invoke_args open_args[] = {arg(params, 8), arg(name, sizeof(name)),
                                              arg(handle, 8), arg(text, sizeof(text))};
    if (invoke(fd, "listener-open", 0, 0x00020200, open_args) || handle[1] ||
        handle[0] <= 3 || handle[0] == UINT32_MAX) {
        LOG("listener-open remote_error=%d valid_handle=no\n", (int32_t)handle[1]);
        return 4;
    }
    int rc = invoke(fd, "listener-register", handle[0], 0, NULL);
    uint32_t close_req[] = {handle[0], 0}, close_res = 0;
    struct fastrpc_invoke_args close_args[] = {arg(close_req, 8), arg(&close_res, 4), arg(NULL, 0)};
    if (invoke(fd, "listener-close-control", 0, 0x01010200, close_args) || close_res || rc) return 5;
    return invoke(fd, "init2", 3, 0x03000000, NULL) ? 6 : 0;
}

static void report(const struct observation *o, const char *phase)
{
    const struct session *s = &o->stats;
    const char *activity = !o->connections ? "not_connected" : !s->calls ? "no_requests" :
                           !s->requests ? "control_only" : !s->reads ? "no_reads" : "read_data";
    LOG("ms=%" PRId64 " phase=%s activity=%s connections=%u losses=%u retries=%u"
            " callbacks=%u requests=%u reads=%u empty_reads=%u bytes=%" PRIu64
            " rejected=%u unsupported=%u no_file=%u bad_param=%u failed=%u"
            " m19=%u denied19=%u write_mode19=%u other_mode19=%u relative19=%u no_file19=%u\n",
            stamp(), phase, activity, o->connections, o->losses, o->retries,
            s->calls, s->requests, s->reads, s->empty_reads, s->read_bytes, s->denials,
            s->unsupported, s->no_file, s->bad_param, s->failed,
            s->m19, s->denied19, s->write19, s->mode19, s->relative19, s->no_file19);
}

// A cold boot can issue >1000 callbacks back-to-back. Use milli-tokens to
// allow that burst, but bound sustained CPU and memory traffic across retries.
static bool admit(struct observation *o, int64_t now)
{
    if (now < o->updated) return false;
    o->credit += (now - o->updated) * PER_SEC;
    o->updated = now;
    if (o->credit > BURST * 1000) o->credit = BURST * 1000;
    if (o->credit < 1000) return false;
    o->credit -= 1000;
    return true;
}

static int listen_pd(int fd, struct observation *o, int *failure)
{
    static struct response reply;
    static unsigned char input[REQ_MAX];
    uint32_t ctx = 0, result = UINT32_MAX;
    // No stale reply, context, module reference or stream survives reconnect.
    reply.used = 0;
    o->stats.opens = 0;
    stdio_reset();
    while (!stopped) {
        uint32_t give[] = {ctx, result, reply.used, REQ_MAX}, recv[4] = {0};
        memset(input, 0, sizeof input);
        struct fastrpc_invoke_args msg[] = {arg(give, 16), arg(reply.data, reply.used),
                                             arg(recv, 16), arg(input, sizeof input)};
        if (invoke(fd, NULL, 3, 0x04020200, msg)) {
            if (stopped && errno == EINTR) break;
            *failure = errno;
            ++o->losses;
            return 7; // never replay next2; a reply may already have been consumed
        }
        if (stopped) break;
        int64_t now = stamp();
        if (recv[3] > sizeof input || !admit(o, now)) {
            LOG("limit=%s\n", recv[3] > sizeof input ? "input_size" : "callback_rate");
            return 8;
        }
        ctx = recv[0];
        result = respond(&o->stats, recv[1], recv[2], input, recv[3], &reply);
        if (now - o->reported >= 60000) {
            report(o, "progress");
            o->reported = now;
        }
    }
    return 0; // a healthy, idle connection need not serve any reads
}

#ifdef PBEM00_REGISTRY_SERVICE
int main(int argc, char **argv)
{
    (void)argv;
    if (argc != 1 || getuid() != 1000 || getgid() != 1000) return 2;
#ifdef __ANDROID__
    char board[PROP_VALUE_MAX];
    if (!__system_property_get("ro.product.vendor.device", board) || strcmp(board, "PBEM00")) return 2;
#endif
    if (arm(0, NULL) || prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) ||
        prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L)) return 3;
    int count = sns_ro_load();
    LOG("catalog=%d writes=off owner=init\n", count);
    if (count != SNS_RO_CATALOG_COUNT || stopped) return 3;
    int fd = open_node();
    if (fd < 0) { LOG("op=control_file failed errno=%d\n", errno); return 3; }
    if (!drop_privileges()) {
        LOG("op=drop failed\n");
        close(fd);
        return 3;
    }
    // Only init can reopen the secure node. Process restart discards stale
    // RPC contexts, stream handles and the snapshot after a transport loss.
    int64_t now = stamp();
    struct observation o = {.credit = BURST * 1000, .updated = now, .reported = now};
    int rc = now < 0 ? 3 : start(fd);
    if (!rc) {
        int failure = 0;
        ++o.connections;
        rc = listen_pd(fd, &o, &failure);
    }
    if (close(fd)) rc = 11;
    LOG("fd=closed transport_rc=%d signal=%d\n", rc, (int)stopped);
    report(&o, "final");
    return rc;
}
#endif
