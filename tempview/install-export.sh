#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Install the export/upload as a systemd *user* timer (every 5 min, no sudo).
# Needs ~/.config/tempview/upload-dest (one line: user@host) and the SFTP key
# ~/.ssh/tempview_upload_ed25519 (see HOWTO.md). Run it again after moving the folder.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
DEST="$HOME/.config/tempview/upload-dest"
[ -s "$DEST" ] || { echo "missing $DEST (one line: user@host)"; exit 1; }
mkdir -p "$HOME/.config/systemd/user"
for u in tempview-export.service tempview-export.timer; do
  rm -f "$HOME/.config/systemd/user/$u"
  sed "s|@HERE@|$HERE|g" "$HERE/$u" > "$HOME/.config/systemd/user/$u"
done
systemctl --user daemon-reload
systemctl --user enable --now tempview-export.timer
systemctl --user start tempview-export.service
systemctl --user --no-pager status tempview-export.service | tail -4
systemctl --user list-timers tempview-export.timer --no-pager
