# PD2227（vivo X90 Pro+）UniXNU 裸机双系统移植交接文档（HANDOFF）

> **更新时间**：2026-12-21
> **当前里程碑**：**M0 完成 / M1 实机验收通过 / M2 r3（实时跑码）与 M3a（显示 + KeyStore + HID + 实体按键 + PD2227 Synaptics TCM SPI6 触控）双镜像均已绿灯打包校验就绪，待回家实机验收！**
> **新会话第一动作**：阅读本文档即可无缝接手，无需重新摸索环境与硬件参数。

---

## 1. 目标与核心路线（已与用户对齐）

- **目标设备**：vivo X90 Pro+（`PD2227` / `V2227A`，序列号 `10AD7Z1Y2K003B3`，`product=kalama`，`unlocked=yes`，`current-slot=a`，`slot-unbootable:b=yes`）
  - SoC：高通 SM8550（`kalama v2`，8 核 1+2+2+3，硬件原生支持 `16 KiB` 页表 `TGran16=1`）
  - 内存：12 GiB RAM
  - GPU：Adreno 740
  - 屏幕：三星 E6 OLED `s6e3hc4`（物理 `1440×3200`，**vivo ABL 连续帧缓冲实测为 `1080×2400×32`，基址 `0xB8000000`，大小 `0x2B00000`**）
  - 触控：**Synaptics TCM over SPI**（`qupv3_se6_spi @ 0xa98000`，10 MHz，`CS=GPIO51`、`RST=GPIO24`、`IRQ=GPIO25` 低电平触发、`AVDD=pm_humu_l14`，坐标 `14400×32000`）——区别于 `sheng` 的 Novatek，M3 需基于 `QcomGeniSpi` 单独适配
  - 按键：PMIC PON Power / Vol- + PM8550 SID 1 GPIO6 Vol+（与 `sheng` 一致，已在 M1 实机验收正常）
  - Wi-Fi / 蓝牙：WCN7850（`kiwi_v2`）
  - 存储：UFS 4.0
- **系统路线**：
  1. 走 **UniXNU 裸机移植**（不走 `tiann/iDroid`）。
  2. **先用现成 `ipados-27.0.1-24A446`（arm64e 16 KiB CPU + 4 KiB GPU 混合页表）跑通全链路与板级外设**。
  3. **全链路与外设跑通后，新建并切换为真 iPhone `ios-27.0.1-24A446` Profile**（替换 iPhone IPSW KernelCache/TrustCache、重定位 AMFI 偏移、重跑 `XnuPrelink`、更新 ADT 机型）。
  4. **最终双系统**：先验收 Moecho R2 Recovery 解密 `/data` 并完整备份，再用 `UniXNU/scripts/dual_sys/partition.py` 无损切出 `unixnu` 分区，实现 Android Evolution X 17 + iOS 27 安全双系统。

---

## 2. 仓库、目录与工具清单

