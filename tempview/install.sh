#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Install tempview as a systemd *user* service (no sudo) and start it.
# 1. MQTT login for mosquitto_sub: ~/.config/mosquitto_sub (asks for the MQTT password once).
# 2. Write tempview.service (with the path of this folder) into ~/.config/systemd/user,
#    enable and start it. Run it again after moving the folder.
# Stop at the first command that fails.
set -e
# The folder of this script as a full path. It is written into the service file
# below, so that systemd knows where tempview.py is.
HERE=$(cd "$(dirname "$0")" && pwd)
# The login file that mosquitto_sub reads by itself.
OPT="$HOME/.config/mosquitto_sub"

# Create the login file only if there is none; an existing one is left alone.
if [ ! -f "$OPT" ]; then
  printf 'MQTT password for user zbbridge (not shown): '
  # stty -echo switches the echo of typed characters off, 'read -r' takes the line
  # as it is, stty echo switches the echo on again.
  stty -echo; read -r PW; stty echo; echo
  # The folder may not exist yet on a fresh system.
  mkdir -p "$HOME/.config"
  # Write three lines: host, user, password. umask 077 inside the brackets makes
  # the new file readable for the owner only (mode 600); the brackets keep that
  # setting from leaking into the rest of the script.
  (umask 077; printf -- '-h localhost\n-u zbbridge\n-P %s\n' "$PW" > "$OPT")
  echo "wrote $OPT (mode 600)"
else
  echo "$OPT exists, left unchanged"
fi

# The folder for services of this user (no sudo needed).
mkdir -p "$HOME/.config/systemd/user"
# Remove an old entry first (it may be a link from an earlier version) ...
rm -f "$HOME/.config/systemd/user/tempview.service"
# ... and write the service file with @HERE@ replaced by the real folder.
sed "s|@HERE@|$HERE|g" "$HERE/tempview.service" > "$HOME/.config/systemd/user/tempview.service"
# Make systemd read the new file.
systemctl --user daemon-reload
# enable = start at every boot, --now = and start it right away.
systemctl --user enable --now tempview
# Give it a moment, then show the first lines of its status as a check.
sleep 3
systemctl --user --no-pager status tempview | head -12
echo
echo "Open http://localhost:8086/  (or http://$(hostname):8086/ from other devices)"
