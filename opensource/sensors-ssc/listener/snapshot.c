// SPDX-License-Identifier: Apache-2.0
// PBEM00 read-only Registry catalog. Device data stays in this process only.
// All names are compiled in. No path submitted by the DSP reaches a syscall.
#define _GNU_SOURCE
#include "sns-ro.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CFG "/vendor/etc/sensors/config"
#define META "/persist/sensors/registry"
#define REG META "/registry"
#define SOC "/sys/devices/soc0/"
#define LEN(a) (sizeof(a) / sizeof((a)[0]))
#define DEFAULT(s) "default_sensors." s, "default_sensors." s ".attr_0"
#define IMUP(p) p, p ".config", p ".placement", p ".orient", p ".md", p ".md.config"
#define IMU(p) p, p ".accel", p ".accel.config", p ".gyro", p ".gyro.config", \
               p ".md", p ".md.config", p ".temp", p ".temp.config", IMUP(p "_platform")
#define MAGP(p) p, p ".config", p ".orient", p ".placement"
#define MAG(p) p, p ".mag", p ".mag.config", MAGP(p "_platform")
#define ALS(p) p, p ".proximity", p ".proximity.config", p ".ambient_light", \
               p ".ambient_light.config", p "_platform", p "_platform.config"

// Fixed routing and platform groups, plus only the ten named leaves below.
// No other calibration, devinfo, serial, diagnostic settings or JSON re-import.
static const char *const groups[] = {
    "default_sensors", DEFAULT("accel"), DEFAULT("gyro"), DEFAULT("mag"),
    DEFAULT("ambient_light"), DEFAULT("proximity"), DEFAULT("sensor_temperature"),
    DEFAULT("motion_detect"), DEFAULT("gravity"), DEFAULT("rotv"), DEFAULT("game_rv"),
    DEFAULT("geomag_rv"), DEFAULT("amd"), DEFAULT("fmv"), DEFAULT("tilt"),
    "sns_irq", "power", "power.gpio", "power.island",
    "power.gpio.gpio_0", "power.gpio.gpio_1", "power.gpio.gpio_2", "power.gpio.gpio_3",
    "power.gpio.gpio_4", "power.gpio.gpio_5", "power.gpio.gpio_6", "power.gpio.gpio_7",
    "power.gpio.gpio_11", "power.gpio.gpio_12", "power.gpio.gpio_13", "power.gpio.gpio_14",
    "power.gpio.gpio_15", "power.gpio.gpio_16", "power.gpio.gpio_17",
    IMU("bmi160_0"), IMU("bmi26x_0"), IMU("lsm6ds3c_0"), IMU("lsm6dsm_0"),
    IMUP("lsm6dsm_1_platform"), "bmi160_0_platform.orient_097", "bmi160_0_platform.orient_383",
    "bmi160_0_platform.orient_t1", "bmi26x_0_platform.orient_pro", "lsm6ds3c_0_platform.orient_041",
    MAG("ak0991x_0"), MAGP("ak0991x_1_platform"), "ak0991x_0.mag.config_2",
    "ak0991x_0_platform.orient_081", MAG("mmc3530kj_0"), MAG("mmc5603nj_0"),
    "mmc5603nj_0_platform.orient_383", ALS("stk2x2x_0"), ALS("stk3x3x_0"),
    "stk2x3x_0_platform", "stk2x3x_0_platform.config", "tsl2540", "tsl2540.als",
    "tsl2540.als.config", "tsl2540_platform", "tsl2540_platform.config",
    "sns_pedometer", "sns_rotv_platform", "sns_rotv_platform.config", "sns_amd", "sns_smd",
    "sns_device_orient_platform", "sns_device_orient_platform.config", "sns_rmd",
    "sns_geomag_rv", "sns_geomag_rv.config", "sns_tilt", "sns_fmv_platform", "sns_fmv_platform.config",

    // PBEM00 only. Parent records and their children are separate flat files.
    "lsm6dsm_0_platform.accel", "lsm6dsm_0_platform.accel.fac_cal",
    "lsm6dsm_0_platform.accel.fac_cal.bias", "lsm6dsm_0_platform.accel.fac_cal.corr_mat",
    "tsl2540_platform.als", "tsl2540_platform.als.fac_cal",
    "tsl2540_platform.coefficient", "tsl2540_platform.coefficient_1",
    "stk3x3x_0_platform.ps", "stk3x3x_0_platform.ps.fac_cal"
};
_Static_assert(LEN(groups) == SNS_RO_GROUP_COUNT, "unexpected registry group count");

