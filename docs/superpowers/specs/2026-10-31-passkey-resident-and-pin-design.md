# 从第二因子认证器到完整 passkey —— 设计

| | |
| :--- | :--- |
| 日期 | 2026-10-31 |
| 分支 | `feat/resident-credentials`（PR1） |
| 硬件 | Waveshare ESP32-S3-Touch-AMOLED-1.8（ESP32-S3R8，8 MB PSRAM / 16 MB flash） |
| IDF | v5.5 |
| 状态 | PR1 已实现，待上板验收；PR2 / PR3 未开工 |

---

## 1. 威胁模型与目标

与 `2026-10-03-mkek-hardening-design.md` 第 1 节一致，这里不重述，只补充本设计新增的部分。

**防的是**：

- 拿到设备、能读出 flash 内容的人——不得从 flash 里得到任何凭据私钥、站点标识或账号名；
- 拿到设备、想反复猜 PIN 的人——断电不能重置重试次数；
- 只想插上就用的人——用户必须物理到场（PR2 起还要求 PIN）。

**不防**：能**写** flash 的人。此项与 MKEK spec §8.1 同为能力边界，见本文件第 5 节。

**目标**：设备成为可在 Chrome / Safari / Windows Hello 上**一键登录**的 passkey，同时不丢失任何既有能力——平台上已保存的无状态凭据继续能登录，且这不再需要设备保存任何东西。

---

## 2. 现状：为什么无状态设计做不出 passkey

改造前设备是一个能用的**第二因子认证器**：USB HID、`GetInfo` / `MakeCredential` / `GetAssertion` 全部实现，Chrome 上注册与登录实测通过。

它缺的两块，同一个架构决定造成：

| 缺什么 | 代码证据 | 后果 |
| :--- | :--- | :--- |
| `rk`（常驻凭据） | `ctap2_core.c` 对 `rk=true` 直接返回 `UNSUPPORTED_OPTION`，`GetInfo` 声明 `rk:false` | 必须先输用户名，无法一键登录 |
| `uv`（用户验证） | `clientPin` 未实现，`GetInfo` 不声明 | WebAuthn 的 passwordless 登录要求 UV，本设备只能当第二因子 |

根因是**无状态设计**：凭据私钥加密后放进 93 字节的 credential ID 交给平台保存，设备上根本没有凭据。而可发现凭据（discoverable credential，即 passkey）的定义就是「凭据留在认证器上」。

**本设计推翻的既有决定**（`2026-10-03-mkek-hardening-design.md`）：§4.2「不做重置能力」、§9 把 `clientPin` 与 `authenticatorReset` 列为非目标。理由见第 6 节——有常驻凭据之后，reset 才第一次有了实际内容。

---

## 3. 设计

### 3.1 两条路径并存，按 `rk` 分流

| | 无状态（`rk=false`） | 常驻（`rk=true`） |
| :--- | :--- | :--- |
| 凭据 ID | `IV(12) ‖ GCM(版本 ‖ 私钥 ‖ rpIdHash) ‖ tag(16)` = **93 字节** | `标记(1) ‖ 槽位(2) ‖ 随机(13)` = **16 字节** |
| 凭据在哪 | 平台上 | 设备 flash（加密） |
| 换/擦设备 | 换设备仍可用 | **擦除即永久丢失** |
| 磁盘泄露 | 无 | 无（见 3.3） |

分流判据是**长度**（93 vs 16），标记字节 `0x02` 只是第二道判据。之所以不给无状态 ID 加类型前缀：那些 ID 已经存在平台上了，任何格式改动都会让用户已注册的凭据立刻失效。长度是唯一不可能冲突的判据——93 字节塞不进 16 字节的常驻 ID，反之亦然。

### 3.2 存储：独立 NVS 分区 `fidocreds`

```
fidocreds,  data, nvs,  0x430000,  0x80000,   # 512 KiB
```

