# PD2227（vivo X90 Pro+）UniXNU 裸机双系统移植交接文档（HANDOFF）

> **更新时间**：2026-12-21
> **当前里程碑**：**M0/M1/M2/M3a 实机验收突破完成；M3b（`ipados-27.0.1-24A446`：安全 `unixnu`-only UFS + Adreno 740 GPU w/ vivo `a740_zap.mbn` + `AGXAccelerator` + 触控时钟修复）与真 iPhone 17 Pro Max（`iPhone18,2` / `V54AP` / `ios-27.0.1-24A446`）双 Profile 均已云端绿灯并完成 96 MiB AVB 打包校验，待实机验收！**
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

### M3a：显示后端、KeyStore、HID、实体按键与 PD2227 Synaptics TCM SPI6 触控（**实机零 Panic 跑完全部内核启动！**）
- **云端构建绿灯**：GitHub Actions Run `50753502001`（提交 `c157d30`，耗时 `17m40s`）全量编过并完成 `XnuPrelink`（`17031/21792` 函数、`2813/3046` kext 目标、`LC_DYLD_CHAINED_FIXUPS imports=0`）。
- **M3a r2 实机验收结果**（镜像 `artifacts/m3a-kernel/PD2227-UniXNU-M3a-r2-XNU-boot-avb.img`，SHA-256 `1dace4a918fe632e6e8a784f2acfbde2c8a5c9a7756f42a2c1fb94aaa5883860`）：
  1. **1080×2400 OLED 实时 XNU `-v` 控制台跑码完全成功**，`AppleImage4-374~14049`、`AMFI (iPad17,3)`、`Seatbelt Sandbox`、`vnguard`、`CoreAnalyticsHub`、`apfs-3200.2.1` 全部干净初始化，**零 Panic 推进至 `IOFindBSDRoot` (`Waiting on IOMedia`)**！
  2. **`IOMobileFramebufferLegacy` (`IOMFB`) + `pd2227-fb` 实机成功**：`IOMFB: driver commit; pd2227-fb: default surface ... status 0x0 valid 1 1080x2400 stride 4352 bytes 10452992`。
  3. **`IOHIDDevice` / `IOHIDInterface` 实机注册并匹配**：`IOHIDInterface(0x100000166): matching deferred by IOHIDEventDriver`。
  4. **`Pd2227Touch` 实机硬件寄存器验证命中**：读出 `s1 vote=40000200 haltS6=80004000 dfsr=00000021 rstCtl=00000081 irqIo=00000000`，并据此精准定位 `clock unhalt timeout` 原因（`M_AHB`/`S_AHB` 的 `HW_CTL` bit 1 与 `GPLL0` 投票），已在 M3b 中修复。

### M3b：安全 `unixnu`-only UFS + Adreno 740 GPU（vivo 专属 `a740_zap.mbn`）+ 触控时钟修复（**云端绿灯 & 96 MiB AVB 镜像打包就绪！**）
- **云端构建绿灯**：GitHub Actions **Run `50796606023`**（提交 `9125c52`，耗时 `19m32s`）全量通过 108 个 XNU 27 补丁（含 `zzzz-sheng-ipados27-bringup.patch` 混合页表与 `IOUserClient2022` 修复）、19 个归档与 `XnuPrelink`（`17069/21792` 函数、`2818/3046` kext 目标、`LC_DYLD_CHAINED_FIXUPS imports=0`）。
- **M3b 产物**（复建脚本 `scripts/build-m3b-bootimg.sh`）：
  - `artifacts/m3b-kernel/kernel.macho`（`95,928,320` B / `91.48 MiB`，`Mach-O 64-bit arm64e MH_FILESET`，SHA-256 `fef8e17f7116cb028c4f4e03bc6b3354f3dc407840c77f8d1f36f3cc6ea2da8b`）
  - `artifacts/m3b-kernel/root-policies.bin`（`1,152` B，`VROOTB01` OS+SystemOS 签名策略头，SHA-256 `e0787c6c86441714f090642594c97dee5b8bfb472278823bcde1cfa9a8a3b46b`）
  - `artifacts/m3b-kernel/PD2227-UniXNU-M3b-XNU-boot-avb.img`（精确 `100,663,296` B / 96 MiB，压缩原始镜像 `31,014,912` B / `29.58 MiB`，AVB `SHA256_RSA2048`，SHA-256 `e630a1ac5c951feeabcaa6474440461e3c8939633a732c87889c5c16082f3f6f`）
