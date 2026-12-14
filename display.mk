# SPDX-License-Identifier: Apache-2.0
# Existing display services and platform libraries, separate from the
# generated extraction list. The Mesa drivers are built by opensource/mesa.
PRODUCT_COPY_FILES += \
    vendor/oppo/PBEM00/proprietary/vendor/bin/hw/android.hardware.graphics.composer@2.4-service:$(TARGET_COPY_OUT_VENDOR)/bin/hw/android.hardware.graphics.composer@2.4-service \
    vendor/oppo/PBEM00/proprietary/vendor/bin/hw/android.hardware.graphics.allocator@4.0-service.minigbm_gbm_mesa:$(TARGET_COPY_OUT_VENDOR)/bin/hw/android.hardware.graphics.allocator@4.0-service.minigbm_gbm_mesa \
    vendor/oppo/PBEM00/proprietary/vendor/etc/init/android.hardware.graphics.composer@2.4-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/android.hardware.graphics.composer@2.4-service.rc \
    vendor/oppo/PBEM00/proprietary/vendor/etc/init/android.hardware.graphics.allocator@4.0-service.minigbm_gbm_mesa.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/android.hardware.graphics.allocator@4.0-service.minigbm_gbm_mesa.rc \
    vendor/oppo/PBEM00/proprietary/vendor/lib64/hw/hwcomposer.drm.so:$(TARGET_COPY_OUT_VENDOR)/lib64/hw/hwcomposer.drm.so \
    vendor/oppo/PBEM00/proprietary/vendor/lib64/hw/android.hardware.graphics.mapper@4.0-impl.minigbm_gbm_mesa.so:$(TARGET_COPY_OUT_VENDOR)/lib64/hw/android.hardware.graphics.mapper@4.0-impl.minigbm_gbm_mesa.so \
    vendor/oppo/PBEM00/proprietary/vendor/lib64/libdrm.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libdrm.so \
    vendor/oppo/PBEM00/proprietary/vendor/lib64/libgbm_mesa_wrapper.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libgbm_mesa_wrapper.so \
    vendor/oppo/PBEM00/proprietary/vendor/lib64/libminigbm_gralloc_gbm_mesa.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libminigbm_gralloc_gbm_mesa.so
