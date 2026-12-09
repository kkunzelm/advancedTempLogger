#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Install tempview as a systemd *user* service (no sudo) and start it.
# 1. MQTT login for mosquitto_sub: ~/.config/mosquitto_sub (asks for the MQTT password once).
# 2. Write tempview.service (with the path of this folder) into ~/.config/systemd/user,
#    enable and start it. Run it again after moving the folder.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OPT="$HOME/.config/mosquitto_sub"

if [ ! -f "$OPT" ]; then
  printf 'MQTT password for user zbbridge (not shown): '
  stty -echo; read -r PW; stty echo; echo
  mkdir -p "$HOME/.config"
  (umask 077; printf -- '-h localhost\n-u zbbridge\n-P %s\n' "$PW" > "$OPT")
  echo "wrote $OPT (mode 600)"
else
  echo "$OPT exists, left unchanged"
fi

mkdir -p "$HOME/.config/systemd/user"
rm -f "$HOME/.config/systemd/user/tempview.service"
sed "s|@HERE@|$HERE|g" "$HERE/tempview.service" > "$HOME/.config/systemd/user/tempview.service"
systemctl --user daemon-reload
systemctl --user enable --now tempview
sleep 3
systemctl --user --no-pager status tempview | head -12
echo
echo "Open http://localhost:8086/  (or http://$(hostname):8086/ from other devices)"
