#!/usr/bin/env bash
# Reproducible M3b XNU (unixnu-only UFS + Adreno 740 GPU w/ vivo a740_zap.mbn + display + KeyStore + HID + Synaptics TCM touch)
# 96 MiB AVB boot image build inside WSL PD2227-evox17-D
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
"$REPO_ROOT/scripts/sync-to-wsl.sh"

KERNEL="${1:-$REPO_ROOT/artifacts/m3b-kernel/kernel.macho}"
POLICIES="${2:-$REPO_ROOT/artifacts/m3b-kernel/root-policies.bin}"
DATA_RAMDISK="${3:-}"
if [ ! -f "$KERNEL" ]; then
  echo "error: M3b kernel.macho not found: $KERNEL" >&2
  exit 1
fi
if [ ! -f "$POLICIES" ]; then
  echo "error: M3b root-policies.bin not found: $POLICIES" >&2
  exit 1
fi

FD="/root/pd2227-unixnu/uefi-sheng/Build/pd2227Pkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
DTB="/root/pd2227-unixnu/stock-extracted/pd2227-uefi.dtb"
M3B_DIR="/root/pd2227-unixnu/m3b-test"
mkdir -p "$M3B_DIR"

cd /root/pd2227-unixnu/UniXNU
OUT_DIR="/root/pd2227-unixnu/UniXNU/out/pd2227/ipados-27.0.1-24A446/pd2227_ipados27"
TREE="$OUT_DIR/tree"
mkdir -p "$TREE/build/sheng-source-storage"
cp "$POLICIES" "$TREE/build/sheng-source-storage/root-policies.bin"

PAYLOAD_ARGS=(-D /root/pd2227-unixnu/UniXNU-pd2227 --uefi /root/pd2227-unixnu/uefi-sheng --kernel "$KERNEL")
if [ -n "$DATA_RAMDISK" ]; then
  PAYLOAD_ARGS+=(--data-ramdisk "$DATA_RAMDISK")
elif [ -f "$OUT_DIR/.config" ]; then
  # M3b bare-metal hardware probe mode (no unixnu Data partition yet): avoid bundling a dummy RAMDisk
  sed -i 's/^CONFIG_XNU_OWNER_DATA_MOUNT=y$/CONFIG_XNU_OWNER_DATA_MOUNT=n/' "$OUT_DIR/.config"
fi

./unixnu build payload "${PAYLOAD_ARGS[@]}"

PAYLOAD_IMG="$(find out/pd2227 -name payload.img | head -n 1)"
RAW_IMG="$M3B_DIR/PD2227-UniXNU-M3b-XNU-boot.img"
AVB_IMG="$M3B_DIR/PD2227-UniXNU-M3b-XNU-boot-avb.img"

./unixnu bootimg \
  -D /root/pd2227-unixnu/UniXNU-pd2227 \
  --uefi /root/pd2227-unixnu/uefi-sheng \
  --clang-bin /usr/bin \
  --fd "$FD" \
  --dtb "$DTB" \
  --ramdisk "$PAYLOAD_IMG" \
  -o "$RAW_IMG"

AVB="/root/pd2227-evox17/src/out-pd2227-a17/host/linux-x86/bin/avbtool"
KEY="/root/pd2227-evox17/src/external/avb/test/data/testkey_rsa2048.pem"
cp "$RAW_IMG" "$AVB_IMG"
"$AVB" add_hash_footer \
  --image "$AVB_IMG" \
  --partition_name boot \
  --partition_size 100663296 \
  --algorithm SHA256_RSA2048 \
  --key "$KEY" \
  --hash_algorithm sha256 \
  --rollback_index 0 \
  --flags 0 \
  --prop com.android.build.boot.os_version:13 \
  --prop com.android.build.boot.security_patch:2026-06-05 \
  --prop com.android.build.boot.fingerprint:vivo/PD2227/PD2227:13/TP1A.220624.014/compiler260821141653:user/release-keys

OUT_IMG="$REPO_ROOT/artifacts/m3b-kernel/PD2227-UniXNU-M3b-XNU-boot-avb.img"
cp "$AVB_IMG" "$OUT_IMG"
stat -c '%n: %s bytes' "$OUT_IMG"
"$AVB" info_image --image "$OUT_IMG"
sha256sum "$KERNEL" "$POLICIES" "$OUT_IMG"