- **M3b 核心改动**：
  1. **双系统存储安全红线 (`board/scripts/build-pd2227-source-storage.py` + `board/package/SourceStorage.cpp`)**：编译时强断言将 `ShengUfs/RootLayout.h` 锁定为**仅查找 GPT `"unixnu"` 分区（绝不碰 Android `"userdata"`）**；支持 `native-ufs-probe-only=1`，在未切出 `"unixnu"` 分区前完成 UFS 4.0 控制器 (`0x1d84000`) + `apps_smmu` SID `0x60` + LUN0 GPT CRC 校验后优雅继续启动，不触发 panic。
  2. **Adreno 740 GPU + GMU + `AGXAccelerator` (`board/scripts/build-pd2227-adreno740-kits.py` + `board/package/GpuPowerProbe.cpp`)**：
     - 实机 `vb_dtb_01.dts` 交叉验证 `kgsl-3d0@3d00000` (`chipid=0x43050a01`)、`rscc@3d50000`、`gmu`、`kgsl-smmu@3da0000`、`aop_cmd_db_region@81c60000`、`gpu_micro_code_region@9b09a000` 与 SM8550 100% 一致；
     - 通过 GitHub Actions Secret `PD2227_A740_ZAP_B64`（本地缓存 `board/.cache/firmware/pd2227-gpu/a740_zap.mbn` 已 gitignore）安全注入 **vivo 专属签名 `a740_zap.mbn`**（`12,088` B，SHA-256 `ec1bdc6b0608516e76f5d113b9cf7be3be536a28e7cc9c8a5c4948f119ef821e`），严禁专有固件进入公开 Git 仓；
     - `GpuPowerProbe.cpp` 增加 `IOLog("Pd2227GPU[%u]: %s\n", ...)`，使 CX/SMMU/GMU/CmdDB/GX/ZAP/SQE/PM4 每一步均实时打印到屏幕。
  3. **PD2227 Synaptics TCM SPI6 触控时钟修复 (`board/package/Pd2227TouchProbe.cpp`)**：补齐 `GPLL0` (`0x52018`) 投票锁定、`M_AHB`/`S_AHB` 允许 `HW_CTL` (bit 1) 自动门控就绪、36-bit DMA 掩码 (`0xfffffff000ULL`) 与详细时钟故障寄存器打印。

### 真 iPhone 17 Pro Max（`iPhone18,2` / `V54AP` / `ios-27.0.1-24A446`）双 Profile（**云端绿灯 & 96 MiB AVB 镜像打包就绪！**）
- **机型选型依据**：`iPhone16,2`（15 Pro Max，`1,130 KiB`）与 `iPhone17,2`（16 Pro Max，`1,165 KiB`）的 `__DATA_CONST` 首段空隙装不下含 M3b GPU/存储的 `1,424 KiB` 原生段；**`iPhone18,2`（iPhone 17 Pro Max / A19 Pro `0x8150` / 12 GiB RAM，基址 `0xfffffe0007004000`）拥有 `1,589 KiB`（`0x18d668`）空隙**（比 `iPad17,3` 还多 `19 KiB`），零魔改直接通过 `fileset_layout` 并保留 `165 KiB` 给 M3c 无线/USB。
- **云端构建绿灯**：GitHub Actions **Run `50814688143`**（提交 `b8def1f`，耗时 `18m18s`）全量通过，自动按 `UNIXNU_OS_PROFILE` / `kernelcache_sha256` 路由至 iPhone 17 Pro Max 专属 ABI（Display 379/379、HID 207/207、IOAccelerator 168/168 虚表槽位 0 误差），`XnuPrelink` 匹配 `17050/21793` 函数、`2785/3048` kext 目标、`LC_DYLD_CHAINED_FIXUPS imports=0`。
  - 注：当前首版仅移植了 `124/156` 个函数锚点、未移植 `29` 个 `reviewed data` 全局符号，故 `unresolved closure references: 21; stubbed functions: 44`（对比 `iPad17,3` 为 `2 / 19`）；后续补齐该 29 项数据锚点与剩余 32 项函数锚点即可进一步消除未解析引用。
