#!/usr/bin/env bash
# Sync PD2227-UniXNU repo sources into WSL build workspace /root/pd2227-unixnu
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WSL_ROOT="/root/pd2227-unixnu"

rsync -a --delete --exclude='.git' "$REPO_ROOT/board/" "$WSL_ROOT/UniXNU-pd2227/"
rsync -a --delete "$REPO_ROOT/uefi/Platforms/Vivo/pd2227Pkg/" "$WSL_ROOT/uefi-sheng/Platforms/Vivo/pd2227Pkg/"
cp "$REPO_ROOT/uefi/Resources/Configs/pd2227.toml" "$WSL_ROOT/uefi-sheng/Resources/Configs/pd2227.toml"
echo "Synced PD2227 board and UEFI package into $WSL_ROOT"
