#!/bin/bash
# written by DMD

# -- Pre TUI init --
source /usr/lib/libmosh.sh 2>/dev/null
source /usr/lib/libmosh-lists.sh 2>/dev/null

mkdir -p /dev/pts /run /tmp/var
mountpoint -q /dev/pts || mount -t devpts devpts /dev/pts
mountpoint -q /run || mount -t tmpfs tmpfs /run
mountpoint -q /tmp/var || mount --bind /tmp/var/ /var/

echo -e "starting udevd so skid frecon can see the keyboard"
export SYSTEMD_IGNORE_CHROOT=1 # this chroot is good ok?
/sbin/udevd --daemon 2>/dev/null
udevadm trigger --action=add
udevadm settle

echo -e "launching frecon..."
/sbin/frecon --daemon --clear 0x000000 --enable-vt1 --enable-vts --enable-osc --no-login

echo -e "waiting for /run/frecon/vt0"
for i in $(seq 1 20); do
  [ -e /run/frecon/vt0 ] && break
  sleep 0.1
done

echo -e "Starting initmosh..."
sleep 2

for i in $(seq 1 20); do
  [ -e /run/frecon/vt0 ] && break
  sleep 0.1
done

if [ -e /run/frecon/vt0 ]; then
  [ -e /run/frecon/current ] && printf "\033]switchvt:0\a" > /run/frecon/current
  printf "\033]input:on\a" > /run/frecon/current
  printf "\033]input:on\a" > /run/frecon/vt0

  exec </run/frecon/vt0 >/run/frecon/vt0 2>&1
  export TERM=xterm
  stty -echo -icanon min 1 time 0 2>/dev/null || stty -echo
fi

if [ -z "$inits" ]; then
  export inits=1
  if command -v setsid >/dev/null 2>&1; then
    exec setsid -c /bin/bash "$0" "$@" </run/frecon/vt0 >/run/frecon/vt0 2>&1
  fi
fi
sleep 1
clear
mouse_enabled=0

stty -echo
menu_logo() {
  if [[ $displaydefaultlogo -eq 1 ]]; then
  cat << 'EOF'
  
+-----------------------------------------------------------------------------+
|       .       *       .            .      *        .       *          .     |
|     *      .       *       .   *        .       .       *       .   *       |
|   .    *       .       .   *       .       *        .       .       *       |
|      .   M *       .   D   *        .     O     *       .   T  *          . |
|   *      .      O  *      .   *  B      .      .    O   *       .    *      |
|       .      *        .        *       .      *       .         *       .   |
|   .       *        .       .       *      .       *        .       .       *|
|      *       .       .   *       .          *       .       .   *       .   |
|   .    *       .                .       * .    *      .              .     *|
|     .     *       .       *        .         .     *      .       *       . |
+-----------------------------------------------------------------------------+
-- Modmium Modboot --
EOF
  else
    echo -e "$logo"
  fi
  displaymilestone=0
}
# -- FUNCTIONS --

corefconfirm(){
  echo -e ":whale:"
  sleep 1
}

test(){
  echo -e "thank you for helping test features early :D"
  sleep 1
  coref
}

managef(){
  options=("Confirm" "Exit")
  functions=("corefconfirm" "quit")
  num_options=${#options[@]}
  listmenu=1
  listnames=()
  listdescs=()
  listcmds=()

  for manifest in /mod/*/manifest.json; do
    [ -f "$manifest" ] || continue
    moddir=$(dirname "$manifest")
    id=$(jq -r '.id // empty' "$manifest")
    name=$(jq -r '.name // empty' "$manifest")
    desc=$(jq -r '.description // empty' "$manifest")
    internal=$(jq -r '.internal // false' "$manifest")
    [ -n "$id" ]   || continue
    [ -n "$name" ] || continue

    if [ "$internal" = "true" ]; then
      if [ -f "$moddir/.disabled" ]; then
        listnames+=("$name ${Y}(core) ${R}[disabled]${N}")
      else
        listnames+=("$name ${Y}(core) ${G}[enabled]${N}")
      fi
    else
      if [ -f "$moddir/.disabled" ]; then
        listnames+=("$name ${R}[disabled]${N}")
      else
        listnames+=("$name ${G}[enabled]${N}")
      fi
    fi
    listdescs+=("${desc:-No description}")
  done
  listboxtitle="TBD"
  displaydefaultlogo=0
  logo="-- TBD --"
  menuText=""
  full_menu
}

coref(){
  options=("Confirm" "Exit")
  functions=("corefconfirm" "quit")
  num_options=${#options[@]}
  listmenu=1
  listnames=("TBD1" "TBD2")
  listdescs=("a placeholder" "another placeholder")
  listcmds=("test" "test")
  listboxtitle="TBD"
  displaydefaultlogo=0
  logo="-- TBD --"
  menuText=""
  full_menu
}

manage(){
  employ managef
  menu_reset
  full_menu
}

core(){
  employ coref
  menu_reset
  full_menu
}

featured(){
  echo "featured"
  sleep 1
  menu_reset
  full_menu
}

bash(){
  tput cnorm
  stty echo
  export PS1='\[\033]0;modboot:\w\007\]\[\033[01;31m\]modboot\[\033[01;34m\] \w \$\[\033[00m\] '
  employ /bin/bash
  sleep 1
  menu_reset
  full_menu
}
exit(){
  sync;sync;sync
  sleep 1
  echo 1 > /proc/sys/kernel/sysrq
  echo b > /proc/sysrq-trigger
}

# -- MAIN SCRIPT --
tput civis # :whale:
menu_reset() {
  menuText="${D}Modboot is Modmium's linux boot menu & builtin recovery tool!${N}\n"
  center_menu=1
  voffset=5
  listmenu=0
  displaydefaultlogo=1
  selected_index=0
  options=("placeholder" "placeholder" "placeholder" "Bash" "Reboot")
  functions=("manage" "core" "featured" "bash" "exit")
  num_options=${#options[@]}
}

menu_reset
clear
full_menu
tput cnorm
selector
