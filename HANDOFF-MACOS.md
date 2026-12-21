# PD2227（vivo X90 Pro+）UniXNU 黑苹果 / macOS 本地构建交接手册

> **适用环境**：本机黑苹果（如 AMD 9700X / Intel x86_64 macOS 15.6+ Sequoia 或 macOS 26 Tahoe，安装 Xcode 26）或 Apple Silicon Mac。
> **配合阅读**：完整硬件参数、实机验证证据与研发路线见 [HANDOFF.md](HANDOFF.md)。

---

## 1. 群晖私有 Gitea 克隆与隐私红线

本仓库在群晖私有 Gitea（`http://192.168.60.26:3000/anekol/PD2227-UniXNU`）上完整保存了源码、交接文档与全部私有物料（`private-assets/`）：

```bash
# HTTP 方式
git clone http://192.168.60.26:3000/anekol/PD2227-UniXNU.git
# 或 SSH 方式
git clone ssh://git@192.168.60.26:2222/anekol/PD2227-UniXNU.git
cd PD2227-UniXNU
chmod +x scripts/build-macos-local.sh
```

> **安全红线**：
> 1. 群晖私有 Gitea 仓库包含 `private-assets/`（vivo 签名 `a740_zap.mbn`、实机 DTB/UEFI、AVB 私钥与 96 MiB Lab1 恢复镜像），**严禁将 `private-assets/` 或带该目录的提交推送到公开 GitHub 仓 `Kettycard/PD2227-UniXNU`**！
> 2. 如需把黑苹果上修改的纯代码推回公开 GitHub，请只 `cherry-pick` 纯代码提交到干净的 `github/main` 分支（`.gitignore` 已默认屏蔽 `private-assets/` 与 `board/.cache/`）。
> 3. 刷机红线不变：仅允许刷写 `boot_a`（精确 `100,663,296` 字节、带 AVB `SHA256_RSA2048` 签名）；严禁触碰 `vbmeta`、`super`、`userdata`、`recovery`、`vendor_boot`。

---

## 2. 私有物料清单（已随群晖私有仓同步在 `private-assets/`）

| 路径 | 用途 | 校验 SHA-256 |
| --- | --- | --- |
| `private-assets/firmware/pd2227-gpu/a740_zap.mbn` | vivo 专属签名 Adreno 740 GPU ZAP 固件（`12,088` B） | `ec1bdc6b0608516e76f5d113b9cf7be3be536a28e7cc9c8a5c4948f119ef821e` |
| `private-assets/uefi/pd2227-uefi.dtb` | 实机提取的 PD2227 UEFI DTB（`496 KiB`） | 见 `private-assets/SHA256SUMS.txt` |
| `private-assets/uefi/SILICIUM_UEFI.fd` | 已实机验收的 1080×2400 PD2227 UEFI 固件（`3.0 MiB`） | 见 `private-assets/SHA256SUMS.txt` |
| `private-assets/tools/avb/avbtool.py` | AOSP 纯 Python 3 独立 AVB 签名脚本（`avbtool 1.4.0`） | 见 `private-assets/SHA256SUMS.txt` |
| `private-assets/tools/avb/testkey_rsa2048.pem` | AVB `SHA256_RSA2048` 测试签名密钥 | 见 `private-assets/SHA256SUMS.txt` |
| `private-assets/backups/PD2227-Lab1-boot-restore.img` | Lab1 5.15.197 保底回退镜像（96 MiB，秒回 Evolution X 17） | `8c3626ebf846700a695704915ab7aaa6fd7b7a9f2832432deae9c8907badc3cc` |

---

## 3. 黑苹果环境准备与自检

1. **安装 Xcode 26（含 `iOS` / `iphoneos` SDK）**，并切换命令行工具：
   ```bash
   sudo xcode-select -s /Applications/Xcode.app/Contents/Developer
   sudo xcodebuild -license accept
   ```
2. **安装 Homebrew 宿主依赖**（Intel/AMD 黑苹果位于 `/usr/local`，脚本会自动调用 `brew --prefix llvm` 适配）：
   ```bash
   brew install llvm lld mtools dtc cmake ninja pkgconf bison zstd openssl@3 unifdef android-platform-tools
   ```
   （后续 M3c 编译 `NativeMetal` 桥接库时再补装 Rust：`rustup toolchain install 1.98.0 --profile minimal --component rust-src`）
