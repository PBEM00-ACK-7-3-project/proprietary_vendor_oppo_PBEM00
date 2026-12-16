# QRTR 栈集成

[qrtr](../opensource/qrtr/)、[rmtfs](../opensource/rmtfs/) 与 [pd-mapper](../opensource/pd-mapper/) 以独立组件维护。设备产品已选择源码模块，依赖内核启用 QRTR、rmtfs_mem 和通往 modem 的 qrtr-glink。不要在缺少这些接口的原厂 4.9 内核上替换 EFS 服务。

## 集成对照（旧提取清单的行号仅供追溯）

1. device.mk 增 `PRODUCT_PACKAGES += qrtr-ns qrtr-cfg qrtr-lookup libqrtr rmtfs pd-mapper`
2. PBEM00-vendor.mk 删 6 行拷贝规则：pd-mapper(82)/qrtr-cfg(88)/qrtr-lookup(89)/
   qrtr-ns(90)/rmt_storage(93)/libqrtr.so(894)（行号为翻转前快照，删前复核）
3. proprietary-files.txt 删 6 行：922/924/925/926/928/955，并删 proprietary/ 内对应 blob 文件
4. init/init.qcom.rc：`service vendor.rmt_storage` 二进制路径改
   `/vendor/bin/rmtfs -o /dev/block/by-name -P`（服务名与其余属性不变）
5. 验收判据：
   - `qrtr-lookup` 列出 servreg 服务（service 64 / ver 257）与 RMTFS 服务
   - rmtfs 收到 modem RMTFS_OPEN 并映射 modemst1/2、fsc、fsg、oppostanvbk、oppodycnvbk
   - modem/adsp/cdsp 重启（SSR）观察 ≥10 分钟零异常
   - EFS 写入持久（modemst1/2 mtime 随注册变化）

## 设备补丁依据（已验证事实）

- rmtfs storage.c：modem 请求串 `/oppo/oppostanvbk|/oppo/oppodycnvbk|/oppo/oem_partion`
  （stock blob strings 实存，且无 /oem/nvbk/*），by-name 标签 oppostanvbk=sdf3、
  oppodycnvbk=sdf2（设备实测）
- pd-mapper：jsn 实位 /vendor/firmware_mnt/image/{adspr,adspua,cdspr,modemr,modemuw}.jsn；
  NDK 产物设备实测枚举 9 条 service→PD（adsp 74 / cdsp 76 / modem 180）后死于
  AF_QIPCRTR（预期内核边界）
- blob 时代 OPPO 私有行为（uio/glink 通道、/proc/oppoVersion 门控、modemst 擦除逻辑）
  有意放弃，逐条裁决见三份石头报告
