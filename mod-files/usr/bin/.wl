#!/bin/bash
# written by fd21d69f9adc05e461ac
# to ensure nix commands are in $PATH, just use the boilerplate all over this project
if [[ -d /usr/local/nix/store ]]; then
  if ! mountpoint -q /nix; then
    mkdir -p /nix
    mount --bind /usr/local/nix /nix
  fi
  source /nix/var/nix/profiles/default/etc/profile.d/nix.sh
  unset LD_LIBRARY_PATH
fi
markdir=/usr/local/.markers

fhs=
args=()
for arg in "$@"; do
 [[ $arg = --fhs ]] && fhs=fhs-cros || args+=("$arg")
done

# wayland setup
export XDG_RUNTIME_DIR=/run/user/$(id -u)
mkdir -p -m 0700 "$XDG_RUNTIME_DIR"
export WAYLAND_DISPLAY=/run/chrome/wayland-0
export WINEDEBUG=${WINEDEBUG:-fixme-all,err-waylanddrv}

# cursor setup
ADWAITA=$(nix-build '<nixpkgs>' -A adwaita-icon-theme --no-out-link 2>/dev/null | tail -n 1)
export XCURSOR_PATH=$ADWAITA/share/icons:/root/.nix-profile/share/icons
export XCURSOR_THEME=Adwaita
export XCURSOR_SIZE=$(cat /usr/local/.markers/curSize || echo 48)
export WLSHIM_WRITE_CURSOR_SIZE=$markdir/curSize

# mesa setup
MESA=$(nix-build '<nixpkgs>' -A mesa --no-out-link | tail -n 1)
export __EGL_VENDOR_LIBRARY_FILENAMES=$MESA/share/glvnd/egl_vendor.d/50_mesa.json
export VK_DRIVER_FILES=$MESA/share/vulkan/icd.d/intel_icd.x86_64.json
export GALLIUM_DRIVER=${GALLIUM_DRIVER:-zink}
if [ ! -e /run/opengl-driver/lib/gbm ] && [ "$(id -u)" = 0 ]; then
  nix-build '<nixpkgs>' -A mesa -o /usr/local/.nixcache/opengl-driver > /dev/null &&
    ln -sfn /usr/local/.nixcache/opengl-driver /run/opengl-driver
fi

# wine setup
export WINEPREFIX=${WINEPREFIX:-/usr/local/wine64}
export WINEARCH=win64
export DXVK_LOG_LEVEL=warn

# shim v4 wayland calls to v3
export LD_PRELOAD="/lib/wlshim.so"
export WLSHIM_FAKE=${WLSHIM_FAKE:-wl_compositor=4,zwp_linux_dmabuf_v1=4}
export WLSHIM_FPS=${WLSHIM_FPS:-60}
case "$(basename "$1")" in wine|wine64) export WLSHIM_LOGICAL_MODE=${WLSHIM_LOGICAL_MODE:-1};; esac

# get ALSA to work with CRAS
export LD_LIBRARY_PATH=/usr/local/cras-lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}

exec ${fhs:+"$fhs"} "${args[@]}"
