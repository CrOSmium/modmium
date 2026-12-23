#!/bin/bash
# written by mariah carey and DMD

fail(){
  start powerd &>/dev/null
  local ec=$?
  echo -e "$1"
  sleep 2
  [[ ! $ec -eq 0 ]] && exit $ec
  exit 1
}

# -- Pre TUI init --
stty -echo
source /usr/lib/libmosh.sh
owner=$(cat /usr/share/.gitowner 2>/dev/null)
repo=$(cat /usr/share/.gitrepo 2>/dev/null)

if ! which git &>/dev/null || ! which file &>/dev/null; then
  echo -e "${R}Dependencies not installed, installing...${N}"
  source /etc/profile # required to get emerge working in mosh
  if [[ ! -f ${markdir}/devinstall_complete ]]; then
    printf 'y\n\nn' | dev_install --reinstall || fail "${R}Could not install dependencies. Connect to the internet first.${N}"
    mkdir -p ${markdir}
    touch ${markdir}/devinstall_complete
  fi
  ldconfig # reload shared libraries to include python libs
  emerge git file
  cp -r /usr/local/usr/share/git-core/templates /usr/share/git-core # fix the warning about git templates being missing
fi

intdis=$(rootdev -d)
if echo "$intdis" | grep -q '[0-9]$'; then
  intdis_prefix="$intdis"p
else
  intdis_prefix="$intdis"
fi

# -- FUNCTIONS --
BOARD="$(grep '^CHROMEOS_RELEASE_DESCRIPTION=' /etc/lsb-release | awk '{print $NF}')"
getImageLink(){
  jsonLink="https://cdn.jsdelivr.net/gh/crosbreaker/chromeos-releases-data/data.json"
  echo -e "${G}Checking crosbreaker/chromeos-releases-data for recovery image URL...${N}"
  jsonData=$(curl -sL "$jsonLink")
  recoveryUrl=$(echo "$jsonData" | jq -r --arg board "$BOARD" --arg ver "$VERSION" '
    .[$board].images // []
    | map(select(
    .channel == "stable-channel" and
    (.chrome_version | startswith($ver + "."))
    ))
    | sort_by(.last_modified)
    | last
    | .url // empty
    ')
  if [[ -n $recoveryUrl && $recoveryUrl =~ dl\.google\.com ]]; then
    echo -e "${G}Recovery URL found!${N}"
    sleep 1
    return
  fi
  cresult=$(echo "$jsonData" | jq -r --arg board "$BOARD" --arg ver "$VERSION" '
    (.[$board].images // [])
    | map(select(.channel == "ltc-channel" or .channel == "lts-channel"))
    | map({
        url,
        channel,
        chrome_version,
        diff: (
          (.chrome_version | split(".")[0] | tonumber) -
          ($ver        | split(".")[0] | tonumber)
          | if . < 0 then -. else . end
        )
      })
    | sort_by(.diff)
    | first
    | "\(.chrome_version)|\(.channel)|\(.url)"
  ') # this is for lts/ltc fallback
  if [[ -n $cresult && $cresult != "||" ]]; then
    closever=$(cut -d'|' -f1 <<< "$cresult")
    closechan=$(cut -d'|' -f2 <<< "$cresult") # ..H-Hey, Modmium-chan!~
    closeurl=$(cut -d'|' -f3 <<< "$cresult")
    [[ $closechan == "lts-channel" ]] && ltv="LTS" || ltv="LTC"
    echo -e "${R}No stable version available for v${VERSION}, the closest available version is v${closever} (${ltv})${N}"
    read -rp "Would you like to use this version instead? [y/N] " confirm
    case "$confirm" in
      [yY])
        recoveryUrl="$closeurl"
        echo -e "${G}Recovery URL found!${N}"
        sleep 1
        ;;
      *)
        fail "${R}No recovery image selected, exiting.${N}"
        ;;
    esac
  else
    fail "${R}Recovery URL not found or invalid :(${N}"
  fi
}

askBranch(){
  branchfile="$(cat /.branch)"
  [[ $branchfile ]] || branchfile="stable"
  echo -e "[If you don't know what this means, just press enter]"
  case $branchfile in
    stable)
      echo -ne "Branch of Modmium to install (${B}stable${N}, nightly): "
      ;;
    nightly)
      echo -ne "Branch of Modmium to install (stable, ${B}nightly${N}): "
      ;;
    *)
      echo -ne "Branch of Modmium to install (stable, nightly, ${B}${branchfile}${N}): "
      ;;
  esac
  read -rep "" branchreq
  case $branchreq in
    nightly)
      branch="nightly"
      ;;
    stable)
      branch="stable"
      ;;
    "")
      branch="${branchfile}"
      ;;
    *)
      branch="${branchreq}"
      ;;
  esac
  echo # weird UI glitch if this isn't here, idk man
}

