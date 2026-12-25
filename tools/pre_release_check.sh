#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Single pre-tag / pre-release gate runner for hg323dac-openwrt.
# Auto-detects optional checks so it works before and after W4/W5 merges.
set -uo pipefail

DRY_RUN=0
for arg in "$@"; do
	case "$arg" in
		--dry-run|--list) DRY_RUN=1 ;;
		-h|--help)
			echo "Usage: tools/pre_release_check.sh [--dry-run|--list]"
			exit 0
			;;
		*)
			echo "error: unknown argument: $arg" >&2
			exit 2
			;;
	esac
done

cd "$(dirname "$0")/.." || exit 2

FAILS=0
RESULTS=()

record() {
	RESULTS+=("$1|$2|$3")
}

run_check() {
	local label="$1"
	local present="$2"
	shift 2
	if [ "$present" -eq 0 ]; then
		record "SKIP" "$label" "not installed/present"
		return 0
	fi
	if [ "$DRY_RUN" -eq 1 ]; then
		record "SKIP" "$label" "dry-run: $*"
		return 0
	fi
	if "$@"; then
		record "PASS" "$label" "$*"
	else
		record "FAIL" "$label" "$*"
		FAILS=$((FAILS + 1))
	fi
}

[ -x tools/test_all_host.sh ] && has_host=1 || has_host=0
run_check "test_all_host --fast" "$has_host" ./tools/test_all_host.sh --fast

[ -x tools/test_bench_wifi.sh ] && has_bench=1 || has_bench=0
run_check "test_bench_wifi" "$has_bench" ./tools/test_bench_wifi.sh

[ -x tools/test_voip_qos.sh ] && has_voip=1 || has_voip=0
run_check "test_voip_qos" "$has_voip" ./tools/test_voip_qos.sh

[ -x tools/test_wifi_config.sh ] && has_wcfg=1 || has_wcfg=0
run_check "test_wifi_config" "$has_wcfg" ./tools/test_wifi_config.sh

[ -x tools/check_release_configs.sh ] && has_relcfg=1 || has_relcfg=0
run_check "check_release_configs" "$has_relcfg" ./tools/check_release_configs.sh

[ -f tools/check_docs_links.py ] && has_docs=1 || has_docs=0
run_check "check_docs_links --privacy" "$has_docs" python3 ./tools/check_docs_links.py --privacy

command -v actionlint >/dev/null 2>&1 && has_al=1 || has_al=0
run_check "actionlint" "$has_al" actionlint .github/workflows/build-initramfs.yml .github/workflows/weekly-release.yml

if [ "$DRY_RUN" -eq 1 ]; then
	record "SKIP" "git status clean" "dry-run: test -z \"\$(git status --porcelain)\""
elif [ -z "$(git status --porcelain)" ]; then
	record "PASS" "git status clean" "working tree clean"
else
	record "FAIL" "git status clean" "uncommitted changes present"
	FAILS=$((FAILS + 1))
fi

printf '%-6s %-28s %s\n' "STATUS" "CHECK" "DETAIL"
printf '%-6s %-28s %s\n' "------" "-----" "------"
for row in "${RESULTS[@]}"; do
	IFS='|' read -r st label detail <<<"$row"
	printf '%-6s %-28s %s\n' "$st" "$label" "$detail"
done

exit "$FAILS"
