# kmtaunlock —— Keymaster TA 解锁上锁工具

`kmtaunlock` 是一个运行在 **noavb + TWRP Recovery** 环境下的 Bootloader 解锁 / 上锁工具。
不需要 fastboot 命令，kmtaunlock 可以通过 QSEECom 调用高通 TEE 中的 **Keymaster TA** 私有命令，直接读写 TEE 侧持久化存储里的 `DeviceInfo` 解锁标志位。

- `kmtaunlock`：AArch64 可执行程序（只用系统自带库，不内嵌任何 .so）
- `kmtaunlock.sh`：程序启动脚本，做环境检查、调用程序、解锁/上锁后自动回读验证

> 脚本默认运行时目录为 `/tmp/kmtaunlock`。

- 作者：DeepSeek AI
- 修改、整理、命名、编译：TRAE AI
---

## 一、原理

### 1. 总体链路

```
TWRP Recovery (已上锁状态下借助 AVB 漏洞启动) + adb root (u:r:su:s0)
        │
        ▼
kmtaunlock
        │  dlopen 设备自带的 /vendor/lib64/libQSEEComAPI.so
        │  mkdir/ioctl /dev/dma_heap/qcom,qseecom(-ta) 分配 8KB 共享缓冲
        ▼
QSEECom_start_app("/vendor/lib64/", "keymaster64")
        │
        ▼
Keymaster TA (TEE 安全世界)
        ├─ 0x200  GET_VERSION                 查询 TA 版本
        ├─ 0x202  READ_KM_DEVICE_STATE        把 DeviceInfo 读入 dma-buf
        └─ 0x203  WRITE_KM_DEVICE_STATE       把改过的 DeviceInfo 写回
        │
        ▼
TEE 持久化存储（非块分区）中的 DeviceInfo 结构（魔数 "ANDROID-BOOT!"）
        │
        ▼
下次开机 ABL 读取该状态判断是否为解锁状态（橙色警告 / 允许非官方镜像）
```

### 2. 关键协议

| 项目 | 内容 |
|---|---|
| TEE 通道 | QSEECom（`libQSEEComAPI.so`），`QSEECom_send_modified_cmd` 共享 dma-buf |
| TA 候选 | `/vendor/lib64/keymaster64`、`/vendor/lib64/keymaster`、`/vendor/firmware/keymaster/{keymaster,keymaster64}` 等 6 组，逐个尝试 |
| `0x200 GET_VERSION` | 返回 `{status, ver.major, ver.minor, app.major, app.minor}`，用于确认 TA 可用 |
| `0x202 READ_KM_DEVICE_STATE` | 请求 `{0x202, 0, len, 0}`（16 字节）+ dma-buf fd，TA 将 DeviceInfo 写入 dma-buf；先试 8192 字节，失败再试 4096 |
| `0x203 WRITE_KM_DEVICE_STATE` | 同样的请求结构，把 dma-buf 中修改后的 DeviceInfo 写回 TA |
| 共享内存 | `/dev/dma_heap/qcom,qseecom`，失败回退 `/dev/dma_heap/qcom,qseecom-ta`，经 `DMA_HEAP_IOCTL_ALLOC` 分配 0x2000 字节并 `mmap` |
| DeviceInfo | 在 dma-buf 中按 4 字节对齐扫描 13 字节魔数 `ANDROID-BOOT!` 定位 |

`DeviceInfo` 字段偏移（相对于魔数起始处 `off`）：

| 偏移 | 字段 | 说明 |
|---|---|---|
| `off+0x0d` | `unlock` | 1 = 已解锁，0 = 上锁 |
| `off+0x0e` | `unlock_critical` | 1 = 允许刷 critical 分区 |
| `off+0x0f` | `charger` | 仅打印，不修改 |
| `off+0xa5` | `verity` | 仅打印，不修改 |

### 3. 三种模式

