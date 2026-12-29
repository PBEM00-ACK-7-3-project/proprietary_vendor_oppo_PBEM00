# OPPO R17 · Vendor

`vendor/oppo/PBEM00` 同时保存两类输入：设备仍依赖的原厂文件，以及能够从源码构建的替代组件。两者的维护方式不同。**新增实现放在 `opensource/`，不要把本地编出的库复制进 `proprietary/`。**

## 源码组件

| 组件 | 从哪里读起 |
| --- | --- |
| [Mesa](opensource/mesa/) | [显示集成说明](docs/display.md) 与 [mesa.mk](opensource/mesa/mesa.mk) 描述图形栈的构建和安装关系。 |
| [WebRTC 音频预处理](opensource/audio-preprocessing/README.md) | [audio-preprocessing.mk](opensource/audio-preprocessing/audio-preprocessing.mk) 负责接入设备构建，音频 HAL 本身在设备仓。 |
| [SSC 传感器](opensource/sensors-ssc/) | Sensors AIDL V3、只读 FastRPC Registry 与可选 [SensorLab](opensource/sensors-ssc/sensorlab/)；依赖与接口版本见 [sources.txt](opensource/sensors-ssc/sources.txt)。 |
| [QRTR](opensource/qrtr/)、[rmtfs](opensource/rmtfs/)、[pd-mapper](opensource/pd-mapper/) | 参阅 [QRTR 栈](docs/qrtr-stack.md)，同时核对内核提供的通信和共享内存接口。 |
| [QSEE](opensource/qsee/) | 参阅 [组件说明](opensource/qsee/README.md) 和 [跨组件集成说明](docs/qsee.md)。 |

[`PBEM00-vendor.mk`](PBEM00-vendor.mk) 是产品集成入口。[Android 设备树](https://github.com/PBEM00-ACK-7-3-project/android_device_oppo_PBEM00) 的 `device.mk` 引入它，`Android.mk` 另行引入 Mesa 和音频预处理的构建规则。三个配套仓库的检出路径见 [本地 manifest](https://github.com/PBEM00-ACK-7-3-project/manifest)。

## SSC 传感器

[`opensource/sensors-ssc/Android.bp`](opensource/sensors-ssc/Android.bp) 定义 `android.hardware.sensors-service.ssc`，通过 QRTR 提供 Sensors AIDL V3。独立的 `sns-registry` 服务在启动时只读加载配置与校准文件，降权后通过 FastRPC 响应 DSP 请求；空闲时阻塞等待，不定时轮询，也不依赖采集客户端存活。

HAL 静态编入冻结的 AIDL 接口、FMQ、SystemSuspend 客户端和 C++ 运行库，动态链接稳定的 Android 系统接口，不依赖旧 VNDK APEX，也不附带私有运行库目录。是否采用共享库应按组件的 ABI 边界和整体资源占用决定，不能用静态链接替代跨分区接口约束。板级选型、旧服务退役和 SELinux 访问规则由 Device 仓维护。

### 独立构建

在 Android 源码树根目录执行。`ANDROID_TOP` 指向具备对应冻结接口及平台支持源码的目标树；`CLANG` 是带 Android 平台 libc++ 静态归档的 Clang 目录，`AIDL` 是 AIDL 编译器，`CRT` 是 ARM64 Bionic 启动对象目录，`SYSTEM_LIBS` 提供目标系统的稳定链接库，`OUT` 必须位于源码仓之外。接口版本、哈希及实际平台源码输入见 [sources.txt](opensource/sensors-ssc/sources.txt)。

```sh
python3 -I vendor/oppo/PBEM00/opensource/sensors-ssc/build.py \
    --aosp "$ANDROID_TOP" --clang "$CLANG" --aidl "$AIDL" \
    --crt "$CRT" --system-libs "$SYSTEM_LIBS" --out "$OUT/native"
```

构建器不运行 Soong，不下载安装二进制，不操作设备；产出 HAL 和 Registry 可执行文件。`--headers` 可指定单独的目标平台头文件树，`--sensors-api` 可指定 Sensors V3 的冻结 AIDL 快照。两者仍须与目标接口及源码配套，不能用旧系统的同名 C++ 共享库替代静态实现。

### 可选采集客户端

[`PBEM00SensorLab`](opensource/sensors-ssc/sensorlab/Android.bp) 是使用 Android `SensorManager` 的普通应用，版本为 1.5.0，不随产品默认安装。它不需要工程台、ADB root 或私有 JNI 库；可读取应用内保存的旧版记录。

使用 Android 36 的公开 `android.jar`、SDK Build Tools 与 JDK 17 或更新版本独立构建：

```sh
bash vendor/oppo/PBEM00/opensource/sensors-ssc/sensorlab/build-apk.sh \
    "$ANDROID_JAR" "$BUILD_TOOLS" "$JAVA_HOME" "$OUT/apk"
```

默认只生成未签名 APK。需要签名时，在命令末尾附加外部 `KEY_PK8` 与 `CERT_PEM` 路径；构建器不生成密钥，签名材料不得加入仓库。Linux 和 WSL 可使用该脚本，WSL 同时支持 Windows JDK。

## 原厂依赖

[提取清单](https://github.com/PBEM00-ACK-7-3-project/android_device_oppo_PBEM00/blob/lineage-24.0/proprietary-files.txt) 标注的固件来源为 `PBEM00-user 10 QKQ1.190918.001 1638515255 release-keys`。这描述的是存量文件来源，不是目标系统版本，也不表示每个文件都有独立的校验值。

USB 端口和 Gadget 由设备仓的 [TCPM / ConfigFS AIDL 服务](https://github.com/PBEM00-ACK-7-3-project/android_device_oppo_PBEM00/tree/lineage-24.0/usb) 提供，分别对齐 Android 17 的 V4 与 V2。网络共享使用 Android 标准软件/BPF 路径；本仓不再安装旧 `qti`、`dataqti.rc` 和 `ipacm-diag.rc`，避免启动依赖下游 USB/IPA 节点的守护进程。存量提取件是否保留与是否安装是两回事，产品装配以 `PBEM00-vendor.mk` 为准。

替换旧组件时，一并检查提取清单、产品安装规则、依赖旧库的模块、启动项和接口声明。存量文件保留原有权利归属；第三方源码请保留许可证、上游版本和本地修改说明。

## 提交前检查

在 Android 源码树根目录，对准备提交的暂存区执行：

```sh
check=vendor/oppo/PBEM00/tools/check-source.py
python3 -I "$check" --repo vendor/oppo/PBEM00
python3 -I "$check" --repo device/oppo/PBEM00
```

检查已提交的改动时，给每条命令追加 `--base` 和对应仓库的基线提交号。检查器只检查文件和提交范围；还需验证组件能否独立构建、目标 ABI 和动态依赖是否匹配，以及设备上实际加载的是哪份实现。

详细要求见 [CONTRIBUTING.md](CONTRIBUTING.md)。构建目录、日志和测试包放在仓库外；内核模块由对应内核构建交付。