3. **一键自检**（检查 Xcode Clang 是否支持 XNU 12377 的 4 参数 `__ptrauth` 及全部私有物料）：
   ```bash
   ./scripts/build-macos-local.sh check
   ```

---

## 4. 一键初始化、本地编译与 96 MiB AVB 打包

### 4.1 首次初始化外部依赖（自动克隆 `UniXNU`、`uefi-sheng` 并拉取 IPSW KernelCache）
```bash
# 初始化 M3b (ipados-27.0.1-24A446)
./scripts/build-macos-local.sh init ipados

# 初始化真 iPhone 17 Pro Max (ios-27.0.1-24A446 / iPhone18,2)
./scripts/build-macos-local.sh init ios
```
外部依赖默认放在同级目录 `../pd2227-unixnu-ws/`（可通过 `UNIXNU_WORKSPACE=/path/to/ws` 自定义），不污染项目仓。

### 4.2 本地编译内核 + 打包校验 96 MiB AVB 镜像
```bash
# 编译并打包 M3b (iPadOS 27.0.1 / iPad17,3)
./scripts/build-macos-local.sh all ipados

# 编译并打包真 iPhone 17 Pro Max (iOS 27.0.1 / iPhone18,2)
./scripts/build-macos-local.sh all ios
```
- 单独重编内核：`./scripts/build-macos-local.sh kernel ios`（修改驱动代码后的增量编译通常仅需 1–3 分钟）
- 单独重新打包镜像：`./scripts/build-macos-local.sh bootimg ios`
- 单独重编 UEFI 固件：`./scripts/build-macos-local.sh firmware`

### 4.3 实机刷写与一键回退 Evolution X 17
```bash
# 经人工确认进 Fastboot 后刷入 boot_a（任选其一）
fastboot flash boot_a artifacts/m3b-kernel/PD2227-UniXNU-M3b-XNU-boot-avb.img
# 或真 iPhone 17 Pro Max 镜像
fastboot flash boot_a artifacts/ios27-kernel/PD2227-UniXNU-iOS27-iPhone18_2-boot-avb.img
fastboot reboot

# 一键无损回退 Lab1 内核（恢复 Evolution X 17）
./scripts/build-macos-local.sh restore
```

---

## 5. 黑苹果接手后的当前进度与优先待办

截至交接时刻（公开仓 `main` 基线提交 `2e1ba27`）：
- **手机状态**：`boot_a` 为 Lab1 内核，正常运行 Android Evolution X 17；所有其他分区从未修改。
- **双 Profile 均已通过完整构建与 AVB 校验**：
  - M3b（`ipados-27.0.1-24A446`）：安全 `unixnu`-only UFS + Adreno 740 GPU（vivo `a740_zap.mbn`）+ `AGXAccelerator` + Synaptics TCM SPI6 触控时钟修复，已绿灯打包（Run `50796606023`）。
  - 真 iPhone 17 Pro Max（`ios-27.0.1-24A446` / `iPhone18,2` / `V54AP` / A19 Pro，`__DATA_CONST` 空隙 `1,589 KiB`）：已绿灯打包（Run `50814688143`，`17,050/21,793` 函数、`2,785/3,048` kext 目标）。
- **推荐接手顺序**：
  1. **加固真 iPhone `iPhone18,2` 符号锚点**：补齐 `os-profiles/ios-27.0.1-24A446/fileset-24A446-iphone18_2-symbols.json` 剩余 32 个 `reviewed anchors` 与 29 个 `reviewed data` 符号，把 `unresolved closure references` 从 `21` 降到 `≤2`。
  2. **实机验收 M3b 与真 iPhone 17 Pro Max 镜像**：验证 UFS 4.0（安全跳过 Android `userdata`）、Synaptics TCM SPI6 触控识别、Adreno 740 GPU + vivo `a740_zap.mbn` TZ 验签与 `AMFI: iPhone18,2`。
  3. **推进 M3c 与 M4**：接入 WCN7850 Wi-Fi/BT、`QcomDwc3` USB、`NativeMetal`，并直接在黑苹果上利用原生 `hdiutil` 生成真 iPhone `ios-27.0.1-24A446` Data seed 与根文件系统，最后在 Moecho R2 Recovery 备份 `/data` 后用 `partition.py` 切出 `"unixnu"` 分区实现安全双系统。
