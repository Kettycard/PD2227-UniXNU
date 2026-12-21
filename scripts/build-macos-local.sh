#!/usr/bin/env bash
# PD2227 (vivo X90 Pro+) UniXNU macOS 本地一键初始化、编译、打包与 AVB 签名脚本
# 同时兼容 Intel/AMD 黑苹果 (/usr/local) 与 Apple Silicon (/opt/homebrew)
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WS_ROOT="${UNIXNU_WORKSPACE:-$(cd "$REPO_ROOT/.." && pwd)/pd2227-unixnu-ws}"
UNIXNU_DIR="$WS_ROOT/UniXNU"
UEFI_DIR="$WS_ROOT/uefi-sheng"
ASSETS_DIR="${PD2227_PRIVATE_ASSETS:-$REPO_ROOT/private-assets}"

# 默认私有输入路径（从群晖私有 Gitea 克隆后自动开箱即用）
ZAP_SRC="$ASSETS_DIR/firmware/pd2227-gpu/a740_zap.mbn"
DTB_PATH="${PD2227_DTB:-$ASSETS_DIR/uefi/pd2227-uefi.dtb}"
FD_PATH="${PD2227_FD:-$ASSETS_DIR/uefi/SILICIUM_UEFI.fd}"
AVB_PY="${PD2227_AVBTOOL:-$ASSETS_DIR/tools/avb/avbtool.py}"
AVB_KEY="${PD2227_AVBKEY:-$ASSETS_DIR/tools/avb/testkey_rsa2048.pem}"
LAB1_IMG="${PD2227_LAB1_IMG:-$ASSETS_DIR/backups/PD2227-Lab1-boot-restore.img}"

usage() {
  cat <<'EOF'
用法:
  ./scripts/build-macos-local.sh check                     检查 Xcode / Homebrew / 私有资产就绪状态
  ./scripts/build-macos-local.sh init [ipados|ios]         初始化 UniXNU + uefi-sheng 工作区并拉取依赖与 IPSW
  ./scripts/build-macos-local.sh kernel [ipados|ios]       本地 Xcode 编译 arm64e XNU 12377 内核与 XnuPrelink
  ./scripts/build-macos-local.sh firmware                  本地重新编译 PD2227 UEFI 固件 (SILICIUM_UEFI.fd)
  ./scripts/build-macos-local.sh bootimg [ipados|ios]      本地打包 payload + bootimg 并签名校验 96 MiB AVB 镜像
  ./scripts/build-macos-local.sh all [ipados|ios]          依次执行 kernel + bootimg
  ./scripts/build-macos-local.sh restore                   Fastboot 一键刷回 Lab1 内核恢复 Evolution X 17

目标 Profile 简写:
  ipados   -> ipados-27.0.1-24A446 (M3b, iPad17,3) [默认]
  ios      -> ios-27.0.1-24A446    (真 iPhone 17 Pro Max, iPhone18,2)

可选环境变量:
  UNIXNU_WORKSPACE   外部依赖工作区路径（默认: ../pd2227-unixnu-ws）
  DATA_RAMDISK       传入自定义 Data ramdisk 路径（留空则走裸机安全探测模式）
  SKIP_PRELINK=1     跳过 XnuPrelink（仅验证开源 XNU 编译）
EOF
}

resolve_profile() {
  local target="${1:-ipados}"
  case "$target" in
    ipados|ipados-27.0.1-24A446)
      OS_PROFILE="ipados-27.0.1-24A446"
      DEFCONFIG="pd2227_ipados27_defconfig"
      CFG_DIR="pd2227_ipados27"
      ART_SUBDIR="m3b-kernel"
      OUT_IMG_NAME="PD2227-UniXNU-M3b-XNU-boot-avb.img"
      ;;
    ios|ios-27.0.1-24A446)
      OS_PROFILE="ios-27.0.1-24A446"
      DEFCONFIG="pd2227_ios27_defconfig"
      CFG_DIR="pd2227_ios27"
      ART_SUBDIR="ios27-kernel"
      OUT_IMG_NAME="PD2227-UniXNU-iOS27-iPhone18_2-boot-avb.img"
      ;;
    *)
      echo "error: 未知目标 '$target'（仅支持 ipados / ios）" >&2
      exit 1
      ;;
  esac
}

ensure_brew_path() {
  if command -v brew >/dev/null 2>&1; then
    LLVM_BIN="$(brew --prefix llvm)/bin"
    export PATH="$LLVM_BIN:$(brew --prefix unifdef 2>/dev/null || true)/bin:$PATH"
  else
    LLVM_BIN="/usr/bin"
  fi
}