**不移动任何现有分区偏移**（`nvs` 必须留在 `0x9000`，用户设备已经刷过）。用 `nvs_flash_init_partition()` 挂载，而不是塞进默认 `nvs`：那边只有 24 KiB，而且历史明文主密钥的清理逻辑依赖它的既有内容。

选 NVS 而非自建裸分区记录：掉电一致性、磨损均衡、坏块处理、半写处理都是 IDF 已经做对的，本项目最不该冒的风险就是自己写一份 flash 日志结构。代价是每条约 32 字节的条目开销与页内碎片，在 512 KiB / 64 条的规模下毫无影响。

- 命名空间 `cred`，键名 `c%02x`（槽位号）。
- 每条一个 blob，NVS 保证整条原子写入：要么在，要么不在，不会半条。
- **硬上限 64 槽位**。满了返回 `CTAP2_ERR_KEY_STORE_FULL (0x28)`，**绝不驱逐旧凭据**——静默丢别人的登录凭据是最坏的一种"容错"。

### 3.3 记录格式：定长头 + 加密载荷

记录 = 头(38) ‖ 载荷密文(N ≤ 277) ‖ GCM 标签(16)，最大 331，缓冲取 352。

**头**（整体作为 GCM 的 AAD）：

| 偏移 | 长度 | 字段 |
| ---: | ---: | :--- |
| 0 | 4 | magic `"CRV1"` |
| 4 | 1 | 格式版本（当前 1） |
| 5 | 1 | flags（bit0 = rk） |
| 6 | 2 | 槽位（大端，冗余存放用于自检） |
| 8 | 2 | 载荷长度（大端） |
| 10 | 16 | cred_id |
| 26 | 12 | GCM IV |

**载荷明文**：

| 偏移 | 长度 | 字段 |
| ---: | ---: | :--- |
| 0 | 32 | 凭据私钥标量 |
| 32 | 32 | rpIdHash |
| 64 | 2 | alg（大端 int16，ES256 = −7） |
| 66 | 1 | flags |
| 67 | 2 | user_id 长度 |
| 69 | 2 | user.name 长度 |
| 71 | 2 | user.displayName 长度 |
| 73 | 4 | sign_count（当前恒 0） |
| 77 | 8 | 创建时刻（本板无 RTC，恒 0） |
| 85 | ≤192 | `user_id ‖ name ‖ displayName` 原始字节 |

三个设计要点：

1. **头部参与认证**。magic、槽位、cred_id 全在 AAD 里，改一个字节就解密失败。记录被搬到别的槽位后无法使用，所以 reset 之后槽位复用不会让旧凭据"复活"。
2. **rpIdHash 与账号名都在密文里**。flash 只读泄露时，攻击者连「这台设备注册过哪些站点」都看不到。账号名往往就是邮箱，同理。代价是枚举可发现凭据时要逐条解密——64 条的 GCM 开销可忽略。
3. **槽位编进 ID**。private key 在 flash 上，按 ID 取一次要读一条 blob。全随机 ID 只能扫全部 64 条；把槽位写进 ID 是 O(1)。槽位不是秘密（它就是"第几条"），剩下 13 字节随机是为了 reset 后槽位复用时不与旧 ID 混淆；命中后还要逐字节比较记录里的 `cred_id`。

槽位不在 ID 里的那 13 字节随机数一旦被猜中，攻击者能做什么？什么也做不了——他仍然需要设备主密钥来解开记录，而记录本身受 HID 通道与用户到场保护。

### 3.4 落盘密钥：HKDF 域分离

```
PRK       = HMAC-SHA256(key = "ESP32-PK-CRED-VAULT-SALT-v1", msg = MKEK)
vault_key = HMAC-SHA256(key = PRK, msg = "ESP32-PK-CRED-VAULT-KEY-v1" ‖ 0x01)
```

