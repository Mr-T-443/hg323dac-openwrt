#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Host-only verification. Requires Bash, GCC with ASan/UBSan, make and Python 3.
set -uo pipefail

usage() {
    cat <<'HELP'
Usage: tools/test_all_host.sh [--fast | --all-cc] [--list]
  Default   Run GCC and any installed Clang, including all fuzz loops.
  --fast    Run GCC only. Keep Python, shell and static checks.
  --all-cc  Require both GCC and Clang.
  --list    Print the selected suites without compiling or running them.
  --help    Show this help.
Lizard and cppcheck run when installed. Missing optional tools are reported.
HELP
}

mode=auto
list=false
for arg in "$@"; do
    case $arg in
        --fast|--all-cc)
            if [[ $mode != auto && $mode != "$arg" ]]; then
                usage >&2
                exit 2
            fi
            mode=$arg ;;
        --list) list=true ;;
        --help|-h) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
done

unset CDPATH
cd "$(dirname "${BASH_SOURCE[0]}")/.." || exit 1
if ! "$list"; then
    tmp=$(mktemp -d "${TMPDIR:-/tmp}/hg323dac-host.XXXXXXXX") || exit 1
    tmp=$(cd "$tmp" && pwd -P) || exit 1
    trap 'rm -rf -- "$tmp"' EXIT
    trap 'exit 129' HUP
    trap 'exit 130' INT
    trap 'exit 143' TERM
    export TMPDIR="$tmp" PYTHONDONTWRITEBYTECODE=1
    export UBSAN_OPTIONS="${UBSAN_OPTIONS:+$UBSAN_OPTIONS:}halt_on_error=1"
fi

passed=0 failed=0 skipped=0
rows=()
suite() {
    local name=$1 start=$SECONDS result
    shift
    if "$list"; then
        printf '%s\n' "$name"
        return
    fi
    printf '\n== %s ==\n' "$name"
    if [[ $1 == skip ]]; then
        printf '%s\n' "$2"
        result=SKIP
        ((skipped+=1))
    elif "$@"; then
        result=PASS
        ((passed+=1))
    else
        result=FAIL
        ((failed+=1))
    fi
    rows+=("$name" "$result" "$((SECONDS - start))s")
}

flags=(-std=c11 -O2 -Wall -Wextra -Werror -Wformat=2
       -Wframe-larger-than=256 "-fsanitize=address,undefined")
build_test() {
    local compiler=$1
    shift
    "$compiler" "${flags[@]}" "$@" -o "$tmp/test" && "$tmp/test"
}

# Both Makefiles hard-code two compilers and shared /tmp paths. Use their
# flags and sources with a private target for each selected compiler.
validator() {
    make -s -C tools -f "$1" -f - CC="$2" host-check <<'MAKE'
FFLAGS ?= -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wformat=2 -Wframe-larger-than=256
.PHONY: host-check
host-check: $(SRCS) $(HDR)
	$(CC) $(CFLAGS) $(SRCS) -o "$$TMPDIR/validator"
	"$$TMPDIR/validator"
	$(CC) $(FFLAGS) -c $(firstword $(SRCS)) -o "$$TMPDIR/freestanding.o"
MAKE
}

src=openwrt-port/package/kernel/rtl8812fe/src
proto=$src/rtl8812fe_proto.c
for cc in gcc clang; do
    if [[ $cc == clang && $mode == --fast ]]; then
        continue
    fi
    if [[ $cc == clang && $mode == auto ]] && ! command -v clang >/dev/null; then
        suite clang skip 'Clang unavailable'
        continue
    fi
    for part in hw proto rx txpage; do
        test_file="tools/test_rtl8812fe_$part.c"
        sources=("$src/rtl8812fe_$part.c")
        if [[ $part == hw || $part == txpage ]]; then
            sources+=("$proto")
        fi
        suite "$cc $test_file" build_test "$cc" "$test_file" "${sources[@]}"
    done
    for test_file in tools/test_rtl8192fe_rates.c tools/test_gn25l95_init.c; do
        suite "$cc $test_file" build_test "$cc" "$test_file"
    done
    for file in Makefile.fxs-test Makefile.dxs-test; do
        suite "$cc $file (test + freestanding)" validator "$file" "$cc"
    done
done

for base in fxs_safety_check dxs_tlv_check; do
    files=("tools/$base.c" "tools/test_$base.c")
    if command -v lizard >/dev/null; then
        suite "lizard $base" lizard -C 10 -w "tools/$base.h" "${files[@]}"
    else
        suite "lizard $base" skip 'Lizard unavailable'
    fi
    if command -v cppcheck >/dev/null; then
        suite "cppcheck $base" cppcheck --std=c11 --error-exitcode=1 \
            --enable=warning,style,performance,portability "${files[@]}"
    else
        suite "cppcheck $base" skip 'cppcheck unavailable'
    fi
done

for file in tools/test_*.py; do
    suite "$file" python3 "$file"
done
suite tools/test_hg323dac_maint.sh bash tools/test_hg323dac_maint.sh
for file in scripts/*.sh; do
    suite "bash -n $file" bash -n "$file"
done

if ! "$list"; then
    printf '\n%-48s %-6s %s\n' SUITE RESULT ELAPSED
    printf '%-48s %-6s %s\n' "${rows[@]}"
    printf '%d passed, %d failed, %d skipped\n' "$passed" "$failed" "$skipped"
    ((failed == 0))
fi
