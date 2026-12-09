#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Install a Mosquitto broker on this machine, listening on the LAN (port 1883) with
# password auth, and create the MQTT user "zbbridge" (asks for its password).
# Run in a normal terminal: sudo needs to ask for your password.
set -e
sudo apt install -y mosquitto mosquitto-clients
printf 'listener 1883\nallow_anonymous false\npassword_file /etc/mosquitto/passwd\n' | sudo tee /etc/mosquitto/conf.d/lan.conf
echo "Choose the MQTT password for user zbbridge:"
sudo mosquitto_passwd -c /etc/mosquitto/passwd zbbridge
sudo chown root:mosquitto /etc/mosquitto/passwd
sudo chmod 640 /etc/mosquitto/passwd
sudo systemctl enable mosquitto
sudo systemctl restart mosquitto
systemctl is-active mosquitto
ss -ltn | grep 1883
