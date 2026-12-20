# PD2227（vivo X90 Pro+）UniXNU 裸机双系统移植记录

- **创建日期**：2026-12-21
- **目标设备**：vivo X90 Pro+（`PD2227` / `V2227A`，SoC `SM8550` / `kalama v2`）
- **目标 OS Profile**：先用现成 `ipados-27.0.1-24A446`（ARM64e，16 KiB CPU + 4 KiB GPU 混合页表）跑通 PD2227 全链路，底层与驱动跑通后再新建并切换为 iPhone `ios-27.0.1-24A446` Profile。
- **工作目录（WSL `PD2227-evox17-D`）**：`/root/pd2227-unixnu/`
- **参考平台**：`UniXNU/UniXNU`、`UniXNU/UniXNU-sm8550-common`、`UniXNU/UniXNU-sheng`、`UniXNU/uefi-sheng`
- **构建分工**：Linux (WSL) 负责 UEFI 固件、XNU 内核、`UniXNU.efi`、`boot.img` 与 payload 编译；APFS `userdata` 根镜像打包环节走 GitHub Actions `macOS build` 云端 Runner。

---

## 一、已提取的 PD2227 原厂硬件基线（只读提取自原厂全分区备份）

原始备份来源：`D:\dsh-handoff-20261110\backup-originos-20261115\`，解包产物位于 WSL `/root/pd2227-unixnu/stock-extracted/`。

### 1. 启动链与分区格式
- `boot_a.img`：96 MiB，Android Boot Image **v4**（kernel 50,612,736 B，无内置 ramdisk）
- `init_boot_a.img`：8 MiB，Android Boot Image **v4**（ramdisk 3,491,059 B）
- `vendor_boot_a.img`：128 MiB，Vendor Boot Image **v4**（`dtb` 3,064,931 B，含 6 份 Kalama 基础 DTB）
- `dtbo_a.img`：24 MiB（含 6 份 DTBO；其中 `dtbo_03` 匹配 `Kalama v2`：`qcom,msm-id = <0x207 0x20000 0x218 0x20000>`，`qcom,board-id = <0x1000b 0x04>`，`model = "Qualcomm Technologies, Inc. Kalama QRD PD2227"`）
- `vbmeta`：当前双槽需保持有效签名 `Flags: 0`；**M1 阶段仅通过 `fastboot boot` 内存引导测试 UEFI，不刷写分区、不改动 GPT/userdata**。

### 2. XBL UEFI 内存布局（提取自 `xbl_config_a.img` 内 `uefiplat.cfg`）
| 区域名称 | 基址 | 大小 | 说明 |
| --- | --- | --- | --- |
| `AOP` | `0x81C00000` | `0x000A0000` | AOP 共享区（`cmd_db @ 0x81C60000`） |
| `SMEM` | `0x81D00000` | `0x00200000` | 共享内存 |
| `PIL Reserved` | `0x89800000` | `0x19280000` | 子系统固件保留区 |
| `Display Demura` | `0xA2A80000` | `0x02B00000` | 显示 Demura 保留区 |
| `UEFI FD` | `0xA7000000` | `0x00400000` | 4 MiB UEFI FD 载荷地址 |
| `UEFI FD Reserved` | `0xA7400000` | `0x00200000` | 2 MiB |
| `FV Region` | `0xA7AD9000` | `0x00400000` | 4 MiB |
| `Kernel` | `0xA8000000` | `0x10000000` | 256 MiB 内核加载区 |
| `Display Reserved` | `0xB8000000` | `0x02B00000` | 43 MiB 连续帧缓冲（GOP 交接核心） |
| `RSRV3` | `0xEEB00000` | `0x04B00000` | 保留区 |

- `NumActiveCores = 8`，`MaxCoreCnt = 8`，`EnableDisplayThread = 0x1`。

### 3. 核心外设与驱动复用映射
| 子系统 | PD2227 实测硬件 | UniXNU 复用策略 |
| --- | --- | --- |
| SoC / 中断 / 时钟 | SM8550 (`kalama v2`, 8 核) | 复用 `UniXNU-sm8550-common`、`ArmCpu`、`ArmDTPlatform` |
| GPU | Adreno 740 | 复用 `Adreno740` + `NativeMetal`（16K CPU + 4K GPU） |
| 显示面板 | 三星 E6 OLED `amb678bu01_s6e3hc4_wqhd_cmd`（`1440×3200`） | M1 走 UEFI GOP 连续帧缓冲 `0xB8000000` + `GopFramebuffer` |
| 触控 | Synaptics TCM over SPI（`qupv3_se6_spi @ 0xa98000`，10 MHz，`CS=GPIO51`，`RST=GPIO24`，`IRQ=GPIO25` 低电平触发，`AVDD=pm_humu_l14`，`14400×32000`） | 需基于 `QcomGeniSpi` 单独编写/适配 Synaptics TCM 触控驱动（区别于 `sheng` 的 Novatek） |
| 按键 | `key_vol_up` (`gpio6` PMIC 上拉) + 电源/音量下 | 适配至 UEFI 按键与 `HidInput` |
| Wi-Fi / 蓝牙 | WCN7850 (`kiwi_v2`) | 复用 `Ath12kWifi`、`QcaBluetooth` |
| 存储 / USB | UFS 4.0 / DWC3 | 复用 `ShengUfs`、`QcomDwc3` |
| 视频 / 相机 / 基带 | Iris / Titan 780 / SDX70 | 后期按需接入 `QcomIris`、`QcomCamera`、`QcomSdx70Baseband` |

---

## 二、分阶段里程碑

- **M0（已完成）**：拉取 `UniXNU` / `UniXNU-sheng` / `uefi-sheng` 及 SM8550 公共仓与 XNU 上游源码，提取 PD2227 原厂 `uefiplat.cfg` 与完整 DTB/DTBO，安装 EDK2/UEFI 基础编译链。
- **M1（实机验收通过 · 2026-12-21）**：
  - `uefi-sheng`（本地 `pd2227` 分支）新增 `Platforms/Vivo/pd2227Pkg/` + `Resources/Configs/pd2227.toml`（12 GiB RAM、`1080×2400×32` 连续帧缓冲、PD2227 77 条静态内存表 0 重叠、`ShengBootGuard` 看门狗保护、`ShengKeyInputDxe` SPMI 按键）。
  - `UniXNU-pd2227`（本地独立仓库 `43ae904`）完成 `pd2227_ipados27_defconfig`、`board.toml`、`feeds.toml`、`dts/pd2227.dts`。
  - **实机验证记录**：
    - 初版 `1440×3200` 刷入 `boot_a` 成功点亮 UEFI 但画面拉扯花屏（确认 vivo ABL 连续帧缓冲实际输出为 `1080×2400`）；
    - 修正版 `PD2227-UniXNU-M1-UEFI-1080p-boot-avb.img`（96 MiB，带 `SHA256_RSA2048` AVB hash footer，SHA-256 `d5b86c3ad0ae38fa4b3a5961aac72b3166d21898b279b183a474b6a8e8759bde`）刷入 `boot_a` 后**实机一次清晰点亮 UniXNU UEFI 菜单，音量上/下键与电源键响应全部正常**。
    - 另实证：vivo PD2227 零售版 ABL 屏蔽了 `fastboot boot`（`unknown command`），后续 M2/M3 测试需采用带 96 MiB AVB footer 的 `boot_a` 刷入方式，测试后刷回原 `boot_a` 备份即可无损恢复 Evolution X 17。
- **M2（云端 `macos-26` 构建流水线已就绪，待推送 GitHub 触发）**：
  - WSL 本地已建成 `/opt/unixnu-linux` 交叉编译链（Clang 24 + `ld64` + `mig` + `iig` + `lzfse`）并完成 `ipados-27.0.1-24A446` IPSW 关键输入提取（`kernelcache.decompressed` 76.3 MiB、`DeviceTree`、`StaticTrustCache`、`SystemTrustCache`）。
  - 实测发现：`UniXNU` 的 Linux 工具链针对 plain `arm64`（iPadOS 17），开源 Clang 24 尚不支持 `arm64e` iPadOS 27（`xnu-12377`）头文件中 Apple Clang 专属 4 参数 `__ptrauth(..., "authenticates-null-values")` 语法；上游 `UniXNU` 官方同样在 **GitHub Actions `macos-26`（Xcode 26 + Apple Clang）** 上构建 `ipados-27.0.1-24A446` 内核与 APFS 镜像。
  - 已在本仓库新增 `.github/workflows/build-pd2227-macos.yml`，推送本仓库到 GitHub 后在 Actions 页面点击 `Run workflow` 即可零配置云端编译出 PD2227 的 `kernel.macho`（完整 `XnuPrelink`）与 `SILICIUM_UEFI.fd`，下载后回到本机即可组装 96 MiB AVB 测试 `boot_a` 镜像。
- **M3（板级外设适配）**：基于 `QcomGeniSpi` 适配 PD2227 Synaptics TCM SPI 触控，验证 Adreno 740 `NativeMetal`、UFS、USB、WCN7850 Wi-Fi/BT；跑通后新建并切换为 iPhone `ios-27.0.1-24A446` Profile。
- **M4（双系统收尾）**：先实机验收 Moecho R2 Recovery 解密 `/data` 与全量备份，再通过 `UniXNU/scripts/dual_sys/partition.py` 无损切出 `unixnu` 分区，并验证安全双系统切换方案（`fastboot` 或 Skyward 切 `boot` 策略）。