sync_private_and_profiles() {
  # 1. 注入 vivo 签名 GPU ZAP 固件到 board/.cache（受 .gitignore 保护）
  if [ -f "$ZAP_SRC" ]; then
    mkdir -p "$REPO_ROOT/board/.cache/firmware/pd2227-gpu"
    cp -f "$ZAP_SRC" "$REPO_ROOT/board/.cache/firmware/pd2227-gpu/a740_zap.mbn"
  fi

  # 2. 注入自定义真 iPhone OS Profile 与 XnuPrelink 锚点
  if [ -d "$UNIXNU_DIR" ] && [ -d "$REPO_ROOT/os-profiles/ios-27.0.1-24A446" ]; then
    mkdir -p "$UNIXNU_DIR/profiles/os/ios-27.0.1-24A446"
    rsync -a --delete "$REPO_ROOT/os-profiles/ios-27.0.1-24A446/" "$UNIXNU_DIR/profiles/os/ios-27.0.1-24A446/"
    rm -f "$UNIXNU_DIR/kits/XnuPrelink/fixtures/fileset-24A446-iphone"*"-symbols.json"
    for fx in "$REPO_ROOT/os-profiles/ios-27.0.1-24A446"/fileset-*-symbols.json; do
      [ -f "$fx" ] && cp -f "$fx" "$UNIXNU_DIR/kits/XnuPrelink/fixtures/"
    done
  fi

  # 3. 同步 PD2227 UEFI 平台包
  if [ -d "$UEFI_DIR" ]; then
    mkdir -p "$UEFI_DIR/Platforms/Vivo" "$UEFI_DIR/Resources/Configs"
    rsync -a --delete "$REPO_ROOT/uefi/Platforms/Vivo/pd2227Pkg/" "$UEFI_DIR/Platforms/Vivo/pd2227Pkg/"
    cp -f "$REPO_ROOT/uefi/Resources/Configs/pd2227.toml" "$UEFI_DIR/Resources/Configs/pd2227.toml"
  fi
}

cmd_check() {
  ensure_brew_path
  echo "=== 系统与架构 ==="
  uname -a
  sw_vers || true
  echo "=== Xcode 与 iphoneos SDK ==="
  xcodebuild -version || echo "WARNING: 未检测到 Xcode"
  xcrun --sdk iphoneos --show-sdk-version || echo "WARNING: 未检测到 iphoneos SDK"
  echo "=== Apple Clang __ptrauth 4参数特性测试 ==="
  if printf 'void * __ptrauth(0, 1, 0x1234, "authenticates-null-values") p;\n' | xcrun --sdk iphoneos clang -target arm64e-apple-ios17.0 -x c -c - -o /dev/null 2>/dev/null; then
    echo "OK: 当前 Xcode Clang 支持 XNU 12377 arm64e 4参数 __ptrauth"
  else
    echo "FAIL: 当前 Xcode Clang 不支持 4参数 __ptrauth（请升级至 Xcode 26）"
  fi
  echo "=== Homebrew 依赖 ==="
  for tool in clang lld mcopy dtc cmake ninja pkg-config bison zstd unifdef python3; do
    printf "  %-12s -> %s\n" "$tool" "$(command -v "$tool" 2>/dev/null || echo 'MISSING')"
  done
  echo "=== 私有资产清单 ($ASSETS_DIR) ==="
  for f in "$ZAP_SRC" "$DTB_PATH" "$FD_PATH" "$AVB_PY" "$AVB_KEY" "$LAB1_IMG"; do
    if [ -f "$f" ]; then
      printf "  [OK]      %s\n" "$f"
    else
      printf "  [MISSING] %s\n" "$f"
    fi
  done
}

