# SPDX-License-Identifier: Apache-2.0
# One cross build supplies GBM, EGL and the DRI driver with a shared interface version.
pbem00_mesa_dir := vendor/oppo/PBEM00/opensource/mesa
pbem00_mesa_out := $(TARGET_OUT_INTERMEDIATES)/pbem00_mesa
pbem00_mesa_drm := vendor/oppo/PBEM00/proprietary/vendor/lib64/libdrm.so
pbem00_mesa_files := \
    dri/msm_dri.so \
    egl/libEGL_mesa.so \
    egl/libGLESv1_CM_mesa.so \
    egl/libGLESv2_mesa.so \
    hw/msm_dri.so \
    hw/vulkan.freedreno.so \
    libgbm_mesa.so \
    libgbm_mesa.so.1 \
    libglapi.so
pbem00_mesa_outputs := $(addprefix $(pbem00_mesa_out)/vendor/lib64/,$(pbem00_mesa_files))
# The outer build must also notice changes to headers used by the inner Ninja build.
pbem00_mesa_headers := $(addsuffix /include,frameworks/native/libs/arect \
    frameworks/native/libs/nativebase frameworks/native/libs/nativewindow \
    hardware/libhardware system/core/libcutils system/core/libsync system/core/libsystem \
    system/core/libutils system/core/libutils/binder system/logging/liblog)
pbem00_mesa_inputs := $(pbem00_mesa_dir)/build.py $(pbem00_mesa_dir)/mesa.mk \
    $(pbem00_mesa_drm) external/libdrm/meson.build \
    $(wildcard external/libdrm/*.h external/libdrm/include/drm/*.h) \
    $(sort $(shell find -L $(pbem00_mesa_headers) -name '*.h' -type f)) \
    $(sort $(shell find $(pbem00_mesa_dir)/upstream -type f))
ifneq ($(strip $(PBEM00_MESA_NDK)),)
pbem00_mesa_inputs += $(PBEM00_MESA_NDK)/source.properties
endif
ifneq ($(strip $(PBEM00_MESA_PLATFORM_LIB64)),)
pbem00_mesa_inputs += $(addprefix $(PBEM00_MESA_PLATFORM_LIB64)/,libc.so libdl.so libm.so \
    libz.so liblog.so libcutils.so libhardware.so libnativewindow.so libsync.so)
endif

# Kati translates implicit outputs to a single Ninja edge. GNU Make 4.3+ can
# exercise the same rule independently using grouped targets.
ifneq ($(filter grouped-target,$(.FEATURES)),)
$(pbem00_mesa_outputs) &: $(pbem00_mesa_inputs)
else
pbem00_mesa_primary := $(firstword $(pbem00_mesa_outputs))
$(pbem00_mesa_primary): .KATI_IMPLICIT_OUTPUTS := $(filter-out $(pbem00_mesa_primary),$(pbem00_mesa_outputs))
$(pbem00_mesa_primary): $(pbem00_mesa_inputs)
endif
	$(hide) test -n "$(PBEM00_MESA_NDK)" && test -n "$(PBEM00_MESA_PLATFORM_LIB64)" || \
	    { printf '%s\n' 'Set PBEM00_MESA_NDK and PBEM00_MESA_PLATFORM_LIB64 for Mesa'; exit 1; }
	$(hide) python3 -I $(pbem00_mesa_dir)/build.py --android-top . \
	    --ndk "$(PBEM00_MESA_NDK)" --platform-lib64 "$(PBEM00_MESA_PLATFORM_LIB64)" \
	    --libdrm $(pbem00_mesa_drm) --out $(pbem00_mesa_out)

$(foreach f,$(pbem00_mesa_files),$(eval $(call copy-one-file,\
    $(pbem00_mesa_out)/vendor/lib64/$(f),$(TARGET_OUT_VENDOR)/lib64/$(f))))
ALL_DEFAULT_INSTALLED_MODULES += $(addprefix $(TARGET_OUT_VENDOR)/lib64/,$(pbem00_mesa_files))
