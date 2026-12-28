#!/bin/bash
# Proves that code or data of libnor outside RAM breaks the build. Needs the build of run.sh, runs no emulator.
set -euo pipefail

tests_dir="$(cd "$(dirname "$0")" && pwd)"
build_dir="$tests_dir/build/emulator"
work_dir="$(mktemp -d)"
trap 'rm -r "$work_dir"' EXIT

fail() {
	echo "FAIL $1"
	exit 1
}

# Without inlining every function without __nor_xip leaves its code in .text.
for source in "$tests_dir"/../src/nor*.c; do
	object="$work_dir/$(basename "$source").o"
	arm-none-eabi-gcc -std=c11 -O0 -fno-jump-tables -mcpu=arm926ej-s -DNOR_CONFIG_FILE='"nor-config.h"' -I"$tests_dir/harness" \
		-c "$source" -o "$object"
	unmarked="$(arm-none-eabi-size -A "$object" | awk '/^\.(text|rodata|data|bss)/ && $2 > 0 { print $1, $2 }')"
	[[ -z $unmarked ]] || fail "$(basename "$source") has no __nor_xip somewhere: $unmarked"
	echo "ok   marks in $(basename "$source")"
done

link_image() {
	local command
	command="$(sed "s|-T [^ ]*|-T $1|; s|-o xip-image.elf|-o $work_dir/image.elf|" \
		"$build_dir/CMakeFiles/xip-image.dir/link.txt")"
	(cd "$build_dir" && bash -c "$command") >"$work_dir/log" 2>&1
}

link_image "$tests_dir/xip-image.ld" || fail "the correct script does not link: $(cat "$work_dir/log")"
echo "ok   correct script links"

expect_broken() {
	! cmp -s "$tests_dir/xip-image.ld" "$work_dir/broken.ld" || fail "$1 is not in the script"
	! link_image "$work_dir/broken.ld" || fail "$1 outside RAM links"
	grep -qE 'prohibited cross reference|orphan section|without __nor_xip' "$work_dir/log" ||
		fail "$1: unexpected error: $(cat "$work_dir/log")"
	echo "ok   $1 outside RAM does not link"
}

for pattern in ramtext stopwatch.c.obj cpu.c.obj libgcc.a memset; do
	sed "/^\t\t.*$pattern/d" "$tests_dir/xip-image.ld" >"$work_dir/broken.ld"
	expect_broken "$pattern"
done

exclude="EXCLUDE_FILE(*port.c.obj)"
sed "s|\*(.ramtext .ramtext.\*)|*($exclude .ramtext $exclude .ramtext.*)|; s|^\t\t\*(.text .text.\*)\$|&\n\t\t*port.c.obj(.ramtext .ramtext.*)|" \
	"$tests_dir/xip-image.ld" >"$work_dir/broken.ld"
expect_broken "nor_impl_*"