struct item { const char *key; int size; unsigned char data[SNS_RO_LIMIT]; };
static struct item catalog[SNS_RO_CATALOG_COUNT];
static size_t count;
static int ready;

static int sub(int parent, const char *leaf, int uid, dev_t dev)
{
    int fd = openat(parent, leaf, O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && (fstat(fd, &st) || !S_ISDIR(st.st_mode) || st.st_uid != (uid_t)uid ||
        (dev && (st.st_dev != dev || (st.st_mode & 022))))) { close(fd); return -1; }
    return fd;
}

static int load(int dir, const char *leaf, const char *key, uid_t uid, dev_t dev)
{
    struct stat a, b;
    if (count >= LEN(catalog) || fstatat(dir, leaf, &a, AT_SYMLINK_NOFOLLOW) ||
        !S_ISREG(a.st_mode) || a.st_dev != dev || a.st_uid != uid || a.st_nlink != 1 ||
        (a.st_mode & 022) || a.st_size <= 0 || a.st_size > SNS_RO_LIMIT) return 0;
    // The init service owns the persist records, but not the read-only Vendor file.
    int flags = O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK|O_NOCTTY;
    if (uid || !getuid()) flags |= O_NOATIME;
    int fd = openat(dir, leaf, flags);
    if (fd < 0) return 0;
    struct item *item = &catalog[count];
    size_t bytes = 0;
    if (!fstat(fd, &b) && b.st_ino == a.st_ino && b.st_dev == a.st_dev &&
        b.st_mode == a.st_mode && b.st_uid == uid && b.st_nlink == 1 && b.st_size == a.st_size) {
        while (bytes < (size_t)b.st_size) {
            ssize_t r = read(fd, item->data + bytes, b.st_size - bytes);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            bytes += (size_t)r;
        }
    }
    close(fd);
    if (bytes != (size_t)a.st_size) return 0;
    item->key = key;
    item->size = (int)bytes;
    ++count;
    return 1;
}

// Only project an old kernel selector if its source still matches this board.
static int selector(const char *source, const char *want, const char *name, const char *display)
{
    char value[48];
    int fd = open(source, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, value, sizeof(value)-1);
    close(fd);
    if (n <= 0 || n >= (ssize_t)sizeof(value)-1 || count >= LEN(catalog)) return 0;
    value[n] = 0;
    value[strcspn(value, "\r\n")] = 0;
    if (strcmp(value, want)) return 0;
    struct item *item = &catalog[count++];
    item->key = name;
    item->size = (int)strlen(display);
    memcpy(item->data, display, item->size);
    return 1;
}

// The 7.3 kernel exposes SoC ID and revision, not the old platform sysfs
// selectors. Validate the actual MTP board tuple instead of requiring debugfs.
static int matches(const char *path, const void *expected, size_t size)
{
    unsigned char data[64];
    if (size >= sizeof data) return 0;
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, data, sizeof data);
    close(fd);
    return n == (ssize_t)size && !memcmp(data, expected, size);
}

static int board_selectors(void)
{
    static const char compatible[] = "qcom,sdm670-mtp\0qcom,sdm670\0qcom,mtp";
    static const unsigned char board[] = {0, 0, 0, 8, 0, 0, 0, 0};
    if (!matches("/sys/firmware/devicetree/base/compatible", compatible, sizeof compatible) ||
        !matches("/sys/firmware/devicetree/base/qcom,board-id", board, sizeof board)) return 0;
    const char *keys[] = {SOC "hw_platform", SOC "platform_subtype_id", SOC "platform_version"};
    const char *values[] = {"MTP\n", "0\n", "65536\n"};
    for (size_t i = 0; i < LEN(keys); ++i) {
        if (count >= LEN(catalog)) return 0;
        struct item *item = &catalog[count++];
        item->key = keys[i];
        item->size = (int)strlen(values[i]);
        memcpy(item->data, values[i], item->size);
    }
    return 1;
}

