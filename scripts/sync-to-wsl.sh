#!/usr/bin/env bash
# Sync PD2227-UniXNU repo sources (board, UEFI package, and custom iPhone OS profiles) into WSL /root/pd2227-unixnu
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WSL_ROOT="/root/pd2227-unixnu"

rsync -a --delete --exclude='.git' --exclude='.cache/' "$REPO_ROOT/board/" "$WSL_ROOT/UniXNU-pd2227/"
if [ -d "$REPO_ROOT/board/.cache/firmware/pd2227-gpu" ]; then
  mkdir -p "$WSL_ROOT/UniXNU-pd2227/.cache/firmware/pd2227-gpu"
  cp -f "$REPO_ROOT/board/.cache/firmware/pd2227-gpu/"* "$WSL_ROOT/UniXNU-pd2227/.cache/firmware/pd2227-gpu/" 2>/dev/null || true
fi
rsync -a --delete "$REPO_ROOT/uefi/Platforms/Vivo/pd2227Pkg/" "$WSL_ROOT/uefi-sheng/Platforms/Vivo/pd2227Pkg/"
cp "$REPO_ROOT/uefi/Resources/Configs/pd2227.toml" "$WSL_ROOT/uefi-sheng/Resources/Configs/pd2227.toml"

# Inject custom PD2227 OS profiles (e.g. real iPhone ios-27.0.1-24A446) and XnuPrelink fixtures
if [ -d "$REPO_ROOT/os-profiles/ios-27.0.1-24A446" ]; then
  rsync -a --delete "$REPO_ROOT/os-profiles/ios-27.0.1-24A446/" "$WSL_ROOT/UniXNU/profiles/os/ios-27.0.1-24A446/"
  if [ -f "$REPO_ROOT/os-profiles/ios-27.0.1-24A446/fileset-24A446-iphone16_2-symbols.json" ]; then
    cp "$REPO_ROOT/os-profiles/ios-27.0.1-24A446/fileset-24A446-iphone16_2-symbols.json" \
       "$WSL_ROOT/UniXNU/kits/XnuPrelink/fixtures/fileset-24A446-iphone16_2-symbols.json"
  fi
fi
echo "Synced PD2227 board, UEFI package, and ios-27.0.1-24A446 profile into $WSL_ROOT"
