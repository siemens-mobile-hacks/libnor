#!/bin/bash
# Usage: run.sh [-b BOARD]... [-j JOBS] [TEST]...
#        run.sh -p PHONE [-s PORT] TEST        real phone, PHONE is a bsp board such as siemens-cx75
set -euo pipefail

tests_dir="$(cd "$(dirname "$0")" && pwd)"
emu_dir="$(cd "${PMB887X_EMU:-$tests_dir/../../pmb887x-emu}" && pwd)"
build_dir="$tests_dir/build"
jobs=1

run_test() (
	run_dir="$(mktemp -d)"
	pids=()
	trap 'kill -- "${pids[@]}" 2>/dev/null || true; wait || true; rm -r "$run_dir"' EXIT
	phone="$run_dir/phone" host="$run_dir/host" log="$run_dir/log"
	socat -d0 "PTY,link=$phone,raw,echo=0" "PTY,link=$host,raw,echo=0" &
	pids+=("$!")
	while [[ ! -e $phone || ! -e $host ]]; do
		sleep 0.05
	done
	setsid "$emu_dir/build/pmb887x-emu" --headless --sim none --device "$tests_dir/boards/$1.toml" -W \
		--serial "$(readlink "$phone")" >"$run_dir/emulator" 2>&1 &
	pids+=("-$!")
	timeout "${TIMEOUT:-180}" "$emu_dir/bsp/boot.sh" "$build_dir/emulator/$2.bin" --device "$(readlink "$host")" 2>&1 |
		tee "$log" | sed '/# result:/q' >/dev/null || true
	if grep -q 'PASS (0 failed)' "$log"; then
		echo "ok   $1 $2"
		[[ -z ${VERBOSE:-} ]] || cat "$log"
	else
		cat "$run_dir/emulator" "$log"
		echo "FAIL $1 $2"
		return 1
	fi
)

if [[ ${1:-} == --one ]]; then
	run_test "$2" "$3"
	exit
fi

boards=()
phone=
port=/dev/ttyUSB0
while getopts "b:j:p:s:" option; do
	case "$option" in
		b) boards+=("$OPTARG") ;;
		j) jobs="$OPTARG" ;;
		p) phone="$OPTARG" ;;
		s) port="$OPTARG" ;;
		*) exit 2 ;;
	esac
done
shift $((OPTIND - 1))
tests=("$@")

if [[ -n $phone ]]; then
	if [[ $1 == otp-program ]]; then
		echo "otp-program changes the OTP forever, it runs only in the emulator" >&2
		exit 2
	fi
	cmake -S "$tests_dir" -B "$build_dir/$phone" -DBSP_PATH="$emu_dir/bsp" -DBOARD="$phone" -DBOOT=extram >/dev/null
	cmake --build "$build_dir/$phone" --target "$1" >/dev/null
	exec "$emu_dir/bsp/boot.sh" "$build_dir/$phone/$1.bin" --device "$port"
fi

if [[ ${#boards[@]} -eq 0 ]]; then
	for path in "$tests_dir"/boards/*.toml; do
		boards+=("$(basename "$path" .toml)")
	done
fi
if [[ ${#tests[@]} -eq 0 ]]; then
	mapfile -t tests < <(sed -nE 's/^add_(nor_test|executable)\(([a-z0-9-]+).*/\2/p' "$tests_dir/CMakeLists.txt")
fi

cmake -S "$tests_dir" -B "$build_dir/emulator" -DBSP_PATH="$emu_dir/bsp" -DBOARD=siemens-pmb8876 -DBOOT=extram >/dev/null
cmake --build "$build_dir/emulator" --target "${tests[@]}" >/dev/null

for board in "${boards[@]}"; do
	for test in "${tests[@]}"; do
		printf '%s\0%s\0' "$board" "$test"
	done
done | xargs -0 -n 2 -P "$jobs" "$0" --one