cmd_init() {
  resolve_profile "${1:-ipados}"
  ensure_brew_path
  mkdir -p "$WS_ROOT"

  if [ ! -d "$UNIXNU_DIR/.git" ]; then
    echo "==> 克隆 UniXNU 主仓库至 $UNIXNU_DIR"
    git clone --recurse-submodules https://github.com/UniXNU/UniXNU.git "$UNIXNU_DIR"
  fi
  if [ ! -d "$UEFI_DIR/.git" ]; then
    echo "==> 克隆 uefi-sheng 至 $UEFI_DIR"
    git clone https://github.com/UniXNU/uefi-sheng.git "$UEFI_DIR"
    git -C "$UEFI_DIR" submodule update --init --depth 1 -- \
      Common/Mu Common/Mu_OEM_Sample Silicium-ACPI Silicon/Silicium/OpensslPkg/Library/OpensslLib/openssl
  fi

  sync_private_and_profiles

  cd "$UNIXNU_DIR"
  ./unixnu defconfig "$DEFCONFIG" --os "$OS_PROFILE" -D "$REPO_ROOT/board"
  ./unixnu fetch --os "$OS_PROFILE" -D "$REPO_ROOT/board"
  ./unixnu status --os "$OS_PROFILE" -D "$REPO_ROOT/board" --json
  ./unixnu ipsw fetch --os "$OS_PROFILE" -D "$REPO_ROOT/board"
  echo "==> 初始化完成 ($OS_PROFILE)"
}

cmd_kernel() {
  resolve_profile "${1:-ipados}"
  ensure_brew_path
  if [ ! -d "$UNIXNU_DIR" ]; then
    echo "error: 请先运行 ./scripts/build-macos-local.sh init $1" >&2
    exit 1
  fi
  if [ ! -f "$ZAP_SRC" ] && [ ! -f "$REPO_ROOT/board/.cache/firmware/pd2227-gpu/a740_zap.mbn" ]; then
    echo "error: 缺少 vivo 签名 GPU 固件 a740_zap.mbn ($ZAP_SRC)" >&2
    exit 1
  fi

  sync_private_and_profiles
  cd "$UNIXNU_DIR"
  ./unixnu defconfig "$DEFCONFIG" --os "$OS_PROFILE" -D "$REPO_ROOT/board"

  local kc=""
  if [ "$OS_PROFILE" = "ios-27.0.1-24A446" ]; then
    kc="$(find out/ipsw -iname '*v54*' -type f | head -n 1 || true)"
  else
    kc="$(find out/ipsw -iname '*j817*' -o -iname '*j818*' -o -iname '*kernelcache*' -type f | grep -v 'v54' | head -n 1 || true)"
  fi
  [ -z "$kc" ] && kc="$(find out/ipsw -iname '*kernelcache*' -type f | head -n 1 || true)"
  echo "==> OS_PROFILE=$OS_PROFILE  KernelCache=${kc:-none}"

  local jobs
  jobs="$(sysctl -n hw.ncpu 2>/dev/null || nproc || echo 8)"
  local args=(--os "$OS_PROFILE" -D "$REPO_ROOT/board" -j "$jobs")
  if [ "${SKIP_PRELINK:-0}" = "1" ]; then
    args+=(--skip-prelink)
  elif [ -n "$kc" ]; then
    args+=(--kernelcache "$kc")
  fi

  ./unixnu build kernel "${args[@]}"

  local out_dir="$UNIXNU_DIR/out/pd2227/$OS_PROFILE/$CFG_DIR"
  local dest_dir="$REPO_ROOT/artifacts/$ART_SUBDIR"
  mkdir -p "$dest_dir/logs"
  cp -f "$out_dir/kernel/kernel.macho" "$dest_dir/kernel.macho"
  if [ -f "$out_dir/tree/build/sheng-source-storage/root-policies.bin" ]; then
    cp -f "$out_dir/tree/build/sheng-source-storage/root-policies.bin" "$dest_dir/root-policies.bin"
  fi
  find "$out_dir" -name '*.log' -exec cp -f {} "$dest_dir/logs/" \; 2>/dev/null || true

  echo "==> 内核构建完成："
  shasum -a 256 "$dest_dir/kernel.macho" "$dest_dir/root-policies.bin" 2>/dev/null || true
}

cmd_firmware() {
  ensure_brew_path
  sync_private_and_profiles
  cd "$UNIXNU_DIR"
  ./unixnu build package --uefi "$UEFI_DIR" --clang-bin "$LLVM_BIN"
  ./unixnu build firmware --uefi "$UEFI_DIR" --clang-bin "$LLVM_BIN" --skip-preflight
  local built_fd="$UEFI_DIR/Build/pd2227Pkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
  if [ -f "$built_fd" ]; then
    mkdir -p "$ASSETS_DIR/uefi"
    cp -f "$built_fd" "$ASSETS_DIR/uefi/SILICIUM_UEFI.fd"
    echo "==> UEFI 固件已更新至 $ASSETS_DIR/uefi/SILICIUM_UEFI.fd"
    shasum -a 256 "$ASSETS_DIR/uefi/SILICIUM_UEFI.fd"
  fi
}

