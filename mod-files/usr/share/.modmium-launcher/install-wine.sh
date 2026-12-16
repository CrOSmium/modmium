#!/bin/bash
# written by fd21d69f9adc05e461ac

set -e
mark=/usr/local/.markers/wineGui
mkdir -p /usr/local/.markers
[ -f "$mark" ] && { echo "Wine already installed."; exit 0; }

export WINEPREFIX=/usr/local/wine64
export WINEARCH=win64

echo "Installing wine + dxvk (large download, can take a while)..."
mix install wineWow64Packages.full dxvk
rm -rf "$WINEPREFIX" # fresh prefix (also repairs a broken one)
chown root:root /usr/local 2>/dev/null || true # wine refuses a prefix in a dir it doesn't own
wl wineboot -u # initialize the prefix
DXVK=$(nix-build '<nixpkgs>' -A dxvk --no-out-link | tail -n 1)
sleep 3 # let wineboot settle (timing issue otherwise)
COLUMNS=80 LINES=24 wl "$DXVK/bin/setup_dxvk.sh" install -p "$WINEPREFIX"
touch "$mark" # marker, so the launcher knows wine is ready
echo "Done."
