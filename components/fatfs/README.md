# fatfs（覆盖内置组件）

本目录是 **ESP-IDF v5.5 `components/fatfs` 的副本**，唯一目的：把 `src/ffconf.h`
里的 `FF_FS_EXFAT` 从 `0` 改成 `1`，让设备能挂载 exFAT 格式的 SD 卡。

## 为什么要复制而不是改 `$IDF_PATH`

- 上游 ESP-IDF 把 `FF_FS_EXFAT` 写死为 `0`，且**没有** Kconfig 开关。写
  `CONFIG_FATFS_FS_EXFAT=y` 会被 kconfgen 静默丢弃（符号不存在）。
- `FF_FS_EXFAT` 会改变 `FATFS` / `FIL` / `DIR` 结构体布局，只改头文件不重编
  `libfatfs.a` 是不可行的；必须整份重编。
- ESP-IDF 的组件搜索顺序是「项目组件 > EXTRA_COMPONENT_DIRS > managed_components
  > IDF 组件」。因此项目里的同名 `components/fatfs` 会覆盖内置组件，`$IDF_PATH`
  保持原样——换机器、换 IDF 安装目录都不需要手工补丁。

## 改动内容（与 IDF v5.5 的差异）

只有一处：`src/ffconf.h` 的 `FF_FS_EXFAT 0 → 1`。

`FF_USE_LFN` 由 Kconfig `CONFIG_FATFS_LFN_HEAP=y` 提供，值为 2，满足 exFAT 对
长文件名的要求。`FF_LBA64` 保持 0：exFAT 卷大于 2 TB 才需要它，SD 卡用不到。

## 升级 ESP-IDF 时怎么办

1. 把新版本 `$IDF_PATH/components/fatfs` 重新复制过来，删掉
   `test_apps/`、`host_test/`、`test_fatfsgen/`、`sbom.yml`。
2. 在新 `src/ffconf.h` 里重新把 `FF_FS_EXFAT` 改成 `1`，并保留本文件。
3. 全量重编（`idf.py fullclean && idf.py build`），确认没有新的编译警告。
4. 上机挂 exFAT 卡确认能枚举目录、能播放；不能只看编译通过。

## 许可与专利

FatFs 作者 ChaN 的许可允许在保留版权声明的前提下使用与修改（见
`src/00readme.txt`）。exFAT 本身涉及 Microsoft 的专利；ESP-IDF 文档在提到
启用 exFAT 时也明确要求自行评估授权。本项目为个人设备固件，按原样使用；
若要分发商业产品，先解决 exFAT 授权。
