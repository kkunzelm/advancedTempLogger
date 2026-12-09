#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Install the export/upload as a systemd *user* timer (every 5 min, no sudo).
# Needs ~/.config/tempview/upload-dest (one line: user@host) and the SFTP key
# ~/.ssh/tempview_upload_ed25519 (see HOWTO.md). Run it again after moving the folder.
# Stop at the first command that fails.
set -e
# The folder of this script as a full path (written into the service file below).
HERE=$(cd "$(dirname "$0")" && pwd)
# The file with the upload destination. It is made by hand (see HOWTO.md).
DEST="$HOME/.config/tempview/upload-dest"
# -s = the file exists and is not empty. Without a destination the upload
# cannot work, so stop here with a hint.
[ -s "$DEST" ] || { echo "missing $DEST (one line: user@host)"; exit 1; }
# The folder for services and timers of this user (no sudo needed).
mkdir -p "$HOME/.config/systemd/user"
# Two files: the service (what to run) and the timer (when to run it).
# For each: remove an old entry, then write it with @HERE@ replaced by the real folder.
for u in tempview-export.service tempview-export.timer; do
  rm -f "$HOME/.config/systemd/user/$u"
  sed "s|@HERE@|$HERE|g" "$HERE/$u" > "$HOME/.config/systemd/user/$u"
done
# Make systemd read the new files.
systemctl --user daemon-reload
# Switch the timer on: at every boot, and from now.
systemctl --user enable --now tempview-export.timer
# Run the export once right now, so that a mistake shows at once
# (set -e ends the script here if the export fails).
systemctl --user start tempview-export.service
# Show the last lines of the run ...
systemctl --user --no-pager status tempview-export.service | tail -4
# ... and when the timer fires next.
systemctl --user list-timers tempview-export.timer --no-pager
