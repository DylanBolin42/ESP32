# 设备主密钥（MKEK）预置仪式

本文件描述如何为一台 ESP32-S3-Touch-AMOLED-1.8 烧入主密钥所需的 eFuse 密钥块。

**这几条命令一经执行就不可撤销。** 请先通读全文，再按顺序执行。

设计依据见 `docs/superpowers/specs/2026-10-03-mkek-hardening-design.md`。

---

## 1. 这是在做什么

固件不保存主密钥，而是每次请求时由 eFuse 中一枚 256 位密钥派生：

```
MKEK = HMAC-SHA256(eFuse BLOCK_KEY5, "ctap2-mkek-v1")
```

密钥块设 `HMAC_UP` 用途并加**读保护**。读保护生效后，**连本设备固件也读不回那 32 字节**——
只有 HMAC 外设能拿它做运算。所以 flash 里没有任何秘密，读走 flash 得不到伪造凭据的能力。

固件只读 eFuse，不写。烧写必须由人在这台主机上显式执行——不可逆的动作刻意落在固件的能力范围之外。

## 2. 前置条件

```bash
. /home/bolin/esp/esp-idf/export.sh
ESPEFUSE="$IDF_PATH/components/esptool_py/esptool/espefuse.py"
PORT=/dev/ttyACM0
```

先确认固件已经**在未烧 eFuse 的状态下刷过并验证过拒绝行为**：把当前固件刷到未烧
eFuse 的板子上，确认启动日志出现"eFuse 密钥块为空 → 认证器不可用"与
"MakeCredential / GetAssertion 一律拒绝"，且 `GetInfo` 仍能应答（串口模式直接看
`idf.py monitor` 日志，HID 模式用 `ctaphid_client.py --log` 或 `tools/read-ctaplog.sh` 取日志）。
顺序不能颠倒：先证明它会拒绝，再烧。烧完就再也回不到"未预置"状态了。

## 3. 仪式

### 3.1 记录当前状态

```bash
python "$ESPEFUSE" --chip esp32s3 -p $PORT summary > efuse-before-$(date +%Y%m%d-%H%M%S).txt
```

存档。事后要能证明烧之前这块是什么样。

### 3.2 确认 BLOCK_KEY5 空闲

```bash
python "$ESPEFUSE" --chip esp32s3 -p $PORT summary | grep -i "BLOCK_KEY5\|KEY_PURPOSE_5"
```

期望：该块内容全零，`KEY_PURPOSE_5` 为 `USER`。
若已被占用，**停下来**——不要覆盖，本设计固定用 KEY5 是为了给 Secure Boot v2 与 flash 加密留出 KEY0–KEY2。

### 3.3 生成密钥

`espefuse burn_key` 只接受文件路径（不支持管道），所以密钥必须先落盘：

```bash
umask 077
openssl rand 32 > /tmp/mkek-key.bin
```

### 3.4 烧写

```bash
python "$ESPEFUSE" --chip esp32s3 -p $PORT burn_key BLOCK_KEY5 /tmp/mkek-key.bin HMAC_UP
```

`burn_key` **默认同时加读保护与写保护**（关掉要显式写 `--no-read-protect` / `--no-write-protect`）。
两个保护位都必须保留默认值，不要关掉任何一个：

- 关掉读保护 → 根密钥可被固件读出，与本设计的前提直接冲突，固件会拒绝工作。
- 关掉写保护 → 密钥块可被覆写。

命令会要求确认，会打印 `This is an irreversible operation.` 之后等待输入。看清块号与用途再确认。

### 3.5 销毁宿主机上的密钥副本

```bash
shred -u /tmp/mkek-key.bin
```

确认 `/tmp/mkek-key.bin` 已不存在。

### 3.6 复核

```bash
python "$ESPEFUSE" --chip esp32s3 -p $PORT summary | grep -i "BLOCK_KEY5\|KEY_PURPOSE_5\|RD_DIS\|WR_DIS"
```

期望：
- `KEY_PURPOSE_5` = `HMAC_UP`
- `BLOCK_KEY5` 的读保护位已置（通常显示为 `RD_DIS: 1` 或该块的 `read_protection` 为 enabled）
- 该块的写保护位已置

再断电重上电（**不是**重新刷写），观察启动日志。

## 4. 验收

### 4.1 正常工作

