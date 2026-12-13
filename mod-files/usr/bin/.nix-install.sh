#!/bin/bash
# written by lxrd
set -e

MARKER="/usr/local/.nix_install_done"

if [ -f "$MARKER" ]; then
  echo "Nix has already been installed. To reinstall, run:"
  echo "rm -rf $MARKER"
  sleep 3
  exit 0
fi

umount -R /nix || true
rm -rf /nix /usr/local/nix
mkdir -p /usr/local/tmp /usr/local/nix /nix
mount --bind /usr/local/nix /nix

groupadd -g 30000 nixbld 2>/dev/null || true
for i in $(seq 1 32); do
  useradd -u $((30000 + i)) -g nixbld -G nixbld \
    -d /var/empty -s /sbin/nologin \
    -c "Nix build user $i" nixbld$i 2>/dev/null || true
done

curl -L https://nixos.org/nix/install -o /usr/local/tmp/install.sh
TMPDIR=/usr/local/tmp sh /usr/local/tmp/install.sh
sync

ln -sf /usr/bin/.mix /usr/bin/mix

touch "$MARKER"
