# SPDX-License-Identifier: Apache-2.0
# The engine and its adapter are a pair: never install an unverified build.
pbem00_apm_dir := vendor/oppo/PBEM00/opensource/audio-preprocessing
pbem00_apm_out := $(TARGET_OUT_INTERMEDIATES)/audio-preprocessing
pbem00_apm_pin := device/oppo/PBEM00/audio-aidl/effects/native/ModernPreprocessing.h
pbem00_apm_lib := lib64/soundfx/libaudio_preprocessing_webrtc.so
pbem00_apm_built := $(pbem00_apm_out)/vendor/$(pbem00_apm_lib)
pbem00_apm_installed := $(TARGET_OUT_VENDOR)/$(pbem00_apm_lib)
pbem00_apm_notice := $(pbem00_apm_out)/NOTICE.txt
pbem00_apm_inputs := $(addprefix $(pbem00_apm_dir)/,audio-preprocessing.mk build.py sources.txt apm_log.h exports.map) \
    $(pbem00_apm_pin)
ifneq ($(strip $(PBEM00_AUDIO_NDK)),)
pbem00_apm_inputs += $(PBEM00_AUDIO_NDK)/source.properties
endif

# Track the actual source, header and license inputs used by the cross build.
ifneq ($(filter grouped-target,$(.FEATURES)),)
-include $(pbem00_apm_out)/apm.d
$(pbem00_apm_built) $(pbem00_apm_notice) &: $(pbem00_apm_inputs)
else
$(call include-depfile,$(pbem00_apm_out)/apm.d,$(pbem00_apm_built))
$(pbem00_apm_built): .KATI_IMPLICIT_OUTPUTS := $(pbem00_apm_notice)
$(pbem00_apm_built): $(pbem00_apm_inputs)
endif
	$(hide) test -n "$(PBEM00_AUDIO_NDK)" || { printf '%s\n' 'Set PBEM00_AUDIO_NDK to Android NDK r26b'; exit 1; }
	$(hide) python3 -I $(pbem00_apm_dir)/build.py --android-top . --ndk "$(PBEM00_AUDIO_NDK)" \
	    --adapter-header $(pbem00_apm_pin) --out $(pbem00_apm_out)

$(eval $(call copy-one-file,$(pbem00_apm_built),$(pbem00_apm_installed)))
$(call declare-license-metadata,$(pbem00_apm_built),SPDX-license-identifier-Apache-2.0 \
    SPDX-license-identifier-BSD SPDX-license-identifier-MIT SPDX-license-identifier-Zlib legacy_notice,\
    notice,$(pbem00_apm_notice),WebRTC audio preprocessing,$(pbem00_apm_dir))
$(call declare-copy-target-license-metadata,$(pbem00_apm_installed),$(pbem00_apm_built))
ALL_DEFAULT_INSTALLED_MODULES += $(pbem00_apm_installed)
