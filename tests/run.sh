#!/bin/bash
# Usage: run.sh [-b BOARD]... [-c CHIP_PROPS]... [-j JOBS] [TEST]...
#        CHIP_PROPS are extra cfi-flash properties in TOML, for example 'seed = 7, time-max = 2000'
#        run.sh -p PHONE [-s PORT] TEST        real phone, PHONE is a bsp board such as siemens-cx75
set -euo pipefail

tests_dir="$(cd "$(dirname "$0")" && pwd)"
emu_dir="$(cd "${PMB887X_EMU:-$tests_dir/../../pmb887x-emu}" && pwd)"
build_dir="$tests_dir/build"
jobs=1

get_chip_props() {
	case "$1" in
		choice) echo "strict = true, time-min = 1000, time-max = 1000" ;;
		hang) echo "strict = false, hang-operation = 1" ;;
		faults) echo "strict = true, fail-program = 5, fail-erase = 3, bad-block = 0x100000" ;;
		power-cut) echo "strict = true, power-cut-operations = 100" ;;
		worn) echo "strict = true, wear = 4, time-min = 50, time-max = 100" ;;
		blank-check) echo "strict = true, wear = 2" ;;
		weak) echo "strict = true, wear = 2, time-min = 100, time-max = 200" ;;
		otp-program) echo "strict = true, otp-locked = 'off'" ;;
		otp-locked) echo "strict = true, otp-locked = 'on'" ;;
		*) echo "strict = true" ;;
	esac
}

write_board() {
	printf '[board]\nextends = "boards/%s.toml"\n' "$1"
	grep -o '^\[peripheral\.FLASH[0-9]\]' "$tests_dir/boards/$1.toml" | while read -r section; do
		printf '%s\nprops = { %s }\n' "$section" "$2"
	done
}

run_test() (
	name="$1 $2${3:+ ($3)}"
	run_dir="$(mktemp -d)"
	pids=()
	trap 'kill -- "${pids[@]}" 2>/dev/null || true; wait || true; rm -r "$run_dir"' EXIT
	phone="$run_dir/phone" host="$run_dir/host" log="$run_dir/log"
	socat -d0 "PTY,link=$phone,raw,echo=0" "PTY,link=$host,raw,echo=0" &
	pids+=("$!")
	while [[ ! -e $phone || ! -e $host ]]; do
		sleep 0.05
	done
	ln -s "$tests_dir/boards" "$run_dir/boards"
	write_board "$1" "$(get_chip_props "$2")${3:+, $3}" >"$run_dir/board.toml"
	setsid "$emu_dir/build/pmb887x-emu" --headless --sim none --device "$run_dir/board.toml" -W \
		--serial "$(readlink "$phone")" >"$run_dir/emulator" 2>&1 &
	emulator="$!"
	pids+=("-$emulator")
	sleep 0.5
	if kill -0 "$emulator" 2>/dev/null; then
		timeout "${TIMEOUT:-180}" "$emu_dir/bsp/boot.sh" "$build_dir/emulator/$2.bin" --device "$(readlink "$host")" 2>&1 |
			tee "$log" | sed '/# result:/q' >/dev/null || true
	fi
	if grep -qs 'PASS (0 failed)' "$log" && ! grep -q 'strict violation' "$run_dir/emulator"; then
		echo "ok   $name"
		[[ -z ${VERBOSE:-} ]] || cat "$log"
	else
		cat "$run_dir/emulator" "$log" || true
		echo "FAIL $name"
		return 1
	fi
)

if [[ ${1:-} == --one ]]; then
	run_test "$2" "$3" "$4"
	exit
fi

boards=()
chips=()
phone=
port=/dev/ttyUSB0
while getopts "b:c:j:p:s:" option; do
	case "$option" in
		b) boards+=("$OPTARG") ;;
		c) chips+=("$OPTARG") ;;
		j) jobs="$OPTARG" ;;
		p) phone="$OPTARG" ;;
		s) port="$OPTARG" ;;
		*) exit 2 ;;
	esac
done
shift $((OPTIND - 1))
tests=("$@")

if [[ -n $phone ]]; then
	case "$1" in
		otp-* | spaces | blank-check | faults | hang | power-cut | weak | worn | xip-image)
			echo "$1 writes the OTP or the EFA, or needs a chip that only the emulator has" >&2
			exit 2
			;;
	esac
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
		for chip in "${chips[@]:-}"; do
			printf '%s\0%s\0%s\0' "$board" "$test" "$chip"
		done
	done
done | xargs -0 -n 3 -P "$jobs" "$0" --one
