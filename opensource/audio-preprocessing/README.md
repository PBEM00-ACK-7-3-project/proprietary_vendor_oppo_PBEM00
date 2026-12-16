# WebRTC 音频预处理引擎

`libaudio_preprocessing_webrtc.so` 是供原生音效适配器加载的 ARM64 引擎，不是独立的 HAL。对外的降噪和回声消除由适配器通过 Audio Effect AIDL V4 发布。引擎使用 `AELI` C 接口，不向适配器暴露私有 C++ 运行库。

## 源码与许可

构建直接读取 LineageOS 24 / Android 17 平台源码，不从镜像或旧构建目录提取库。`sources.txt` 固定编译单元和链接顺序。以下为对应的源码修订：

| 项目 | Git 修订 |
| --- | --- |
| `frameworks/av` | `965b3f762126a6a9ee6ac7c93063ed5fb1e82337` |
| `external/webrtc` | `1895dc1134c158561e0ef668734d86d6bb20d993` |
| `external/pffft` | `9bc003aef1c0c120735aeeb1098ef830c265c98c` |
| `external/rnnoise` | `1295d6828459cc82c3c29cc5d7d297215250a74b` |
| `external/abseil-cpp` | `474258796bcf112de75a1f89d022ba80b6d0b746` |
| `hardware/libhardware` | `d7f13275b6a210f56110b46609a2e83b2feccd99` |
| `system/media` | `f150131cfd6d8dacecf86a3e0cded02d249296a4` |
| `system/core` | `65d661b1a536701e8b118be4e9728d7b5ca727c9` |

本目录构建和适配代码使用 Apache-2.0。上游源码保留各自的版权和许可。`build.py` 校验源文件、编译器实际读取的头文件以及上游许可和专利声明，按清单合并为输出目录中的 `NOTICE.txt`。发布引擎时须一并提供对应声明。对 `PreProcessing.cpp` 的改动只发生在输出目录：改用 NDK 日志接口，并限制异常跨越 C 回调边界。平台源码不改写。

## 构建和安装

在 Linux x86-64 上使用 Python 3.10 或更新版本和 Android NDK r26b（`26.1.10909125`）。从 Android 源码根目录执行。`PBEM00_AUDIO_NDK` 为 NDK 根目录，`OUT` 为专用的仓外输出目录；不要并发复用同一目录。目标为 Armv8-A + NEON，NDK 目标 API 30 与音频 AIDL 的平台代次无关。

```sh
: "${PBEM00_AUDIO_NDK:?}" "${OUT:?}"
python3 -I vendor/oppo/PBEM00/opensource/audio-preprocessing/build.py \
    --android-top . --ndk "$PBEM00_AUDIO_NDK" --out "$OUT" -j 3 \
    --adapter-header device/oppo/PBEM00/audio-aidl/effects/native/ModernPreprocessing.h
```

设备 `Android.mk` 包含 [audio-preprocessing.mk](audio-preprocessing.mk)，把经过校验的 `$OUT/vendor/lib64/soundfx/libaudio_preprocessing_webrtc.so` 安装到 `/vendor/lib64/soundfx/`。`apm.d` 记录实际依赖。更换 NDK、路径或平台修订时使用新输出目录。

适配器在加载前验证引擎完整 SHA-256。更新上游或编译配方时，可先在单独的空目录省略 `--adapter-header` 构建候选，复核源文件、指令集、导出及依赖，再更新适配器的 `kModernPreprocessingSha256`，带上该参数复编，并重建适配器。不要通过改名或跳过校验混用旧引擎、旧适配器和新配置。