| 项目 | 路径 / 地址 | 说明 |
| --- | --- | --- |
| Windows 主项目仓 | `C:\Users\anekol\Documents\ChatGPT\PD2227-UniXNU` | 独立项目仓，严禁把 UniXNU 文件放进 `C:\Users\anekol\Documents\ChatGPT\vivo` |
| GitHub 公开仓 | `https://github.com/Kettycard/PD2227-UniXNU` | `main` 分支，账号 `Kettycard` |
| GitHub CLI | `C:\Users\anekol\.workbuddy\binaries\gh-cli\bin\gh.exe` | 已登录 `Kettycard`（含 `repo`/`workflow` 权限） |
| WSL 发行版 | `PD2227-evox17-D` | 工作树 `/root/pd2227-unixnu/`（含 `UniXNU`、`UniXNU-sheng`、`uefi-sheng`、`UniXNU-pd2227`、`stock-extracted`、`m1-test`、`m2-test`） |
| 原厂基线备份（只读） | `D:\dsh-handoff-20261110\backup-originos-20261115\` | 已解包至 WSL `/root/pd2227-unixnu/stock-extracted/`（含 `uefiplat.cfg`、`pd2227-uefi.dtb`、`dtbo_03`） |
| AVB 签名工具（WSL） | `/root/pd2227-evox17/src/out-pd2227-a17/host/linux-x86/bin/avbtool` | 密钥 `/root/pd2227-evox17/src/external/avb/test/data/testkey_rsa2048.pem` |
| 原系统回退镜像 | `C:\Users\anekol\Documents\ChatGPT\PD2227-UniXNU\artifacts\backups\PD2227-Lab1-boot-restore.img` | Lab1 5.15.197 内核，96 MiB，SHA-256 `8c3626ebf846700a695704915ab7aaa6fd7b7a9f2832432deae9c8907badc3cc` |
| 一键回退脚本 | `C:\Users\anekol\Documents\ChatGPT\PD2227-UniXNU\scripts\restore-lab1-boot.ps1` | 进 Fastboot 后刷回 `boot_a` 秒回 Evolution X 17 |
| 云端构建流水线 | `.github/workflows/build-pd2227-macos.yml` | GitHub Actions `macos-26`（Xcode 26 + Apple Clang）编译 `arm64e` XNU + `XnuPrelink`（单次约 15–17 分钟） |

### 关键环境避坑备忘
1. **vivo PD2227 零售版 ABL 屏蔽了 `fastboot boot`**（返回 `unknown command`），只能刷入 `boot_a`（精确 96 MiB = `100,663,296` 字节，且必须用 `avbtool add_hash_footer` 带 `SHA256_RSA2048` 和 `com.android.build.boot.*` 属性）。
2. **PowerShell 管道传 WSL**：必加 `sed '1s/^\xef\xbb\xbf//' | tr -d '\r' | bash -s` 过滤 BOM 与 CRLF。
3. **Linux Clang 24 无法编 `arm64e` iPadOS 27 XNU**：开源 Clang 24 不支持 Apple Xcode 26 的 4 参数 `__ptrauth(..., "authenticates-null-values")`，故 `arm64e` 内核编译固定走 GitHub Actions `macos-26`；WSL 本地负责 UEFI、ADT/FAT payload、`bootimg`（`uefi-chunks` 压缩）与 AVB 签名。
4. **安全红线**：未经用户明确确认，严禁刷写手机任何分区；严禁触碰 `vbmeta`、`super`、`userdata`、`recovery`、`vendor_boot`。

---

## 3. 已完成实机验收与关键证据

### M1：PD2227 自建 UEFI 固件（实机验收通过）
- 源码：`uefi/Platforms/Vivo/pd2227Pkg/` + `uefi/Resources/Configs/pd2227.toml`
- 关键适配：77 条静态内存表 0 重叠（12 GiB RAM）、连续帧缓冲 `1080×2400×32`（`1440×3200` 会拉扯花屏，已实机修正）、SPMI 按键、`ShengBootGuard`。
- 实机产物：`artifacts/m1-uefi/PD2227-UniXNU-M1-UEFI-1080p-boot-avb.img`（SHA-256 `d5b86c3ad0ae38fa4b3a5961aac72b3166d21898b279b183a474b6a8e8759bde`）
- 实测结论：**清晰点亮 UniXNU UEFI 菜单，音量上下与电源键均正常，且已验证无损刷回 Lab1 恢复 Evolution X 17。**

### M2：首次 `arm64e` Apple XNU 12377 内核构建与真机启动（实机突破！）
- **云端构建绿灯**：GitHub Actions Run `50706734234`（提交 `46c332f`，耗时 `17m22s`）产出首颗完整预链接内核：
  - `artifacts/m2-kernel/kernel.macho`（`95,453,184` B / `91.03 MiB`，`Mach-O 64-bit arm64e MH_FILESET`，SHA-256 `99e31773a7178c106e55d323e206eba9e0bcc0dfa6fb007f1553d67f75105f17`）
  - `XnuPrelink` 匹配 `17032/21792` 函数、`2813/3046` kext-facing 目标；`uefi-chunks` 压缩后 `boot.img` 仅 **29.23 MiB**（距 96 MiB `boot_a` 尚有 >66 MiB 余量！）。
- **已解决的 M2 构建关键坑（均已合入 `board/` 主线）**：
  1. `pd2227-platform-sleep.patch` + `pd2227-psci-idle.patch`：补齐平台 sleep/idle 钩子；并将 8 个可选弱定义标记为 `__attribute__((weak, visibility("hidden")))`（含 `native_ram_block_gpu_addon`），彻底清零 `LC_DYLD_CHAINED_FIXUPS` imports（`imports=0`）。
  2. `pd2227-kernel-stack-shift.patch`：在 `osfmk/kern/stack.c` 补齐 `unixnu_kernel_stack_shift`，满足 `XnuPrelink` `reviewed_sites` 检查。
  3. `board.toml` 的 `["os_overrides"."ipados-27.0.1-24A446"]` 挂起 `kernel.prelink.regression_policy`（与上游 SM8550 机型 `vermeer` 一致，M2 未接 `build-gop-legacy-display-27.py` 前唯一 stub 为 `0xfffffe000ad94128`）。
- **实机测试记录**：
  - **M2 r1**（`PD2227-UniXNU-M2-XNU-boot-avb.img`，SHA-256 `5091d9cb...`）：
    - 真机成功由 DarwinBoot 交权给 XNU 12377（确认 `TGran16 1 [supported]`、`window 0x10000000`、`pa 0x881004000`），成功开启 MMU、完成 `arm_vm_init` 和 Mach 初始化并进入 `bsd_init`，最终触发 `machine_routines.c:3379 Assertion failed: _unsafe_kernel_text_initialized`（屏幕 panic 日志清晰可读）。
  - **M2 r2**（`PD2227-UniXNU-M2-XNU-r2-boot-avb.img`，SHA-256 `f5add4d0...`，在 `board.toml` 补齐 `[adt.chosen.u32] kernel-ctrr-to-be-enabled = 0`）：
    - **零 panic 越过 `bsd_init` 断言！** 屏幕停在 `Exiting boot services... Lock Capsule Interface` 后无文字滚动，片刻后黑屏无自动重启。
  - **M2 r3（带帧缓冲实时跑码，已打包校验就绪待实机刷写）**：
    - 云端构建 Run `50730182035`（耗时 `17m51s`，绿灯）合入 `pd2227-framebuffer-console.patch`（`switch_to_video_console(); initialize_screen(NULL, kPETextScreen);`）并移除 `serial=3`。
    - 新版内核：`artifacts/m2-kernel/kernel-r3.macho`（`95,453,184` B，SHA-256 `51ded7216b64679f5a10d272609aaa64665e54eba0c78a835a5ada692b61a588`）。
    - 96 MiB AVB 镜像：`artifacts/m2-kernel/PD2227-UniXNU-M2-XNU-r3-boot-avb.img`（精确 `100,663,296` B，压缩后 `30,654,464` B / `29.23 MiB`，SHA-256 `90cc541d3fa66417a95d2324518b98b49dc9b7bc5cf6fedea385561689c77a30`）。

### M3a：显示后端、KeyStore、HID、实体按键与 PD2227 Synaptics TCM SPI6 触控（云端绿灯 & 镜像已打包就绪！）
- **云端构建绿灯**：GitHub Actions Run `50753502001`（提交 `c157d30`，耗时 `17m40s`）全量编过并完成 `XnuPrelink`（`17031/21792` 函数、`2813/3046` kext 目标、`LC_DYLD_CHAINED_FIXUPS imports=0`、`IOMobileFramebufferLegacy` 与 `IOHIDDevice` `required_original_branches` 全部通过）。
- **M3a 产物**：
  - `artifacts/m3a-kernel/kernel.macho`（`95,600,640` B / `91.17 MiB`，Mach-O 64-bit `arm64e` MH_FILESET，SHA-256 `b04f9b938032b7c460cfe5d638d0cf5747316d84bbac3b1b8507810618ab9cf7`）
  - `artifacts/m3a-kernel/PD2227-UniXNU-M3a-XNU-boot-avb.img`（精确 `100,663,296` B / 96 MiB，压缩前 `30,720,000` B / `29.30 MiB`，SHA-256 `c51dc608973cccd0b9b2eb5e39754477dc698431f33b36f45cd71094bed4c70`，复建脚本 `scripts/build-m3a-bootimg.sh`）
- **核心架构**：新建精简洁净的 `board/scripts/build-pd2227-display-27.py`（避免引入小米专属外设驱动），统一编入 `libNativeLegacyDisplay.late.a`：
  1. **显示与帧呈现**：`GopFramebuffer`（`NativeLegacyDisplay` + `NativeGOPPresenter` + `legacy-display-24A446.json`）+ `LegacyDisplayProbe.cpp`。
  2. **KeyStore 与 HID**：`AppleKeyStoreState`（`KeyStoreProbe.cpp`）+ `ShengHidInput`（`NativeHidInput.cpp` + `hid-device-24A446.json` + `HidInputProbe.cpp`）。
  3. **实体按键**：`ButtonProbe.cpp`（PMK8550 PON Power/Vol- + PM8550 SID1 GPIO6 Vol+，已在 M1 实机确认硬件一致）。
  4. **PD2227 专属 Synaptics TCM over SPI6 触控驱动**（洁净室自主实现）：
     - `board/package/Pd2227TouchBoard.h`：实机 `dtbo_03.dts` / `vb_dtb_01.dts` / Linux v6.12 `gcc-sm8550.c` / `pinctrl-sm8550.c` 精确参数（`QUP1` wrapper `0xac0000` / `SE6 0xa98000` / SMMU SID `0xa3` / GIC SPI `0x16b` / GCC `0x52008 BIT(28)` halt `0x18754` RCG `0x18760` / TLMM `GPIO48 MISO func=2`、`GPIO49..51 func=1`、`RST=GPIO24`、`IRQ=GPIO25` / 10 MHz SPI Mode 0 / `14400×32000` → `30480×20320` HID 映射）。
     - `board/package/SynaTcmProtocol.{h,c}` + `board/package/tests/SynaTcmProtocolTests.c`：TCM v1 SPI `0xA5` 同步与 `STATUS_CONTINUED_READ` 重组、`CMD_IDENTIFY` / `CMD_GET_APP_INFO` / 动态 `CMD_GET_TOUCH_REPORT_CONFIG` 位流解码器，**已在 WSL GCC ASan+UBSan 全绿通过**。
     - `board/package/Pd2227TouchProbe.cpp`：支持 `touch=1..4` 分级实机探测（当前默认 `touch=3` 只读识别芯片型号与报告布局，零风险）+ `touch-rot=<0..7>` 方向位掩码。

---

## 4. 手机当前状态（新会话开始时请注意）

- 截至交接时刻，手机 `boot_a` 已刷回 **Lab1 5.15.197 内核**（`artifacts/backups/PD2227-Lab1-boot-restore.img`，可正常日常启动 Evolution X 17）。
- 其他分区（`userdata`、`super`、`vbmeta`、`vendor_boot`、`recovery` 等）均**从未改动**。

---

## 5. 下一会话直接执行的路线清单

### Step 1（回家后立即实机验收）
1. **先测 M2 r3**（纯净基线跑码）：经用户确认刷入 `artifacts/m2-kernel/PD2227-UniXNU-M2-XNU-r3-boot-avb.img` 验证 1080×2400 OLED 屏幕实时滚动输出 `iBoot 7.0.0` → `AMFI` → `Sandbox` → `APFS` → `IOFindBSDRoot`！
2. **紧接着测 M3a**（全套显示 + KeyStore + HID + 实体按键 + Synaptics TCM SPI6 触控探测）：刷入已打包就绪的 `artifacts/m3a-kernel/PD2227-UniXNU-M3a-XNU-boot-avb.img`，直接在屏幕上查看 `NativeLegacyDisplay` 注册、`ButtonProbe` 状态以及 `Pd2227Touch (touch=3)` 打印的真实 Synaptics 芯片型号 / Build ID / 坐标范围！

### Step 2（M3b：存储 + Adreno 740 GPU + Wi-Fi/BT）
1. **存储与根文件系统**：接入 `ShengUfs` + `RamBlock` + `VerifiedRoot` + `sheng-source-storage`（**安全红线**：改造 `RootLayout.h` 优先查 `"unixnu"` 分区，绝不对 Android `"userdata"` 开放写窗口）。
2. **GPU**：从原厂 `super.img` (`vendor_a`) 或实机提取 vivo 签名的 `a740_zap.mbn`，连同 `gmu_gen70200.bin` + `a740_sqe.fw` 接入 `Adreno740` + `NativeMetal`。
3. **无线与 USB**：接入 WCN7850 (`kiwi_v2` 固件已定位在原厂备份 `modem_a.img ::/image/kiwi/` 与 `bluetooth_a.img ::/image/`) 与 `QcomDwc3`。

### Step 3（切真 iPhone iOS 27）
- 底层外设与图形桌面在 `ipados-27.0.1-24A446` 稳定后，新建 `ios-27.0.1-24A446`（iPhone Profile）：替换 iPhone IPSW `KernelCache`/TrustCache、重定位 AMFI early-init 偏移、重跑 `XnuPrelink`、更新 ADT 机型标识为对应 iPhone。

### Step 4（M4：无损双系统分区与切换）
- 实机验收 Moecho R2 Recovery 解密 `/data` 并做整机完整备份 → 使用 `UniXNU/scripts/dual_sys/partition.py` 缩减 F2FS `userdata` 切出 `unixnu` 分区 → 建立安全双系统切换方案（Android Evolution X 17 ↔ iOS 27）。
