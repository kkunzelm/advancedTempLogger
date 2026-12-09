#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Send one Tasmota command over HTTP and print the JSON reply.
# Usage: TASMOTA_IP=<address of the bridge> scripts/tasmota-cmd.sh "Status 0"   (TASMOTA_PW for WebPassword)
# Note: the Tasmota 16.0.0 zbbrdgpro build has this HTTP API switched off; use MQTT or the web Console.
IP=${TASMOTA_IP:?set TASMOTA_IP to the address of the bridge}
AUTH=""
[ -n "$TASMOTA_PW" ] && AUTH="--data-urlencode user=admin --data-urlencode password=$TASMOTA_PW"
# shellcheck disable=SC2086
curl -sS -m 20 -w "\n[HTTP %{http_code}]" -G $AUTH --data-urlencode "cmnd=$*" "http://$IP/cm"
echo