int sns_ro_load(void)
{
    if (count) return -1;
    int base = sub(AT_FDCWD, "/mnt/vendor/persist", 0, 0);
    struct stat fs;
    if (base < 0 || fstat(base, &fs)) { if (base >= 0) close(base); return -1; }
    dev_t dev = fs.st_dev;
    int sn = sub(base, "sensors", 1000, dev);
    int meta = sn >= 0 ? sub(sn, "registry", 1000, dev) : -1;
    int dir = meta >= 0 ? sub(meta, "registry", 1000, dev) : -1;
    if (dir >= 0) {
        for (size_t i = 0; i < LEN(groups); ++i)
            if (!load(dir, groups[i], groups[i], 1000, dev)) break;
        close(dir);
    }
    fprintf(stderr, "snapshot: groups=%zu/%zu (read only)\n", count, LEN(groups));
    int ok = count == LEN(groups) && load(meta, "sns_reg_version", META "/sns_reg_version", 1000, dev);
    static const char version[] = "version=3\n";
    ok = ok && catalog[count-1].size == sizeof version - 1 &&
         !memcmp(catalog[count-1].data, version, sizeof version - 1) &&
         load(meta, "sns_reg_config", META "/sns_reg_config", 1000, dev);
    if (meta >= 0) close(meta);
    if (sn >= 0) close(sn);
    close(base);
    if (!ok) return -1;
    int v = sub(AT_FDCWD, "/vendor/etc/sensors", 0, 0);
    ok = v >= 0 && !fstat(v, &fs) && load(v, "sns_reg_config", "/vendor/etc/sensors/sns_reg_config", 0, fs.st_dev);
    if (v >= 0) close(v);
    if (!ok) return -1;
    const struct item *vendor = &catalog[count-1], *cached = &catalog[count-2];
    if (vendor->size != cached->size || vendor->size < (int)sizeof version - 1 ||
        memcmp(vendor->data, version, sizeof version - 1) ||
        memcmp(vendor->data, cached->data, vendor->size)) return -1;
    if (!selector(SOC "soc_id", "336", SOC "soc_id", "336\n") ||
        !selector(SOC "revision", "1.1", SOC "revision", "1.1\n")) return -1;
    if (!board_selectors()) return -1;
    ready = 1;
    return (int)count;
}

static int exact(const char *p, size_t n, const char *expected)
{
    return p && strlen(expected)+1 == n && !memcmp(p, expected, n);
}

int sns_ro_open(const char *p, size_t n, const char *mode, size_t m)
{
    if (!ready || !p || (!exact(mode,m,"r") && !exact(mode,m,"rb"))) return -EACCES;
    if (n > sizeof(REG) && !memcmp(p, REG "/", sizeof(REG))) {
        for (size_t i = 0; i < LEN(groups); ++i)
            if (exact(p + sizeof(REG), n - sizeof(REG), groups[i])) return (int)i+1;
    } else {
        for (size_t i = LEN(groups); i < count; ++i)
            if (exact(p, n, catalog[i].key)) return (int)i+1;
    }
    if (exact(p,n,SOC "platform_subtype") || exact(p,n,"/proc/oppoVersion/prjName") ||
        exact(p,n,"/proc/oppoVersion/pcbVersion") || exact(p,n,"/sys/kernel/oppo_display/panel_id") ||
        exact(p,n,META "/file1") || exact(p,n,META "/file2")) return -ENOENT;
    return -EACCES;
}

int sns_ro_size(int id)
{
    if (!ready || id <= 0 || (size_t)id > count) return -EBADF;
    return catalog[id-1].size;
}

int sns_ro_read(int id, size_t pos, void *dest, size_t cap)
{
    int size = sns_ro_size(id);
    if (size < 0) return size;
    if (pos > (size_t)size || cap > SNS_RO_LIMIT || (!dest && cap)) return -EINVAL;
    size_t n = (size_t)size - pos;
    if (n > cap) n = cap;
    if (cap) memset(dest, 0, cap);
    if (n) memcpy(dest, catalog[id-1].data + pos, n);
    return (int)n;
}

int sns_ro_entry(const char *dir, size_t n, size_t index, const char **leaf)
{
    if (!ready || !leaf) return -EACCES;
    *leaf = NULL;
    if (exact(dir,n,CFG)) return 0; // virtual empty directory, no JSON re-import
    if (!exact(dir,n,REG)) return -EACCES;
    if (index >= LEN(groups)) return 0;
    *leaf = groups[index];
    return 1;
}