- **真 iPhone 产物**（复建脚本 `scripts/build-ios27-bootimg.sh`，与 `ipados-27.0.1-24A446` 零冲突共存）：
  - `artifacts/ios27-kernel/kernel.macho`（`93,929,472` B / `89.58 MiB`，`Mach-O 64-bit arm64e MH_FILESET`，SHA-256 `99394f4be348f87aade2e669880ea29748d3204359019d06b322250892b09394`）
  - `artifacts/ios27-kernel/root-policies.bin`（`1,152` B，SHA-256 `e0787c6c86441714f090642594c97dee5b8bfb472278823bcde1cfa9a8a3b46b`）
  - `artifacts/ios27-kernel/PD2227-UniXNU-iOS27-iPhone18_2-boot-avb.img`（精确 `100,663,296` B / 96 MiB，压缩原始镜像 `30,314,496` B / `28.91 MiB`，AVB `SHA256_RSA2048`，SHA-256 `75f482497b48c2d7a996945203a1e8aa9d4673e9b52d84612bc09684271f5918`）

---

## 4. 手机当前状态（新会话开始时请注意）

- 截至交接时刻，手机 `boot_a` 已刷回 **Lab1 5.15.197 内核**（`artifacts/backups/PD2227-Lab1-boot-restore.img`，可正常日常启动 Evolution X 17）。
- 其他分区（`userdata`、`super`、`vbmeta`、`vendor_boot`、`recovery` 等）均**从未改动**。

---

## 5. 下一会话直接执行的路线清单

### Step 1（实机验收 M3b 与真 iPhone iOS 27 镜像）
- 经用户确认进入 Fastboot 后刷入 `artifacts/m3b-kernel/PD2227-UniXNU-M3b-XNU-boot-avb.img` 或 `artifacts/ios27-kernel/PD2227-UniXNU-iOS27-iPhone18_2-boot-avb.img`，选 `Boot PD2227` 在 1080×2400 屏幕上一次性验收四路硬核输出：
  1. `Pd2227SourceStorage`：UFS 4.0 控制器 + `apps_smmu` SID `0x60` + LUN 0 GPT CRC 校验通过，安全跳过 Android `userdata` 等待 `"unixnu"` 分区；
  2. `Pd2227Touch`：`s2 geni_spi_read_info` + `TCM IDENTIFY` + `APP_INFO` + `TOUCH_CONFIG`（若识别成功，下一步打开 `touch=4` + `touch-hid=1` 实测触控上报）；
  3. `Pd2227GPU[4..7]`：Adreno 740 CX GDSC → GPU SMMU → GMU 冷启与 HFI ACK → GX 上电 → vivo `a740_zap.mbn` TZ 验签 → SQE/PM4 环路自检；
  4. `IOMFB` + `IOUserClient2022` 补丁 + KeyStore + HID + 按键全绿（真 iPhone 版还可在启动日志中观察 `AMFI: queried model name from device tree: iPhone18,2`）。

### Step 2（加固真 iPhone `ios-27.0.1-24A446` 符号锚点 + M3c 无线/USB）
- 为 `os-profiles/ios-27.0.1-24A446/fileset-24A446-iphone18_2-symbols.json` 补齐剩余 32 个 `reviewed anchors` 与 29 个 `reviewed data` 符号，将 `unresolved closure references` 从 `21` 压低至 `≤2`（对齐 `iPad17,3`）。
- 接入 `Ath12kWifi`（WCN7850 固件已定位在原厂 `modem_a.img ::/image/kiwi/`）、`QcaBluetooth`（`bluetooth_a.img ::/image/`）、`QcomDwc3`、`NativeMetal` userspace bundle 与真 iPhone `ios-27.0.1-24A446` 根文件系统构建。

### Step 3（M4：无损双系统分区与切换）
- 实机验收 Moecho R2 Recovery 解密 `/data` 并完整备份 → 用 `UniXNU/scripts/dual_sys/partition.py` 缩减 F2FS `userdata` 切出 `"unixnu"` 分区 → 刷入真 iPhone iOS 27 根镜像建立 Android Evolution X 17 ↔ iOS 27 无损双系统。
