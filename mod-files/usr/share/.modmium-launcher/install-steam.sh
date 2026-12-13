#!/bin/bash
# written by fd21d69f9adc05e461ac

set -e
mark=/usr/local/.markers/steam
mkdir -p /usr/local/.markers /usr/local/.nixroots
[ -f "$mark" ] && { echo "Steam already installed."; exit 0; }

# keep the device awake for the whole download: powerd would otherwise suspend
# and drop the network mid-install (which leaves a half-installed Steam). restore it however we exit.
powerd_up=
if status powerd 2>/dev/null | grep -q start/running; then powerd_up=1; fi
restore_power() { [ -n "$powerd_up" ] && start powerd >/dev/null 2>&1 || true; }
trap restore_power EXIT
[ -n "$powerd_up" ] && { echo "Pausing power management so the device stays awake during install."; stop powerd >/dev/null 2>&1 || true; }

export NIXPKGS_ALLOW_UNFREE=1
echo "[1/3] Installing Steam's nixpkgs packages (steam, wine, xwayland, openbox, ...)."
echo "      This is the big one; several GB to download, no per-file output from nix. Just wait."
mix install dejavu_fonts dxvk openbox python3 steam util-linux.bin wayland-utils wineWow64Packages.full xdpyinfo xrdb xsetroot xwayland
# a dropped connection can leave mix 'successful' but incomplete, so confirm steam really landed
# before touching the marker, otherwise the tile would show "installed" with no working Steam.
command -v steam >/dev/null || { echo "ERROR: the steam package did not install (network drop?). Try again."; exit 1; }

echo "[2/3] Building 32-bit mesa and the mingw cross-compilers (for Steamworks DRM)."
for pkg in pkgsi686Linux.mesa pkgsCross.mingwW64.stdenv.cc pkgsCross.mingw32.stdenv.cc; do
  echo "      - $pkg"
  nix-build '<nixpkgs>' -A "$pkg" -o /usr/local/.nixroots/"$pkg"
done

echo "[3/3] Linking the steam-* helper scripts."
for script in steam-launch steam-patch-bwrap steam-set-compat steam-wine-daemon; do
  ln -sf /usr/bin/."$script" /usr/bin/"$script"
done
touch "$mark"
echo "Done. Click the Steam tile to launch it (first launch downloads the Steam client itself)."