| 模式 | 行为 |
|---|---|
| `probe`（默认） | 只读：连接 TA、`GET_VERSION`、`READ`、定位并打印 DeviceInfo 字段，不写入 |
| `unlock` | 把 `off+0x0d`、`off+0x0e` 置 1，发 `0x203 WRITE` 写回 |
| `lock` | 把 `off+0x0d`、`off+0x0e` 置 0，发 `0x203 WRITE` 写回 |

### 4. 范围与特性

- **不改任何分区**（`vbmeta`/`boot`/`devinfo`等），只通过 TA 改 TEE 侧持久化存储中的 DeviceInfo ，恢复全分区也不会掉状态；
- 与 FRP 里的 OEM 解锁开关无关，不需要打开开发者选项的“OEM 解锁”；
- 与 fastboot 命令解锁等效；
- 需要通过 AVB 漏洞启动 TWRP Recovery ，才能使用本程序。

---

## 二、使用方法

### 1. 运行环境要求

- 已执行 AVB 漏洞，设备处于 noavb 状态；
- TWRP 的 `adb shell` 已是 root（`u:r:su:s0`）；
- `qseecomd` 在运行，设备存在 `/dev/smcinvoke`（或 `/dev/qseecom`）；
- 存在 `/dev/dma_heap/qcom,qseecom` 或 `/dev/dma_heap/qcom,qseecom-ta`；
- `/vendor/lib64/libQSEEComAPI.so` 及其依赖（`libdmabufheap.so`、`libqcbor.so`、`libminkdescriptor.so`、匹配的 `libc++.so` 等）在 TWRP 环境中完整可用。

### 2. 执行 AVB 漏洞，进入 TWRP 后推送

```bat
adb shell mkdir -p /tmp/kmtaunlock
adb push kmtaunlock /tmp/kmtaunlock/kmtaunlock
adb push kmtaunlock.sh /tmp/kmtaunlock/kmtaunlock.sh
adb shell "chmod 755 /tmp/kmtaunlock/kmtaunlock /tmp/kmtaunlock/kmtaunlock.sh"
```

### 3. 只读探测

```bat
adb shell "sh /tmp/kmtaunlock/kmtaunlock.sh probe"
```

正常输出示例：

```
=== 环境检查 ===
id: uid=0(root) ... context=u:r:su:s0
selinux: Enforcing
qseecomd: system ... qseecomd
--- 设备节点 ---
...
--- vendor 库 ---
... /vendor/lib64/libQSEEComAPI.so
=== 只读探测 ===
mode=probe
libQSEEComAPI=/vendor/lib64/libQSEEComAPI.so
dma heap=/dev/dma_heap/qcom,qseecom virt=0x... fd=4
start_app(path=/vendor/lib64/,name=keymaster64) rc=0 handle=0x...
  GET_VERSION rc=0 status=0 ver=3.0 app=3.124
  READ(buf=8192) rc=0 status=0 rsp_status=0 raw=00000000...
  DeviceInfo off=... magic=ANDROID-BOOT! unlock=0 critical=0 charger=... verity=...
probe rc=0
```

### 4. 解锁 BL

```bat
adb shell "sh /tmp/kmtaunlock/kmtaunlock.sh unlock"
```

成功输出 `BL解锁成功` / `Bootloader unlocked successfully.`。之后将修改过的分区表和分区恢复原状即可。

### 5. 上锁 BL

```bat
adb shell "sh /tmp/kmtaunlock/kmtaunlock.sh lock"
```

成功输出 `BL上锁成功` / `Bootloader locked successfully.`。之后将修改过的分区表和分区恢复原状即可。

> 上锁前请确认 `boot`、`vbmeta`、`system` 等为官方内容，否则上锁后可能无法通过校验启动。

---

## 三、编译指南

### 1. 依赖

- 仅需一个源文件：`kmtaunlock.c`
- 编译工具链：Android NDK（本文使用 **NDK r26d**，`aarch64-linux-android30-clang`，目标 arm64 / Android API 30）
- 不需要链接 `libQSEEComAPI.so`：程序在运行期通过 `dlopen`/`dlsym` 加载，编译时只需 `-ldl`
- 没有本地头文件依赖，也没有内嵌库/资源文件

