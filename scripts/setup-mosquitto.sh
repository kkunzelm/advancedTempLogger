#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Install a Mosquitto broker on this machine, listening on the LAN (port 1883) with
# password auth, and create the MQTT user "zbbridge" (asks for its password).
# Run in a normal terminal: sudo needs to ask for your password.
# Stop at the first command that fails.
set -e
# Install the broker (mosquitto) and the command line tools mosquitto_sub and
# mosquitto_pub (mosquitto-clients). -y: do not ask for confirmation.
sudo apt install -y mosquitto mosquitto-clients
# Write the settings file /etc/mosquitto/conf.d/lan.conf with three lines:
#   listener 1883            accept connections from the network on port 1883
#   allow_anonymous false    nobody gets in without user name and password
#   password_file ...        where the allowed users are stored
# 'sudo tee' is used because the file belongs to root; tee also shows the lines.
printf 'listener 1883\nallow_anonymous false\npassword_file /etc/mosquitto/passwd\n' | sudo tee /etc/mosquitto/conf.d/lan.conf
# Create the password file with the user 'zbbridge'.
# -c makes a new file (an existing one is replaced). The password is typed here
# twice and is stored only as a hash.
echo "Choose the MQTT password for user zbbridge:"
sudo mosquitto_passwd -c /etc/mosquitto/passwd zbbridge
# The file belongs to root, the group mosquitto may read it ...
sudo chown root:mosquitto /etc/mosquitto/passwd
# ... and nobody else (640 = owner read/write, group read, others nothing).
sudo chmod 640 /etc/mosquitto/passwd
# Start the broker at every boot ...
sudo systemctl enable mosquitto
# ... and restart it now so that the new settings take effect.
sudo systemctl restart mosquitto
# Check 1: prints 'active' if the broker runs.
systemctl is-active mosquitto
# Check 2: list the listening TCP ports and show the line with 1883.
# No line = the broker does not listen (and set -e makes the script end with an error).
ss -ltn | grep 1883