这是 RFC 5869 的 Extract + 单块 Expand（L = 32）。`CONFIG_MBEDTLS_HKDF_C` 未启用，但 `MBEDTLS_MD_C` 无条件开启，用 `mbedtls_md_hmac` 自己拼，不为此改 sdkconfig。

**为什么必须另派生一把**：无状态路径的密钥就是裸 MKEK。若常驻记录也直接用 MKEK，两条互不相干的信任链就被拴在同一密钥上——任何一侧将来换密钥或换格式，另一侧都会跟着失效。

**无状态路径一行不改**：`ctap2_credential.c` 仍然直接用裸 MKEK，平台上已存的那批 93 字节 ID 因此继续有效。这条是硬约束，PR1 的上板验收第一条就是存量回归。

### 3.5 MakeCredential：先预检容量，再等用户到场

顺序：

1. 解析请求、载入 MKEK（不变）
2. 校验算法与选项：`rk=true` 现在允许
3. `excludeList` 校验：两种 ID 都试——93 字节解封后比 rpIdHash，16 字节按槽位读取后比 `cred_id` 字节
4. **`rk=true` 时先预检容量**（`alloc_slot`），满则立即 `KEY_STORE_FULL`
5. 等用户到场
6. 生成 P-256 密钥
7. `rk=true`：取 13 字节随机 → 组装记录 → 加密 → **写存储**；写成功之后才组装响应
8. `rk=false`：走原有无状态封装

第 4 步刻意放在第 5 步之前：存储满了要在**按下去之前**告诉用户，而不是让他白按一次再失败。这也让"满了"这条分支可以被宿主用例验收——断言用户到场回调根本没被调用。

第 7 步的顺序同理：**先写存储，成功后才发 ID**。反过来会签发一个平台会保存、设备却查不到的凭据——用户下次登录必然失败，且无法自行修复。

用户名超过 64 字节时**整条省略**而不是截断：截断可能把一个 UTF-8 多字节字符切成两半，平台拿到的就是一串非法编码。

### 3.6 GetAssertion 与 `getNextAssertion`

**allowList 为空**（一键登录的主路径）：

1. 扫描 64 个槽位，逐条解密，收集该 rpIdHash 的记录（最多带出 8 条）
2. 一条都没有 → `CTAP2_ERR_NO_CREDENTIALS`
3. 有 → 取第一条签名，响应带 `user`（0x04），条数大于 1 时带 `numberOfCredentials`（0x05）
4. 其余交给 `authenticatorGetNextAssertion (0x08)`

扫描时**遇到坏记录跳过并继续**，不中断整次枚举：一条记录损坏不该让其余凭据全部不可用。

**allowList 非空**：逐条按长度分流——93 字节走无状态解封，16 字节按槽位读取。两种格式互不干扰。

**`getNextAssertion` 状态机**：静态 pending 上下文，记录 rpIdHash / clientDataHash / flags / 待取 ID 列表 / 下标。四种失效条件缺一不可：

| 失效 | 触发点 |
| :--- | :--- |
| 取完最后一条 | 状态机自身，取走即清 |
| 收到任何其它 CTAP2 命令 | `ctap2_process()` 入口 |
| 主机撤销（CANCEL）或重新 INIT | `ctaphid.c` 调 `ctap2_abort_pending()` |
| 30 秒超时 | 状态机自身，时刻由调用方传入 |

没有 active 状态时请求 → `CTAP2_ERR_NOT_ALLOWED (0x30)`。

一条过期的 pending 会让**一次早已结束的操作继续产出签名**，所以第四项不是礼仪性的清理。时刻由调用方以微秒传入，因此"超时"这条分支能在宿主机上一行代码跑到，而不是靠等待。

静态变量之所以安全：CTAPHID 层保证同一时刻只有一个在途请求（`s_req_q` 深度 1 + `xQueueOverwrite`），`ctap2_process()` 只在单个工作线程里被调用。若将来允许多通道并发，这里必须改成按通道分配并加锁。

### 3.7 `authenticatorReset (0x07)` 的边界

