#!/bin/sh
# Offline checks only. Never execute target scripts or write bytecode into the tree.
set -eu
export LC_ALL=C
cd "$(CDPATH='' cd "$(dirname "$0")/.." && pwd)"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/hg323dac-check.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
export PYTHONPYCACHEPREFIX="$tmp/pycache"

check_shell() {
    "$1" -n "./$2"
    case "$2" in
        # OpenWrt supplies /lib/functions.sh on the target.
        */uci-defaults/99-hg323dac) shellcheck -s "$1" -e SC1091 "./$2" ;;
        # GNU cp -r and literal Make expressions in the host installer.
        scripts/apply-port.sh) shellcheck -s "$1" -e SC2336,SC2016 "./$2" ;;
        *) shellcheck -s "$1" "./$2" ;;
    esac
}

git ls-files --cached --others --exclude-standard > "$tmp/files"
shell_count=0
set --
while IFS= read -r file; do
    [ -d "./$file" ] && continue  # Nested checkouts such as openwrt/
    case "$file" in
        *.py) set -- "$@" "./$file"; continue ;;
    esac
    first=$(head -n 1 "./$file")
    case "$first" in
        '#!'*bash*) lang="bash" ;;
        '#!'*sh*) lang="sh" ;;
        '#!'*python*) set -- "$@" "./$file"; continue ;;
        *) case "$file" in
            *.sh) lang="sh" ;;
            *.bash) lang="bash" ;;
            *) continue ;;
        esac ;;
    esac
    check_shell "$lang" "$file"
    shell_count=$((shell_count + 1))
done < "$tmp/files"
echo "PASS: syntax and ShellCheck ($shell_count shell scripts)"
python3 -m py_compile "$@"
echo "PASS: py_compile ($# Python scripts)"

if command -v actionlint >/dev/null 2>&1; then
    actionlint .github/workflows/*.yml
    echo "PASS: actionlint"
else
    echo "SKIP: actionlint not installed"
fi

# Only print filenames. The privacy checker's negative fixtures contain dummy secrets.
if git grep --untracked -IlE -e '/home/[[:alnum:]_.-]+/|-----BEGIN (RSA |OPENSSH |EC |DSA )?PRIVATE KEY-----|ghp_[[:alnum:]]{20,}|github_pat_[[:alnum:]_]{20,}' \
    -- . ':!tools/test_check_docs_links.py'; then
    echo "FAIL: possible private data in files above" >&2
    exit 1
else
    [ "$?" -eq 1 ] || exit 1
fi
python3 tools/check_docs_links.py --privacy
python3 tools/pon_safety_audit.py
sh tools/check_release_configs.sh --self-test