### 2. 下载 NDK（如已安装可跳过）

```bash
curl -LO https://dl.google.com/android/repository/android-ndk-r26d-windows.zip
unzip android-ndk-r26d-windows.zip
```

Linux/macOS 使用同名对应平台包，路径换成 `toolchains/llvm/prebuilt/<平台>/bin/aarch64-linux-android30-clang`。

### 3. 编译命令

```bash
# Windows（Git Bash 下 .cmd 路径）
CC="$PWD/android-ndk-r26d/toolchains/llvm/prebuilt/windows-x86_64/bin/aarch64-linux-android30-clang.cmd"
"$CC" -O2 -fPIE -pie -o kmtaunlock kmtaunlock.c -ldl

# Linux / macOS
aarch64-linux-android30-clang -O2 -fPIE -pie -o kmtaunlock kmtaunlock.c -ldl
```

- `-fPIE -pie`：Android 5.0+ 要求 PIE 可执行文件；
- `-ldl`：使用 `dlopen`/`dlsym`；
- `-O2`：优化。

### 4. 产物校验

```bash
file kmtaunlock
# kmtaunlock: ELF 64-bit LSB pie executable, ARM aarch64, dynamically linked,
#             interpreter /system/bin/linker64

readelf -d kmtaunlock | grep NEEDED
# 预期只有 libdl.so 和 libc.so
```

本次编译产物约 11.8 KB。

### 5. 运行时依赖说明

程序编译产物**不包含**任何第三方库：
- 运行时 `dlopen("libQSEEComAPI.so")`，依次尝试 `libQSEEComAPI.so`（按 `LD_LIBRARY_PATH`）、`/vendor/lib64/libQSEEComAPI.so`、`/system/lib64/libQSEEComAPI.so`；
- 其余依赖（`libdmabufheap.so`、`libqcbor.so`、`libminkdescriptor.so`、`libc++.so` 等）由 TWRP 环境按 `DT_NEEDED` 解析，因此不同机型的 TWRP 环境必须与其 `/vendor/lib64/libQSEEComAPI.so` 配套。

---

## 四、常见问题排查

| 现象 | 原因 / 处理 |
|---|---|
| `dlopen ... failed: library ... not found` | TWRP 环境缺少 `/vendor/lib64/libQSEEComAPI.so` 或其依赖库；补齐对应库或设置 `LD_LIBRARY_PATH` |
| `cannot locate symbol "_ZNSt3__122__libcpp_verbose_abortEPKcz"` / `_ZNSt3__113basic_filebuf...` | TWRP 自带的 `libc++.so` 旧于设备 Android 15 的 `libQSEEComAPI.so`；用设备自带的配套 `libc++.so` 完善 TWRP 环境（放到 `LD_LIBRARY_PATH` 优先目录或 ramdisk `/system/lib64`） |
| `load QSEECom libs failed` | 上面两步 dlopen/dlsym 均失败，看前面具体报错 |
| `start_app(...) rc=-1`（全部候选） | 库版本与 TA/TEE 不匹配，或当前环境 TA 不可用；确认使用的是设备自带的 `libQSEEComAPI.so` 且在 TWRP 环境运行 |
| `READ ... status=-1 rsp_status=-15` | 正常开机系统下 TA 拒绝该私有命令（此方案仅在 TWRP/非 green 启动状态有效）；请回到 TWRP 执行 |
| `dma alloc failed` | `/dev/dma_heap/qcom,qseecom*` 不存在或无权限 |
| `qseecomd 未运行` | 脚本会尝试 `/vendor/bin/qseecomd &` 拉起；镜像里需存在该二进制 |
| 解锁/上锁后状态未变 | 写入需重启后由 ABL 读取生效；确认回读输出已经变为 `unlock=1/0` |