- 需要用户到场（弹窗明确写出「THIS CANNOT BE UNDONE」）
- 清空：全部常驻凭据
- **不碰** eFuse 与 MKEK——那不可逆，清掉等于设备永久报废
- **无状态凭据不受影响**（它们不在设备上）。这一点必须写在文档与界面上，否则用户会以为 reset 收回了所有凭据

### 3.8 未注入后端时的降级

沿用 `ctap2_env.h` 既有原则：「忘记注入回调的构建必须是**不可用**的，而不是**无声地不安全**的」。

| 未注入 | 行为 |
| :--- | :--- |
| 凭据存储 | `GetInfo` 报 `rk:false`；`rk=true` 的注册被拒；无状态凭据不受影响 |

`credstore_init()` 失败时**不自动擦除分区**——那会静默丢掉用户全部凭据。组装点只是不注入后端，设备如实退回第二因子认证器，并在启动日志里说清原因。

### 3.9 分步交付

| 阶段 | 内容 | 状态 |
| :--- | :--- | :--- |
| PR1 | 常驻凭据存储 + `rk:true` + `getNextAssertion` + `reset` | 已实现，待上板验收 |
| PR2 | `clientPin(0x06)` v2 + `pinUvAuthToken` | 未开工 |
| PR3 | 设备端数字键盘（built-in UV） | 未开工 |

**PR2 的密钥派生**（`pinUvAuthProtocol 2`，已对照 python-fido2 源码核对；初稿写成协议 1 的 `SHA-256(x)` 是错的）：

```
x       = ECDH(设备私钥, 平台公钥).x
hmacKey = HKDF-SHA256(salt = 32×0x00, IKM = x, info = "CTAP2 HMAC key", L = 32)
aesKey  = HKDF-SHA256(salt = 32×0x00, IKM = x, info = "CTAP2 AES key",  L = 32)
```

长度：`pinAuth` 32 字节（V1 才是 16）、`newPinEnc` 80、`pinHashEnc` 32、`pinToken` 字段 48（令牌本体 32）。AES-256-CBC，随机 IV 前置于密文，无填充。

**重试计数必须跨断电持久化**：每次变化立即写回 NVS，且**写成功之后才返回错误**。`getPINToken` 的顺序还要更严——先把 `retries-1` 提交，**再**比较 PIN；反过来的话，攻击者能在「比较失败 → 尚未写回」的窗口里断电，白拿一次尝试。

**GetInfo 的声明要跟着 PR 走**，不能提前：`FIDO_2_1` 与 `uv:true` 在 PR3 可用之前不声明，否则平台会按声明来用，然后在我们不支持的地方失败。

---

## 4. 验收

### 4.1 宿主（无需硬件）

`components/ctap2/host_test/run.sh` 里的 `resident_test`，105 项检查：

- **凭据 ID 分类**：93 / 16 / 15 / 17 / 92 / 94 字节，16 字节但标记不符，NULL，0 长度
- **槽位编解码**：大端、越界（0 / 63 / 64）、标记被改
- **载荷编解码**：逐字段偏移、往返、空名字、长度字段不自洽、单字段超 64、组装侧超长、缓冲不足
- **记录头**：magic / 版本 / 槽位不符 / 载荷长度不自洽 / 过短 / 越界组装
- **`getNextAssertion` 状态机**：`count=1` 不建立状态、取尽即清、超时边界（`deadline-1` 有效 / `deadline` 失效）、显式清除、`count` 超上限、`next` 越界、重新建立覆盖旧状态

另有一份**独立实现**（`resident_reference.py`）按格式表重新编码载荷与记录头，与 C 的输出逐字节比对。理由：C 侧断言用的是 C 侧的偏移常量，常量本身写错时会「一致地错」。

`ctap2_resident.c`（用到主密钥的那一半）不在宿主用例里——宿主机上的 mbedtls 4.x 已移除 `gcm.h` / `cipher.h` / `ecdsa.h` 等旧接口，编不出来。它的验收靠上板。

