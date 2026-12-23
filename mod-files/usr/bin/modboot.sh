#!/bin/bash
# written by DMD

# -- Pre TUI init --
stty -echo
source /usr/lib/libmosh.sh

# -- FUNCTIONS --

togglef(){
  [[ $updnotapplied -eq 1 ]] && exit 1
  if [[ -f /root/.bootbind ]]; then
    echo -e "Disabling Modboot..."
    mv /root/.bootbind /root/.bootbind.disabled
  else
    echo -e "Enabling Modboot..."
    if [[ -f /root/.bootbind.disabled ]]; then
      mv /root/.bootbind.disabled /root/.bootbind
    else
      echo "forward" > /root/.bootbind 
    fi
  fi 
  sleep 0.8
  sync;sync
  echo -e "Done, returning to menu..."
  sleep 1
}

toggle(){
  employ togglef
  menu_reset
  full_menu
}

chkeyf(){
  echo -e "What keybind would you like to use to start Modboot? [Example: ctrl+alt+t]\nYour current keybind is '$(cat /root/.bootbind)'\n"
  stty echo
  tput cnorm
  echo -ne "Keybind: "
  read -re keybind
  echo "$keybind" > /root/.bootbind
  echo -e "Keybind has been set to '${keybind}'!"
  sleep 1
  sync;sync
  echo -e "Returning to menu..."
  sleep 0.8
}

chkey(){
  employ chkeyf
  menu_reset
  full_menu
}

# -- MAIN SCRIPT --
tput civis # :whale:

menu_reset() {
  if grep -Iq . /sbin/init; then
    menuText="\n-- Modboot Manager [WIP] --\n"
    export updnotapplied=0
  else
    menuText="\n${Y}Notice: Please update Modmium again, with the ${G}Update Modmium${N} button in the Manage Modmium menu (the one right before this). The update adding Modboot has not fully applied yet.${N}\n"
    export updnotapplied=1
  fi
  if [[ -f /root/.bootbind ]]; then
    curbind="$(cat /root/.bootbind)"
    options=("Toggle Modboot [${G}ENABLED${N}]" "Change Keybind [${curbind}]")
    functions=("toggle" "chkey")
  else
    options=("Toggle Modboot [${R}DISABLED${N}]")
    functions=("toggle")
  fi
  options+=("Go back")
  functions+=("quit")
  num_options=${#options[@]}
}

menu_reset
clear
full_menu
tput cnorm
selector
