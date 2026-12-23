# OPPO R17 · Vendor

`vendor/oppo/PBEM00` 同时保存两类输入：设备仍依赖的原厂文件，以及能够从源码构建的替代组件。两者的维护方式不同。**新增实现放在 `opensource/`，不要把本地编出的库复制进 `proprietary/`。**

## 源码组件

| 组件 | 从哪里读起 |
| --- | --- |
| [Mesa](opensource/mesa/) | [显示集成说明](docs/display.md) 与 [mesa.mk](opensource/mesa/mesa.mk) 描述图形栈的构建和安装关系。 |
| [WebRTC 音频预处理](opensource/audio-preprocessing/README.md) | [audio-preprocessing.mk](opensource/audio-preprocessing/audio-preprocessing.mk) 负责接入设备构建，音频 HAL 本身在设备仓。 |
| [QRTR](opensource/qrtr/)、[rmtfs](opensource/rmtfs/)、[pd-mapper](opensource/pd-mapper/) | 参阅 [QRTR 栈](docs/qrtr-stack.md)，同时核对内核提供的通信和共享内存接口。 |
| [QSEE](opensource/qsee/) | 参阅 [组件说明](opensource/qsee/README.md) 和 [跨组件集成说明](docs/qsee.md)。 |

[`PBEM00-vendor.mk`](PBEM00-vendor.mk) 是产品集成入口。[Android 设备树](https://github.com/PBEM00-ACK-7-3-project/android_device_oppo_PBEM00) 的 `device.mk` 引入它，`Android.mk` 另行引入 Mesa 和音频预处理的构建规则。三个配套仓库的检出路径见 [本地 manifest](https://github.com/PBEM00-ACK-7-3-project/manifest)。

## 原厂依赖

[提取清单](https://github.com/PBEM00-ACK-7-3-project/android_device_oppo_PBEM00/blob/lineage-24.0/proprietary-files.txt) 标注的固件来源为 `PBEM00-user 10 QKQ1.190918.001 1638515255 release-keys`。这描述的是存量文件来源，不是目标系统版本，也不表示每个文件都有独立的校验值。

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