### 4.2 上板（顺序即要求）

| 顺序 | 验证 | 为什么必须按这个顺序 |
| ---: | :--- | :--- |
| 1 | **先证明拒绝**：不接后端时 `GetInfo` 报 `rk:false`，`rk=true` 被拒 | 沿用 MKEK spec「先证明它拒绝，再证明它工作」 |
| 2 | 存量回归：已有的无状态凭据仍能登录 | 证明并存没有破坏旧格式 |
| 3 | webauthn.io 建可发现凭据 → **不输用户名**直接登录 | PR1 的决定性验收 |
| 4 | 同站点注册 3 个账号，观察 `numberOfCredentials` 与 `getNextAssertion` | 状态机 |
| 5 | 断电重插，passkey 仍在 | 持久性 |
| 6 | 填满 64 槽位后注册 → `KEY_STORE_FULL` 且**没有弹窗** | 容量预检先于用户到场 |
| 7 | reset：常驻凭据与 PIN 全消失，eFuse 未受影响，无状态凭据仍能登录 | reset 边界 |
| 8 | 导出 `0x430000..0x4B0000`，确认其中没有明文私钥、rpIdHash 或账号名 | 加密落盘不是"应该"，是要验的 |

第 8 步的做法：`esptool read_flash 0x430000 0x80000 dump.bin`，再用 `strings` 与已知的 rpIdHash / 用户名做 `grep`。**必须全部为 0 命中**。

---

## 5. 残余风险

| 风险 | 说明 |
| :--- | :--- |
| **常驻凭据擦除即永久丢失** | 无状态凭据"抹掉 flash 也不丢"的性质，对 rk 凭据不再成立。这是真实的回退，不是可以含糊过去的实现细节 |
| 能写 flash 的攻击者能取走常驻私钥 | 与 MKEK spec §8.1 同一条：需要 Secure Boot，仍未上 |
| 存储满了就是满了 | 64 条不驱逐。驱逐会让被驱逐者的登录**静默失败**，比明确报错更糟 |
| 一次 GetAssertion 最多带出 8 条 | 平台会自行分页请求；超过 8 条时后续靠 `getNextAssertion` 逐条取，而不是一次给全 |
| signCount 恒 0 | 同一 AAGUID 的无状态凭据本来就报 0，平台不可能依赖它；不做是为了省掉每次登录一次 flash 写。若将来要做，必须与 reset 语义一起重新设计 |
| 无状态凭据无法被 reset 收回 | 它们在平台上，设备没有任何手段触及。reset 之后它们仍然有效，靠 MKEK 派生保证只有本设备能签 |

---

## 6. 与既有 spec 的关系

- `2026-10-03-mkek-hardening-design.md` §4.2「不做重置能力」——**被本设计推翻**。有常驻凭据之后 reset 才有实际内容；MKEK 本身仍不可重置（不碰 eFuse），两者不矛盾。
- 同文件 §9 把 `clientPin` 与 `authenticatorReset` 列为非目标——**被本设计推翻**，PR2 实现。
- 同文件 §8.4「本设计不防拿到设备后直接使用它」——PR2 的 PIN 会把它变成「需要 PIN」，对本设备是改善；在 PR2 落地之前，这条仍然成立。
- `2026-10-03-amoled-security-prompt-design.md`——本设计沿用其弹窗接口，只新增 `UI_SECURITY_OP_RESET` 一种操作类型。

---

## 7. 非目标

- Secure Boot、flash 加密、NVS 加密（与 MKEK spec §9 一致，不可逆且会改变开发流程）
- `credentialManagement (0x0A)`：有了存储之后可做，但不在本次范围
- `largeBlobs (0x0C)`、`authenticatorConfig (0x0D)`
- 真实 signCount（见第 5 节）
- attestation：仍然只用 `"none"`
- 多用户 / 多 PIN
