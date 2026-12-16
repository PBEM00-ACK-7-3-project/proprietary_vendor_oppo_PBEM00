# PBEM00 显示栈

## Mesa 23.3.3（ARM64）

[opensource/mesa/upstream](../opensource/mesa/upstream) 包含构建 PBEM00 图形驱动所需的 Mesa 源码、生成器和[许可](../opensource/mesa/upstream/docs/license.rst)，不是支持所有平台和测试目标的完整发行包。来源：[上游源码](https://archive.mesa3d.org/mesa-23.3.3.tar.xz)，[发行说明](https://docs.mesa3d.org/relnotes/23.3.3.html)，SHA-256 `518307c0057fa3cee8b58df78be431d4df5aafa7edc60d09278b2d7a0a80f3b4`。子集展开了两处内部链接并规范了行尾及缩进。各文件保留上游许可。

- Freedreno 和 Turnip 使用 MSM DRM。Loader 将 `msm_drm` 映射为 `msm`，使 DRI 文件名和 `__driDriverGetExtensions_msm` 一致。
- GBM、EGL 与 DRI 必须同树构建，接口版本为 `23.3.3`。搜索路径为 `/vendor/lib64/dri`。GBM 的 SONAME 为 `libgbm_mesa.so.1`，与 minigbm 包装库匹配。
- EGL 的 Android 回退路径读取实际颜色平面，忽略 minigbm gralloc4 追加的元数据 fd，保留 YUV 单 fd 复用逻辑。未启用依赖 Mapper 4 元数据接口的可选构建路径。

### 独立构建

在 Linux x86-64 上使用 Python 3.12、Mako、Meson 1.3.2、Ninja 1.11、pkg-config、Bison、Flex、GNU binutils 和 Android NDK r27c (`27.2.12479018`)。目标是 `aarch64-linux-android33`；33 是复现图形栈所用的交叉编译 API，不是设备的 FCM 或系统版本。无需构建整棵 Android 树。

从 Android 源码根目录运行，`PBEM00_MESA_NDK` 指向解压后的 NDK，`PBEM00_MESA_PLATFORM_LIB64` 指向与目标系统匹配的、展开了链接的 ARM64 平台库目录。路径不能含空格、反斜杠或单引号。`OUT` 使用独立的树外目录；更换工具链、平台头库或源码根目录时请用新目录。

```sh
: "${PBEM00_MESA_NDK:?}" "${PBEM00_MESA_PLATFORM_LIB64:?}" "${OUT:?}"
VENDOR_SRC=vendor/oppo/PBEM00
python3 -I "$VENDOR_SRC/opensource/mesa/build.py" \
    --android-top . --ndk "$PBEM00_MESA_NDK" \
    --platform-lib64 "$PBEM00_MESA_PLATFORM_LIB64" \
    --libdrm "$VENDOR_SRC/proprietary/vendor/lib64/libdrm.so" \
    --out "$OUT" -j 4
```

- 头文件来自 `frameworks/native`、`hardware/libhardware`、`system/core`、`system/logging`、`external/libdrm` 和 Mesa 自带的 Android 头。`libdrm` 使用平台头与 Vendor 实际提供的共享库，不链接宿主机库。
- 链接需平台 `libcutils.so`、`libhardware.so`、`libnativewindow.so`、`libsync.so`；公开 NDK 库没有完整的 ANativeWindow 内部接口和 `sync_wait`。直接依赖验证还需 `libc.so`、`libm.so`、`libdl.so`、`liblog.so`、`libz.so`。这些库是外部输入，不会复制到 Mesa 输出目录。
- 设备 `Android.mk` 包含 [mesa.mk](../opensource/mesa/mesa.mk)。在具备上述主机工具的构建环境中向 Make 提供同名的两个 `PBEM00_MESA_*` 路径变量。中间产物写到 `$(TARGET_OUT_INTERMEDIATES)/pbem00_mesa`。只独编时直接使用上面的命令。

### 安装清单

独编输出位于 `$OUT/vendor/lib64/`，仅发布下列九个路径。不要把 Meson 的全部 DRI 别名复制到设备。

| 组件 | 相对路径 |
| --- | --- |
| EGL、GLES | `egl/libEGL_mesa.so`、`egl/libGLESv1_CM_mesa.so`、`egl/libGLESv2_mesa.so` |
| GL 分发 | `libglapi.so` |
| GBM | `libgbm_mesa.so.1`、`libgbm_mesa.so`（同体） |
| Gallium | `dri/msm_dri.so`、`hw/msm_dri.so`（同体） |
| Turnip | `hw/vulkan.freedreno.so` |

独编脚本在发布前检查架构、SONAME、入口、运行时搜索路径及直接依赖的版本化强符号。离线验证不覆盖 Android 动态链接命名空间、实际分配缓冲区、SurfaceFlinger 启动或 YUV 视频显示。

## 非 Mesa 的存量显示依赖

[display.mk](../display.mk) 保留来自 [lineage-rpi OTA](https://github.com/lineage-rpi/OTA) `lineage-20.0-20240112` 的 composer 2.4、allocator 4.0 及其启动配置、DRM hwcomposer、mapper 4.0、GBM 包装库、minigbm gralloc 与 libdrm。它们不由 Mesa 构建，也不属于原厂提取清单。不能从原厂分区重建这组文件；重新提取前应单独保留这些存量依赖。新增或替换实现须遵守[源码交付规则](../CONTRIBUTING.md)。

设备属性选择 `ro.hardware.egl=mesa`、`ro.hardware.vulkan=freedreno`、`ro.hardware.hwcomposer=drm`。此方案只覆盖 ARM64，不提供 ARM32 对应实现。