固件要用 **USB HID 模式**构建（CTAPHID 与浏览器都需要它）：

```bash
. /home/bolin/esp/esp-idf/export.sh
idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hid" -p $PORT flash
```

**HID 模式下没有串口控制台**——不要用 `idf.py monitor`，那样只会看到空白。断电重上电后，
用下面任一条通道取启动日志：

```bash
python components/ctap2/host_test/ctaphid_client.py --log     # USB 能枚举时
tools/read-ctaplog.sh $PORT                                    # 需要 ROM 下载模式
```

应出现：

```
I (xxxx) MKEK: 主密钥已由 eFuse 派生
I (xxxx) CTAP2_GLUE: CTAP2 已接入本板环境（用户到场=BOOT 键，主密钥=eFuse 派生）
```

然后在 webauthn.io 上注册 + 登录。
**注意**：切换到派生式之后 MKEK 变了，此前注册的凭据**全部失效**（浏览器会显示为认不出的凭据），需要重新注册。这是预期行为，不是缺陷。

### 4.2 决定性验收：全片擦除后仍能登录

1. 擦掉整片 flash（NVS、分区表、固件全没了）：
   ```bash
   python -m esptool --chip esp32s3 -p $PORT erase_flash
   ```
2. 重新刷入固件（**同样要带 HID 配置**）：
   ```bash
   idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hid" -p $PORT flash
   ```
3. 用**同一枚凭据**在 webauthn.io 上登录。

必须成功。这一条同时证明两件事：主密钥确实来自 eFuse；flash 里确实不存在任何决定主密钥的秘密。
**这是本设计要的那一条**，其余验收都是它的辅助。

### 4.3 反向验收：改常量必须改变主密钥

不做这一步的话，4.2 有个漏洞：如果代码其实一直用着某个残留在 flash 里的旧值，4.2 也会通过。

1. 改一个字节：把 `components/mkek/priv_include/mkek_policy.h` 里的
   `#define MKEK_DERIVE_CONTEXT "ctap2-mkek-v1"` 改成 `"ctap2-mkek-v2"`。
   只改这一个字符，`MKEK_DERIVE_CONTEXT_LEN` 保持 13（新串同样 13 字节，
   所以编译期断言仍然成立，改动是静默生效的——这正是它危险的地方）。
2. 重刷（带 HID 配置：`idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hid" -p $PORT flash`），
   用同一枚凭据登录，**必须失败**。
3. 改回 `"ctap2-mkek-v1"`，重刷，确认登录恢复。

顺带确认宿主侧用例仍然通过（它锁住了上下文的内容与长度）：
```bash
cd components/mkek/host_test && ./run.sh
```
第 2 步改动后这条用例**应当失败**，改回后应当恢复——这也是一条便宜的交叉印证。

### 4.4 确认 flash 中无明文密钥

用 `esptool read_flash` 读出 nvs 分区、再用 `nvs_tool.py` 列出键，确认 `ctap2`
命名空间下没有 `mkek` 条目（偏移量先用 `idf.py partition-table` 确认）。本仪式完成后应再跑一次。

## 5. 残余风险（必读）

### 5.1 能写 flash 的攻击者可以取走 MKEK

**eFuse 保护的是「密钥不被读出」，不是「密钥不被使用」。** HMAC 外设对任何在这颗芯片上
运行的固件都是开放的。能写 flash 的攻击者可以刷入自己的固件，在其中调用 `esp_hmac_calculate()`
把派生出的 MKEK 通过 USB 直接吐出来。

本设计针对的威胁模型是**防物理读取**（拆下 flash 读、或用 `esptool read_flash`），在这个模型下是达标的。
但同一个能拿到板子的人通常也能写 flash，所以这条必须摆在明面上。

要堵死它需要 **Secure Boot**（只运行签名固件）。那是叠加的，不改变本设计；它自身也不可逆，
因此没有顺手带进来。要加则单独设计。

### 5.2 密钥无法备份，损坏即永久失效

读保护之后连我们自己也读不回那 32 字节，因此无法备份。该块若损坏，全部凭据将永久不可用。

### 5.3 本设计不防「拿到设备后直接使用它」

本设备没有 PIN，用户到场仅靠 BOOT 键。因此拿到设备的人可以为任意已注册站点完成签名。
PIN / 生物识别是另一个子系统，不在本次范围内。