dropModFiles() {
  [[ -f /sbin/init.old ]] || cp -a /sbin/init /sbin/init.old # i hope there doesn't end up being 10000000 compat changes like this one in the future
  modFiles=$(find modmium/mod-files -mindepth 1 -name "*")
  for file in $modFiles; do
    if [[ -d $file ]]; then
      :
    elif [[ -f $file ]]; then
      realFile=$(echo "$file" | sed 's/^.*mod-files//')
      mkdir -p $(dirname $realFile)
      cp $file $realFile
      chown 0:0 $realFile
      chmod 777 $realFile
    fi
  done
  if [[ -d /usr/local/share/policy-test-tool ]]; then
     cp -r modmium/mod-files/usr/share/.policy-test-tool/* /usr/local/share/policy-test-tool
  fi
  arch=$(arch | sed 's/_/-/')
  [[ $arch == *"ARM"* ]] && arch=aarch64
  cp modmium/build-utils/lib/minioverride-${arch}.so /lib/minioverride.so
  cp modmium/build-utils/bin/clearsecbits-${arch} /usr/bin/clearsecbits
  mv modmium/mod-files/sbin/init /sbin/init # very scary! (also, this is done since using cp over init fails)
}

has_ssh_key() {
  [[ -f /root/.ssh/id_rsa || -f /root/.ssh/id_ed25519 || -f /root/.ssh/id_ecdsa || -f /root/.ssh/id_dsa ]]
}

updateModmium() {
  clear
  stty echo
  export PATH="${PATH}:/usr/local/libexec/git-core" # just in case, so we know git https will work
  askBranch
  mkdir -p /mnt/stateful_partition/git
  cd /mnt/stateful_partition/git
  [[ -d modmium ]] && rm -rf modmium
  if has_ssh_key; then
    mkdir -p /home/chronos/user/.ssh # Silence warnings about known hosts.
    git clone --depth 1 -b $branch --single-branch git@github.com:${owner:-CrOSmium}/${repo:-modmium}.git || fail "${R}Failed to clone repository, exiting...${N}"
  else
    git clone --depth 1 -b $branch --single-branch https://github.com/${owner:-CrOSmium}/${repo:-modmium}.git || fail "${R}Failed to clone repository, exiting...${N}"
  fi
  echo -e "${G}Successfully cloned repository!${N} Dropping new files..."
  dropModFiles || fail "${R}Failed to drop updated files, please make an issue report on https://github.com/${owner:-CrOSmium}/${repo:-modmium} with details of changes you made, if any...${N}"
  echo -e "${G}Cleaning up... (DO NOT RESTART YOUR DEVICE)${N}"
  rm -rf /mnt/stateful_partition/git/modmium
  echo "$branch" > /.branch # actually update branch
  if [[ $unconverted_fs == $FLAGS_TRUE ]]; then # extra syncing is only needed if you are using ext2 :3
    sleep 2
    sync;sync # for good luck
    sleep 1
    echo -e "${Y}Syncing... (DO NOT RESTART YOUR DEVICE)${N}"
    sync # maybe one more time helps
    sleep 3
  fi
  echo -e "${G}Done!${N}"
  sleep 2.67
  stty -echo
  exit
}

convertToExt4(){
  echo -e "${Y}Converting new RootFS to ext4...${N}"
  installRoot=${intdis_prefix}$(opposite_num $(get_booted_rootnum))
  tune2fs -O has_journal -J size=16 ${installRoot} || fail "${R}Conversion failed!${N}"
  e2fsck -fDy ${installRoot} || fail "${R}Conversion failed!${N}"
  tune2fs -O extents ${installRoot} || fail "${R}Conversion failed!${N}"
  e2fsck -fDy ${installRoot} || fail "${R}Conversion failed!${N}"
  resize2fs -b ${installRoot} || fail "${R}Conversion failed!${N}"
  e2fsck -fDy ${installRoot} || fail "${R}Conversion failed!${N}"
  tune2fs -O metadata_csum ${installRoot} || fail "${R}Conversion failed!${N}"
  e2fsck -fDy ${installRoot} || fail "${R}Conversion failed!${N}"
  echo -e "${G}Conversion succeeded!${N}"
  sync;sync;sync # oh how i love you sync, hopefully what is above this will make us less reliant on your help <3
}
get_booted_kernnum() {
  if (( $(cgpt show -n "$intdis" -i 2 -P) > $(cgpt show -n "$intdis" -i 4 -P) )); then
    echo -n 2
  else
    echo -n 4
  fi
}
get_booted_rootnum() {
  echo $(( $(get_booted_kernnum) + 1 ))
}
opposite_num() {
  case $1 in
    2) echo -n 4 ;;
    3) echo -n 5 ;;
    4) echo -n 2 ;;
    5) echo -n 3 ;;
    *) echo -n "skid" ;;
  esac
}

installCros() {
  stop powerd &>/dev/null
  ldconfig
  stty echo
  echo -e "${D}Note: this script grabs the current kernver and signs the new version with it, so there's no issues with upgrading or downgrading.${N}"
  echo -ne "Version of ChromeOS you want to install: "
  read -rep "" VERSION
  [[ $VERSION =~ ^[0-9]+$ ]] || fail "${R}Version must be numeric, exiting...${N}"
  if [[ $VERSION -lt $MILESTONE ]]; then
    echo -e "${R}WARNING: YOU ARE DOWNGRADING CHROMEOS ($MILESTONE -> $VERSION), THIS MAY CAUSE PROBLEMS OR WIPE USER DATA.${N}\nDo not make an issue report if you run into problems."
  echo -e "${B}Continue anyways? [y/N]${N}"
  read -rep ""
  if [[ $REPLY =~ ^[Yy]$ ]]; then
      echo -e "${B}Continuing...\n${N}"
    else
      fail "${R}Exiting...${N}"
    fi
  fi
  if [[ $VERSION -lt 131 ]]; then
    echo -e "${R}WARNING: VERSIONS BELOW 131 ARE NOT SUPPORTED.${N}\nDo not make an issue report if you run into problems."
    echo -e "${B}Continue anyways? [y/N]${N}"
    read -rep ""
    if [[ $REPLY =~ ^[Yy]$ ]]; then
      echo -e "${B}Continuing...${N}"
    else
      fail "${R}Exiting...${N}"
    fi
  fi
  [[ ( $MILESTONE -gt $VERSION ) && ( $MILESTONE -gt 140 ) ]] && echo -e "${Y}You may have to remove and sign back into your account(s) after downgrading. Continuing anyways...${N}"
  askBranch
  getImageLink

  installKern=${intdis_prefix}$(opposite_num $(get_booted_kernnum))
  installRoot=${intdis_prefix}$(opposite_num $(get_booted_rootnum))
  echo -e "${G}Installing ChromeOS to disk...${N}"
  cd /usr/local
  python -m venv .venv
  source .venv/bin/activate
  pip install requests &>/dev/null
  /usr/bin/stream.py --recovery-url "${recoveryUrl}" --kern-output "${installKern}" --root-output "${installRoot}" || fail "${R}Failed to install ChromeOS, refusing to change boot order, exiting...${N}"
  rm -rf .venv
  # thanks lxrd for that python script btw

  echo -e "${G}Removing verity from ChromeOS...${N}" # hey, it's me, it's skiddity. skid me anything!
  if [[ -d /usr/share/vboot/userkeys ]]; then
    keydir=/usr/share/vboot/userkeys
  else
    keydir=/usr/share/vboot/devkeys
  fi
  /usr/share/vboot/bin/make_dev_ssd.sh --remove_rootfs_verification --partitions $(opposite_num $(get_booted_kernnum)) --keys ${keydir} &>/dev/null
  futility dump_kernel_config ${installKern} > config.txt
  sed -i "s|cros_secure|cros_secure cros_debug|g" config.txt
  sed -i 's/  */ /g; s/^ //; s/ $//' config.txt # fix double spacing
  stop trunksd &>/dev/null || stop tcsd &>/dev/null
  rawkv=$(tpmc read 0x1008 9)
  start trunksd &>/dev/null || start tcsd &>/dev/null
  # this part inspired by aurora (though obviously not copy pasted), thanks soap :3
  bytes=()
  for byte in $rawkv; do
    while [[ -n $byte ]]; do
      bytes+=( "${byte:0:2}" )
      byte="${byte:2}"
    done
  done
  if [[ ${bytes[0]} -eq 10 ]]; then
    kernver=$(( ${bytes[4]}<<0 | ${bytes[5]}<<8 ))
  elif [[ ${bytes[0]} -eq 2 ]]; then
    kernver=$(( ${bytes[5]}<<0 | ${bytes[6]}<<8 ))
  fi
  # end aurora-inspired part
  futility vbutil_kernel --repack ${installKern} \
    --keyblock ${keydir}/kernel.keyblock \
    --signprivate ${keydir}/kernel_data_key.vbprivk \
    --config config.txt \
    --version $kernver \
    --oldblob ${installKern} || fail "${R}Failed to remove verity, exiting...${N}"
  rm -rf config.txt
  convertToExt4
  echo -e "${G}Installing Modmium ($branch) to ChromeOS...${N}"
  export PATH="${PATH}:/usr/local/libexec/git-core" # just in case, so we know git https will work
  mkdir -p /mnt/stateful_partition/git
  cd /mnt/stateful_partition/git
  [[ -d modmium ]] && rm -rf modmium
  if has_ssh_key; then
    git clone --depth 1 -b $branch --single-branch git@github.com:${owner:-CrOSmium}/${repo:-modmium}.git || fail "${R}Failed to clone repository, exiting...${N}"
  else
    git clone --depth 1 -b $branch --single-branch https://github.com/${owner:-CrOSmium}/${repo:-modmium}.git || fail "${R}Failed to clone repository, exiting...${N}"
  fi
  echo -e "${G}Successfully cloned repository!${N} Dropping new files..."

  cd modmium
  mount ${installRoot} mnt --mkdir
  if [[ -f /etc/chrome_dev.conf ]]; then
  mkdir -p mnt/etc
  cp -a /etc/chrome_dev.conf mnt/etc/chrome_dev.conf
  fi
  for file in $(find mod-files -mindepth 1 -name "*"); do
    if [[ -d $file ]]; then
      :
    elif [[ -f $file ]]; then
      oldFile=$(echo $file | sed 's/mod-files/mnt/')
      dir=$(dirname $oldFile)
      if [[ -f $oldFile ]]; then
        mv $oldFile "$oldFile".old
      fi
      mkdir -p $dir
      cp $file $oldFile
      chown 0:0 $oldFile
      chmod 777 $oldFile
    fi
  done
  arch=$(file mnt/bin/bash | awk -F', ' '{print $2}')
  [[ $arch == *"ARM"* ]] && arch=aarch64
  cp build-utils/lib/minioverride-${arch}.so mnt/lib/minioverride.so
  cp build-utils/bin/clearsecbits-${arch} mnt/usr/bin/clearsecbits
  rm -rf mnt/root/.force_update_firmware mnt/opt/google/cr50 mnt/opt/google/ti50
  [[ -d /usr/share/vboot/userkeys ]] && cp -r /usr/share/vboot/userkeys mnt/usr/share/vboot

  # now to copy relevant files to new root
  for file in /bootsplash /.branch; do
    [[ -d $file || -f $file ]] && cp -r $file mnt
  done
  [[ -d /nix ]] && mkdir mnt/nix # we don't copy contents because the actual contents are in stateful
  echo -e "${B}Copy root's files to new root? [Y/n]${N}"
  read -rep ""
  if [[ $REPLY =~ ^[Nn]$ ]]; then
    echo "Continuing..."
  else
    for file in $(find /root -mindepth 1 -maxdepth 1 -name "*"); do
      cp -r $file mnt/root
    done
  fi
  mkdir -p /tmp/install_marker
  mount ${intdis_prefix}12 /tmp/install_marker
  touch /tmp/install_marker/.install_complete
  umount /tmp/install_marker
  rmdir /tmp/install_marker
  echo -e "${G}Syncing filesystem (may take a while)...${N}"
  sync
  umount mnt
  cd .. && rm -rf modmium
  sync
  echo -e "Would you like to powerwash? (Can prevent Modmium from failing to boot the newly switched version)"
  echo -ne "[y/N]: "
  read pwr
  if [[ "$pwr" =~ ^[Yy]$ ]]; then
    echo -e "Your device ${R}will${N} powerwash on next boot."
    echo "fast safe keepimg" > /mnt/stateful_partition/factory_install_reset
    sleep 0.3
  else
    echo -e "Your device will ${R}NOT${N} powerwash on next boot."
    sleep 0.3
  fi
  # this is for compatability with other chromeos versions
  echo -e "${Y}Remove developer packages for compatibility with other ChromeOS versions? [Y/n]${N}"
  read -r
  if [[ ! $REPLY =~ ^[Nn]$ ]]; then
    echo -e "${G}Uninstalling packages...${N}"
    printf 'y\n' | dev_install --uninstall
    mkdir -p ${markdir}
    rm -f ${markdir}/devinstall_complete
  else
    echo -e "${B}Keeping packages installed.${N}"
  fi
  echo -e "Switching active kernel..."
  activekern=$(get_booted_kernnum)
  inactivekern=$(opposite_num "${activekern}")
  cgpt add -P 1 -T 0 -S 1 -i ${activekern} ${intdis}
  cgpt add -P 15 -T 6 -S 0 -i ${inactivekern} ${intdis}
  sync;sync;sync;sync
  echo -e "${G}Done! Would you like to reboot now? [Y/n]${N}"
  read -n1 -r
  if [[ $REPLY =~ ^[Nn]$ ]]; then
    echo -e "${B}Reboot when ready! Exiting...${N}"
    sleep 2
    start powerd &>/dev/null
    exit 0
  else
    echo -e "${B}Rebooting!${N}"
    reboot
    sleep infinity
  fi
}