cmd_bootimg() {
  resolve_profile "${1:-ipados}"
  ensure_brew_path
  sync_private_and_profiles

  local dest_dir="$REPO_ROOT/artifacts/$ART_SUBDIR"
  local kernel="$dest_dir/kernel.macho"
  local policies="$dest_dir/root-policies.bin"
  local out_dir="$UNIXNU_DIR/out/pd2227/$OS_PROFILE/$CFG_DIR"
  local tree="$out_dir/tree"

  for f in "$kernel" "$policies" "$FD_PATH" "$DTB_PATH" "$AVB_PY" "$AVB_KEY"; do
    if [ ! -f "$f" ]; then
      echo "error: 缺少必需文件: $f" >&2
      exit 1
    fi
  done

  cd "$UNIXNU_DIR"
  ./unixnu defconfig "$DEFCONFIG" --os "$OS_PROFILE" -D "$REPO_ROOT/board"
  mkdir -p "$tree/build/sheng-source-storage"
  cp -f "$policies" "$tree/build/sheng-source-storage/root-policies.bin"

  local payload_args=(
    --os "$OS_PROFILE"
    -D "$REPO_ROOT/board"
    --uefi "$UEFI_DIR"
    --kernel "$kernel"
  )
  if [ -n "${DATA_RAMDISK:-}" ]; then
    payload_args+=(--data-ramdisk "$DATA_RAMDISK")
  elif [ -f "$out_dir/.config" ]; then
    python3 - "$out_dir/.config" <<'PY'
import pathlib, sys
p = pathlib.Path(sys.argv[1])
p.write_text(p.read_text().replace("CONFIG_XNU_OWNER_DATA_MOUNT=y\n", "CONFIG_XNU_OWNER_DATA_MOUNT=n\n"))
PY
  fi

  ./unixnu build payload "${payload_args[@]}"

  local payload_img="$out_dir/payload/payload.img"
  local raw_img="$out_dir/${OUT_IMG_NAME%-avb.img}.img"
  local avb_img="$dest_dir/$OUT_IMG_NAME"

  ./unixnu bootimg \
    --os "$OS_PROFILE" \
    -D "$REPO_ROOT/board" \
    --uefi "$UEFI_DIR" \
    --clang-bin "$LLVM_BIN" \
    --fd "$FD_PATH" \
    --dtb "$DTB_PATH" \
    --ramdisk "$payload_img" \
    -o "$raw_img"

  cp -f "$raw_img" "$avb_img"
  python3 "$AVB_PY" add_hash_footer \
    --image "$avb_img" \
    --partition_name boot \
    --partition_size 100663296 \
    --algorithm SHA256_RSA2048 \
    --key "$AVB_KEY" \
    --hash_algorithm sha256 \
    --rollback_index 0 \
    --flags 0 \
    --prop com.android.build.boot.os_version:13 \
    --prop com.android.build.boot.security_patch:2026-06-05 \
    --prop com.android.build.boot.fingerprint:vivo/PD2227/PD2227:13/TP1A.220624.014/compiler260821141653:user/release-keys

  python3 "$AVB_PY" info_image --image "$avb_img"
  ls -lh "$avb_img"
  shasum -a 256 "$kernel" "$policies" "$avb_img"
}

cmd_restore() {
  if [ ! -f "$LAB1_IMG" ]; then
    echo "error: 找不到 Lab1 回退镜像: $LAB1_IMG" >&2
    exit 1
  fi
  echo "==> 校验 Lab1 回退镜像 SHA-256..."
  local sha
  sha="$(shasum -a 256 "$LAB1_IMG" | awk '{print $1}')"
  if [ "$sha" != "8c3626ebf846700a695704915ab7aaa6fd7b7a9f2832432deae9c8907badc3cc" ]; then
    echo "error: Lab1 镜像 SHA-256 异常: $sha" >&2
    exit 1
  fi
  fastboot devices
  fastboot flash boot_a "$LAB1_IMG"
  fastboot reboot
}

main() {
  local sub="${1:-help}"
  shift || true
  case "$sub" in
    check)    cmd_check "$@" ;;
    init)     cmd_init "$@" ;;
    kernel)   cmd_kernel "$@" ;;
    firmware) cmd_firmware "$@" ;;
    bootimg)  cmd_bootimg "$@" ;;
    all)      cmd_kernel "$@"; cmd_bootimg "$@" ;;
    restore)  cmd_restore "$@" ;;
    *)        usage ;;
  esac
}

main "$@"
