#!/usr/bin/env bash
# Configure the remotes of a Somfy gateway over MQTT, with signed messages.
#
#   somfy-config.sh show                       list the configured slots
#   somfy-config.sh set <slot> <id> [label]    define a slot, e.g. set 3 bbbbbb Bureaux
#   somfy-config.sh clear <slot>               empty a slot
#   somfy-config.sh apply [file]               apply a file of "<slot> <id> [label]" lines
#                                              (default: tools/remotes.conf)
#   somfy-config.sh keygen                     print a new random CONFIG_KEY
#
# Connection settings and the signing key come from secrets.h (the file used to build
# the firmware), or from the environment, which takes precedence:
#   SOMFY_MQTT_HOST, SOMFY_MQTT_PORT, SOMFY_MQTT_USER, SOMFY_MQTT_PASSWORD, SOMFY_CONFIG_KEY
# SOMFY_SECRETS points to another secrets.h.
#
# Needs mosquitto_pub, mosquitto_sub and openssl.

set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
secrets=${SOMFY_SECRETS:-$here/../examples/CC1101_MultipleRemotes/secrets.h}

die() {
  echo "error: $*" >&2
  exit 1
}

# Value of a #define in secrets.h, quotes removed.
secret() {
  [ -r "$secrets" ] || return 0
  sed -n "s/^#define $1[[:space:]]\{1,\}\"\{0,1\}\([^\"]*\)\"\{0,1\}[[:space:]]*\$/\1/p" "$secrets" | head -n 1
}

host=${SOMFY_MQTT_HOST:-$(secret MQTT_SERVER)}
port=${SOMFY_MQTT_PORT:-$(secret MQTT_PORT)}
user=${SOMFY_MQTT_USER:-$(secret MQTT_USER)}
password=${SOMFY_MQTT_PASSWORD:-$(secret MQTT_PASSWORD)}
key=${SOMFY_CONFIG_KEY:-$(secret CONFIG_KEY)}

mqtt_args=()

setup_connection() {
  command -v mosquitto_pub >/dev/null || die "mosquitto_pub not found (package mosquitto-clients)"
  command -v mosquitto_sub >/dev/null || die "mosquitto_sub not found (package mosquitto-clients)"
  command -v openssl >/dev/null || die "openssl not found"
  [ -n "$host" ] || die "no broker: set MQTT_SERVER in secrets.h or SOMFY_MQTT_HOST"
  mqtt_args=(-h "$host" -p "${port:-1883}")
  if [ -n "$user" ]; then
    mqtt_args+=(-u "$user" -P "$password")
  fi
}

require_key() {
  [ "${#key}" -ge 24 ] || die "no CONFIG_KEY (24 characters minimum): set it in secrets.h or SOMFY_CONFIG_KEY"
}

# Current one-time value, retained by the gateway.
current_nonce() {
  local nonce
  nonce=$(mosquitto_sub "${mqtt_args[@]}" -t Somfy/config/nonce -C 1 -W 5 2>/dev/null || true)
  [ -n "$nonce" ] || die "no nonce received: is the gateway online? (topic Somfy/status)"
  printf '%s' "$nonce"
}

# send_config <slot> <body>
send_config() {
  local slot=$1 body=$2 nonce mac result_file result pid
  nonce=$(current_nonce)
  mac=$(printf '%s\n%s\n%s' "$slot" "$nonce" "$body" |
    openssl dgst -sha256 -mac HMAC -macopt "key:$key" -r | cut -d' ' -f1)

  result_file=$(mktemp)
  mosquitto_sub "${mqtt_args[@]}" -t Somfy/config/result -C 1 -W 5 >"$result_file" 2>/dev/null &
  pid=$!
  sleep 0.5
  mosquitto_pub "${mqtt_args[@]}" -t "Somfy/config/$slot/set" -m "$nonce;$body;$mac"
  wait "$pid" || true
  result=$(cat "$result_file")
  rm -f "$result_file"

  case "$result" in
    ok) echo "slot $slot: ok" ;;
    "") die "slot $slot: no answer from the gateway" ;;
    *) die "slot $slot: $result" ;;
  esac
}

check_slot() {
  [[ "$1" =~ ^[0-9]+$ ]] && [ "$1" -le 15 ] || die "slot must be a number from 0 to 15"
}

check_id() {
  [[ "$1" =~ ^(0x)?[0-9a-fA-F]{1,6}$ ]] || die "id must be 1 to 6 hexadecimal digits"
}

cmd_set() {
  [ $# -ge 2 ] || die "usage: set <slot> <id> [label]"
  local slot=$1 id=$2
  shift 2
  check_slot "$slot"
  check_id "$id"
  local label="$*" body=$id
  [ -z "$label" ] || body="$id,$label"
  send_config "$slot" "$body"
}

cmd_clear() {
  [ $# -eq 1 ] || die "usage: clear <slot>"
  check_slot "$1"
  send_config "$1" ""
}

cmd_apply() {
  local file=${1:-$here/remotes.conf}
  [ -r "$file" ] || die "cannot read $file (copy tools/remotes.conf.example to tools/remotes.conf)"
  local line slot id label
  while IFS= read -r line || [ -n "$line" ]; do
    line=${line%%#*}
    [ -n "${line//[[:space:]]/}" ] || continue
    read -r slot id label <<<"$line"
    cmd_set "$slot" "$id" "$label"
  done <"$file"
}

cmd_show() {
  mosquitto_sub "${mqtt_args[@]}" -t 'Somfy/config/+' -W 3 -v 2>/dev/null |
    grep -v -e '^Somfy/config/nonce ' -e '^Somfy/config/result ' || true
}

command=${1:-}
[ $# -eq 0 ] || shift
case "$command" in
  keygen)
    command -v openssl >/dev/null || die "openssl not found"
    openssl rand -hex 24
    ;;
  show)
    setup_connection
    cmd_show
    ;;
  set | clear | apply)
    setup_connection
    require_key
    "cmd_$command" "$@"
    ;;
  *)
    sed -n '2,17p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
    exit 1
    ;;
esac