# -- NON UPDATER FUNCTIONS --

toggleBootPriority(){
  clear
  mkdir -p /tmp/install_marker
  mount ${intdis_prefix}12 /tmp/install_marker
  if [[ ! -f /tmp/install_marker/.install_complete ]]; then
    umount /tmp/install_marker
    rmdir /tmp/install_marker
    echo -e "${R}ChromeOS update has not completed yet.${N}"
    sleep 3
    exit 1
  fi
  umount /tmp/install_marker
  rmdir /tmp/install_marker
  if (( $(cgpt show -n "$intdis" -i 2 -P) > $(cgpt show -n "$intdis" -i 4 -P) )); then
    currentKern=2
    newKern=4
  else
    currentKern=4
    newKern=2
  fi
  stty echo
  echo -e "Are you sure you want to switch your boot kernel to '${intdis_prefix}${newKern}'?"
  echo -ne "[y/N]: "
  read -r iamverysure
  if [[ "$iamverysure" =~ ^[Yy]$ ]]; then
    echo -e "Continuing... \n"
    sleep 0.3
  else
    sync # for good luck
    echo -e "Exiting..."
    sleep 0.2
    exit 0
  fi

  if [[ -f /etc/chrome_dev.conf ]]; then
    mkdir -p /tmp/opposite

    newRoot=$((newKern + 1))
    mount ${intdis_prefix}${newRoot} /tmp/opposite 2>/dev/null

    mkdir -p /tmp/opposite/etc
    cp -a /etc/chrome_dev.conf /tmp/opposite/etc/chrome_dev.conf

    sync
    umount /tmp/opposite 2>/dev/null
    rmdir /tmp/opposite 2>/dev/null
  fi

  sync
  echo -e "Would you like to powerwash? (Can prevent Modmium from failing to boot the newly switched version)"
  echo -ne "[y/N]: "
  read -r pwr
  if [[ "$pwr" =~ ^[Yy]$ ]]; then
    echo -e "Your device ${R}will${N} powerwash on next boot."
    echo "fast safe keepimg" > /mnt/stateful_partition/factory_install_reset
    sleep 0.3
  else
    echo -e "Your device will ${R}NOT${N} powerwash on next boot."
    sleep 0.3
  fi
  # this is for compatability with other chromeos versions
  echo ""
  echo -e "${Y}Would you like to remove developer packages for compatibility with other ChromeOS versions?${N}"
  echo -ne "[y/N]: "
  read -r devp
  if [[ "$devp" =~ ^[Yy]$ ]]; then
    echo -e "${G}Uninstalling packages...${N}"
    printf 'y\n' | dev_install --uninstall
    mkdir -p ${markdir}
    rm -f ${markdir}/devinstall_complete
  else
    echo -e "${B}Keeping packages installed.${N}"
  fi
  echo -e "Switching active kernel..."
  cgpt add $intdis -i $currentKern -P 1 -S 1 -T 0
  cgpt add $intdis -i $newKern -P 15 -S 0 -T 15
  echo -e "${G}Done! Switched to kernel on ${intdis_prefix}${newKern}${N}"
  sync
  sleep 3
  reboot -f
  exit
}

