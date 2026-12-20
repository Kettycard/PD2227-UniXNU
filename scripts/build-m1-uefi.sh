#!/usr/bin/env bash
# Reproducible M1 UEFI + 96 MiB AVB boot image build inside WSL PD2227-evox17-D
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
"$REPO_ROOT/scripts/sync-to-wsl.sh"

git -C /root/pd2227-unixnu/UniXNU/out/feeds/mu_basecore-8f10084c checkout -- .
cd /root/pd2227-unixnu/UniXNU
export CLANG_BIN=/usr/bin
export CLANGPDB_AARCH64_PREFIX=aarch64-linux-gnu-
./unixnu build package --uefi /root/pd2227-unixnu/uefi-sheng --clang-bin /usr/bin
./unixnu build firmware --uefi /root/pd2227-unixnu/uefi-sheng --clang-bin /usr/bin --skip-preflight

FD="/root/pd2227-unixnu/uefi-sheng/Build/pd2227Pkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
M1_DIR="/root/pd2227-unixnu/m1-test"
RAMDISK="$M1_DIR/m1-menu-ramdisk.img"
RAW_IMG="$M1_DIR/PD2227-UniXNU-M1-UEFI-1080p-boot.img"
AVB_IMG="$M1_DIR/PD2227-UniXNU-M1-UEFI-1080p-boot-avb.img"

./unixnu bootimg \
  --uefi /root/pd2227-unixnu/uefi-sheng \
  --clang-bin /usr/bin \
  --fd "$FD" \
  --dtb /root/pd2227-unixnu/stock-extracted/pd2227-uefi.dtb \
  --ramdisk "$RAMDISK" \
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

cp "$AVB_IMG" "$REPO_ROOT/artifacts/m1-uefi/PD2227-UniXNU-M1-UEFI-1080p-boot-avb.img"
sha256sum "$REPO_ROOT/artifacts/m1-uefi/PD2227-UniXNU-M1-UEFI-1080p-boot-avb.img"
