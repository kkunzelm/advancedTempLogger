#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Send one Tasmota command over HTTP and print the JSON reply.
# Usage: TASMOTA_IP=<address of the bridge> scripts/tasmota-cmd.sh "Status 0"   (TASMOTA_PW for WebPassword)
# Note: the Tasmota 16.0.0 zbbrdgpro build has this HTTP API switched off; use MQTT or the web Console.
# The address of the bridge must be given in the variable TASMOTA_IP.
# ${VAR:?text} stops the script with that text if the variable is missing.
IP=${TASMOTA_IP:?set TASMOTA_IP to the address of the bridge}
# Extra curl options for the login; empty if the bridge has no web password.
AUTH=""
# If a web password is given, send it along. The user name is always 'admin'.
[ -n "$TASMOTA_PW" ] && AUTH="--data-urlencode user=admin --data-urlencode password=$TASMOTA_PW"
# The request itself:
#   -sS      no progress meter, but show errors
#   -m 20    give up after 20 seconds
#   -w ...   print the HTTP status code after the reply
#   -G       send the data as part of the address (a GET request)
#   --data-urlencode  encode spaces and special characters of the command
# "$*" = all arguments of this script as one text, e.g. Status 0
# $AUTH is deliberately not quoted: it holds several options.
# shellcheck disable=SC2086
curl -sS -m 20 -w "\n[HTTP %{http_code}]" -G $AUTH --data-urlencode "cmnd=$*" "http://$IP/cm"
# End the output with a line break.
echo