changeShell(){
  runscript /usr/bin/change-shell.sh
}

changeRepo(){
  runscript /usr/bin/change-repo.sh
}

toggleEnrollment(){
  runscript /usr/bin/toggle-enrollment.sh
}

mgmodboot(){
  runscript /usr/bin/modboot.sh
}

localAcc(){
  runscriptnoroot /usr/bin/localacc.sh
}
modules(){
  runscript /usr/bin/modules.sh
}
features(){
  runscript /usr/bin/features.sh
}

# -- MAIN SCRIPT --

tput civis # :whale:
if [ "$(findmnt -no FSTYPE /)" != "ext4" ]; then
  unconverted_fs=$FLAGS_TRUE
else
  unconverted_fs=$FLAGS_FALSE
fi
menu_reset() {
  menuText="\nModmium Manager\n"
  [[ $unconverted_fs == $FLAGS_TRUE ]] && menuText="\nModmium Manager\n\nNOTICE: ${Y}You are running Modmium on ${R}ext2${Y}, the next time you change your ChromeOS version, you will be upgraded to ${G}ext4${Y}.${N}\n"
  options=("${G}Update Modmium${N}" "${Y}Change ChromeOS Version${N}" "${D}Modules${N}" "${B}Manage Modboot${N}" "${Y}Change Shell${N}" "${R}Change Source Repository${N}" "${Y}Swap Boot Priority${N}" "${Y}Toggle Enrollment${N}" "Add Local Account" "Feature Toggles" "Exit")
  functions=("updateModmium" "installCros" "modules" "mgmodboot" "changeShell" "changeRepo" "toggleBootPriority" "toggleEnrollment" "localAcc" "features" "quit")
  num_options=${#options[@]}
}

menu_reset
clear
full_menu
tput cnorm
selector
