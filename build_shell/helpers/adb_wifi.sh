#!/usr/bin/env bash
set -euo pipefail

project_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)

fail() {
	printf 'Error: %s\n' "$*" >&2
	exit 1
}

sdk_adb="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}/platform-tools/adb"
if [[ -x "$sdk_adb" ]]; then
	export PATH="$(dirname "$sdk_adb"):$PATH"
fi
command -v adb >/dev/null || fail 'adb not found: install Android SDK platform-tools'

usage() {
	printf 'Usage: adb_wifi.sh pair <ip:port> <code> | connect [ip:port] | run [--address <ip:port>] <script> [args...]\n' >&2
	exit 2
}

connected_wifi_phones() {
	adb devices | awk 'NR > 1 && $2 == "device" && ($1 ~ /:[0-9]+$/ || $1 ~ /_adb-tls-connect/) { print $1 }'
}

mdns_services() {
	"$project_root/build_shell/helpers/adb_mdns.py" "$@"
}

advertised_wifi_services() {
	mdns_services _adb-tls-connect._tcp 3 | sed -E 's/ \([0-9]+\)( [^ ]+)$/\1/' | sort -u
}

ask_address() {
	[[ -t 0 ]] || return 1
	local address
	read -rp 'Wireless debugging address <ip:port> (the main Wireless debugging screen): ' address
	[[ -n "$address" ]] || return 1
	printf '%s\n' "$address"
}

single_line_or_fail() {
	[[ -n "$2" ]] || fail 'Phone not found: enable Wireless debugging, pair it, or pass --address <ip:port>'
	[[ "$2" != *$'\n'* ]] || fail "$1: pass --address <ip:port>"$'\n'"$2"
}

wireless_debugging_addresses() {
	local connected services
	connected="$(connected_wifi_phones)"
	if [[ -n "$connected" ]]; then
		single_line_or_fail 'Several Wi-Fi phones connected' "$connected"
		printf '%s\n' "$connected"
		return 0
	fi
	services="$(advertised_wifi_services)"
	if [[ -z "$services" ]]; then
		ask_address && return 0
	fi
	single_line_or_fail 'Several Wi-Fi phones found' "$(cut -d' ' -f1 <<<"$services" | sort -u)"
	cut -d' ' -f2 <<<"$services"
}

try_connect() {
	[[ "$1" =~ ^[^[:space:]]+:[0-9]+$ || "$1" == *._adb-tls-connect._tcp* ]] || fail "Expected a Wi-Fi address <ip:port>, got $1"
	if [[ "$1" =~ :[0-9]+$ ]]; then
		adb connect "$1" >&2 || true
	fi
	for _ in 1 2 3; do
		if [[ "$(adb -s "$1" get-state 2>/dev/null || true)" == device ]]; then
			export ANDROID_SERIAL="$1"
			return 0
		fi
		sleep 1
	done
	adb disconnect "$1" >/dev/null 2>&1 || true
	return 1
}

advertised_pairing_address() {
	mdns_services _adb-tls-pairing._tcp 1 | awk '{ print $NF; exit }'
}

pair_interactively() {
	[[ -t 0 ]] || return 1
	local address="" code
	printf 'The phone refuses this PC (pairing lost). On the phone: Wireless debugging -> Pair device with pairing code.\n' >&2
	for _ in $(seq 60); do
		address="$(advertised_pairing_address)"
		[[ -n "$address" ]] && break
	done
	[[ -n "$address" ]] || read -rp 'Pairing address <ip:port>: ' address
	read -rp "Pairing code for $address: " code
	adb pair "$address" "$code" >&2
}

connect_any() {
	local address
	while read -r address; do
		try_connect "$address" && return 0
	done <<<"$1"
	return 1
}

connect_phone() {
	local requested="${1:-${ANDROID_SERIAL:-}}" addresses
	adb start-server >&2
	addresses="${requested:-$(wireless_debugging_addresses)}"
	connect_any "$addresses" && return 0
	if pair_interactively; then
		connect_any "${requested:-$(wireless_debugging_addresses)}" && return 0
	fi
	local asked
	while asked="$(ask_address)"; do
		connect_any "$asked" && return 0
		printf 'No phone at %s\n' "$asked" >&2
	done
	fail "Phone unavailable at $(tr '\n' ' ' <<<"$addresses"): check pairing and the Wireless debugging port"
}

case "${1:-connect}" in
pair)
	[ $# -eq 3 ] || usage
	adb pair "$2" "$3"
	;;
connect)
	[ $# -le 2 ] || usage
	connect_phone "${2:-}"
	adb devices -l
	;;
run)
	shift
	requested_address=""
	if [[ "${1:-}" == --address ]]; then
		[[ $# -ge 3 && -n "$2" ]] || usage
		requested_address="$2"
		shift 2
	fi
	[[ $# -ge 1 && -n "$1" ]] || usage
	connect_phone "$requested_address"
	cd "$project_root"
	exec "$@"
	;;
*)
	usage
	;;
esac
