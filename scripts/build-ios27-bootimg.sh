#!/usr/bin/env bash
# Reproducible real iPhone 17 Pro Max (iPhone18,2 / V54AP / A19 Pro) iOS 27.0.1 (24A446)
# 96 MiB AVB boot image build inside WSL PD2227-evox17-D
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
"$REPO_ROOT/scripts/sync-to-wsl.sh"

KERNEL="${1:-$REPO_ROOT/artifacts/ios27-kernel/kernel.macho}"
POLICIES="${2:-$REPO_ROOT/artifacts/ios27-kernel/root-policies.bin}"
DATA_RAMDISK="${3:-}"
if [ ! -f "$KERNEL" ]; then
  echo "error: iOS 27 kernel.macho not found: $KERNEL" >&2
  exit 1
fi
if [ ! -f "$POLICIES" ]; then
  echo "error: iOS 27 root-policies.bin not found: $POLICIES" >&2
  exit 1
fi

FD="/root/pd2227-unixnu/uefi-sheng/Build/pd2227Pkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
DTB="/root/pd2227-unixnu/stock-extracted/pd2227-uefi.dtb"
OUT_TMP="/root/pd2227-unixnu/ios27-test"
mkdir -p "$OUT_TMP"

cd /root/pd2227-unixnu/UniXNU
OUT_DIR="/root/pd2227-unixnu/UniXNU/out/pd2227/ios-27.0.1-24A446/pd2227_ios27"
TREE="$OUT_DIR/tree"
mkdir -p "$TREE/build/sheng-source-storage"
cp "$POLICIES" "$TREE/build/sheng-source-storage/root-policies.bin"

PAYLOAD_ARGS=(
  --os ios-27.0.1-24A446
  -D /root/pd2227-unixnu/UniXNU-pd2227
  --uefi /root/pd2227-unixnu/uefi-sheng
  --kernel "$KERNEL"
)
if [ -n "$DATA_RAMDISK" ]; then
  PAYLOAD_ARGS+=(--data-ramdisk "$DATA_RAMDISK")
elif [ -f "$OUT_DIR/.config" ]; then
  sed -i 's/^CONFIG_XNU_OWNER_DATA_MOUNT=y$/CONFIG_XNU_OWNER_DATA_MOUNT=n/' "$OUT_DIR/.config"
fi

./unixnu build payload "${PAYLOAD_ARGS[@]}"

PAYLOAD_IMG="$OUT_DIR/payload/payload.img"
RAW_IMG="$OUT_TMP/PD2227-UniXNU-iOS27-iPhone18_2-boot.img"
AVB_IMG="$OUT_TMP/PD2227-UniXNU-iOS27-iPhone18_2-boot-avb.img"

./unixnu bootimg \
  --os ios-27.0.1-24A446 \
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

OUT_IMG="$REPO_ROOT/artifacts/ios27-kernel/PD2227-UniXNU-iOS27-iPhone18_2-boot-avb.img"
cp "$AVB_IMG" "$OUT_IMG"
stat -c '%n: %s bytes' "$OUT_IMG"
"$AVB" info_image --image "$OUT_IMG"
sha256sum "$KERNEL" "$POLICIES" "$OUT_IMG"
