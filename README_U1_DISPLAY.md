# U1 display stack prebuilts (PBEM00)

CLO/QTI 显示栈已剥离(真源清单: k73 tools/_k73_u1_vendor_surgery.sh), 替代栈构成:

## drm_hwcomposer + minigbm/gbm_gralloc + rpi5 用户态集群
来源: lineage-rpi KonstaKANG **LOS20 rpi5** OTA, tag `lineage-20.0-20240112`
(https://github.com/lineage-rpi/OTA; A13, bionic arm64, mesa 23.3.3 时代)
- bin/hw/android.hardware.graphics.composer@2.4-service (+rc)
- bin/hw/android.hardware.graphics.allocator@4.0-service.minigbm_gbm_mesa (+rc)
- lib64/hw/hwcomposer.drm.so          (ro.hardware.hwcomposer=drm 选名)
- lib64/hw/android.hardware.graphics.mapper@4.0-impl.minigbm_gbm_mesa.so
- lib64/libgbm_mesa_wrapper.so / libminigbm_gralloc_gbm_mesa.so
- lib64/libdrm.so (rpi5 原件)

## mesa 23.3.3 freedreno(自建, NDK r27c API33 交叉)
配方: k73 tools/_k73_u1_mesa_*.sh 全链(gallium-drivers=freedreno, vulkan=freedreno, llvm=disabled,
c/cpp_link_args 带 -L u1prefix/lib -llog -lcutils -lnativewindow -static-libstdc++ --undefined-version)
- lib64/dri/msm_dri.so            (gallium megadriver, 上游 msm DRM 渲染节点)
- lib64/hw/msm_dri.so             (sphal 搜索路径对冲, 与 dri/ 同体)
- lib64/hw/vulkan.freedreno.so    (turnip)
- lib64/egl/libEGL_mesa.so / libGLESv2_mesa.so / libGLESv1_CM_mesa.so
- lib64/libglapi.so
- lib64/libgbm_mesa.so (+.1 同体, 与 msm_dri 同树构建, 含 msm_drm->msm 驱动名映射与 /vendor/lib64/dri 搜索路径)
- libEGL_mesa.so 包含 minigbm gralloc4 多 fd 句柄场景下 getter3 平面数钳制修复
🩸NDK 版 libnativewindow 是阉割版: ANativeWindow_dequeue/queue/getHardwareBuffer 需平台库
  (本树未携带, 由设备 /system/lib64/libnativewindow.so 运行时供给)。

## ⚠️ 幽灵文件警示
zip vendor 内曾存在 proprietary-files.txt 未列的 CLO 显示件(hwcomposer.sdm710.so/
gralloc.sdm710.so/composer@2.3-service 等, 货源在 F 盘构建环境树, 本树不可见)。
镜像级剥离由 k73 tools/_k73_u1_vendor_surgery.sh 兜底; 若未来全量构建报
vendor/lib64/libdrm.so 等重复拷贝冲突, 先找幽灵货源再排本树。

## 属性(vendor.prop, 设备树)
ro.hardware.egl=mesa / ro.hardware.vulkan=freedreno / ro.hardware.hwcomposer=drm
