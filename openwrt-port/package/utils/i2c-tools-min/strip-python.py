#!/usr/bin/env python3
"""Strip Python/smbus build deps from OpenWrt feeds/packages/utils/i2c-tools/Makefile.

Keeps upstream PKG_VERSION, PKG_SOURCE, PKG_SOURCE_URL, PKG_HASH, libi2c, and
i2c-tools (i2cdetect/i2cget/i2cset/i2cdump) intact while removing python3-smbus
and python-setuptools/host so CI does not build Python 3, BlueZ, GLib2, D-Bus,
or OpenSSL solely for i2c-tools.
"""
import pathlib
import re
import sys

if len(sys.argv) != 2:
    raise SystemExit("usage: strip-python.py <path-to-i2c-tools-Makefile>")

mk = pathlib.Path(sys.argv[1])
if not mk.is_file():
    raise SystemExit(f"missing Makefile: {mk}")

src = mk.read_text()
orig = src
# Keep the rest of a MAKE_FLAGS line (including any continuation).
src = re.sub(r"""\bEXTRA\s*=\s*["']?py-smbus["']?""", 'EXTRA=""', src)
# Treat continued build dependencies as a single assignment.
src = re.sub(r"^PKG_BUILD_DEPENDS(?:[^\\\n]|\\\n)*",
             lambda m: m[0].replace("\\\n", " "), src, flags=re.M)

# 1. Remove python-setuptools/host (or any python* token) from PKG_BUILD_DEPENDS.
out_lines = []
skip_block = False
for line in src.splitlines(keepends=True):
    stripped = line.strip()
    if skip_block:
        if stripped.startswith("define "):
            raise SystemExit(f"unterminated python3-smbus definition in {mk}")
        if stripped == "endef":
            skip_block = False
        continue
    if re.match(r'^define\s+(?:Package|Py3Package)/python3-smbus\b', stripped):
        skip_block = True
        continue
    if re.match(r'^\$\(eval \$\(call (?:BuildPackage|Py3Package),python3-smbus\)\)$', stripped):
        continue
    if stripped.startswith("PKG_BUILD_DEPENDS"):
        cleaned = re.sub(r'(?<![\w-])python[^\s\\]*', '', line)
        if re.match(r'^PKG_BUILD_DEPENDS\s*[:+]?=\s*$', cleaned.strip()):
            continue
        out_lines.append(cleaned)
        continue
    if "py-smbus" in line or "Py3Build" in line or "python3-smbus" in line or "PYTHON3_" in line:
        continue
    if "python3" in line.lower() and not stripped.startswith("#"):
        continue
    if re.match(r'^\s*EXTRA:=', line):
        continue
    out_lines.append(line)

if skip_block:
    raise SystemExit(f"unterminated python3-smbus definition in {mk}")

res = "".join(out_lines)
if "BUILD_DYNAMIC_LIB" not in res:
    res = res.replace(
        "include $(INCLUDE_DIR)/package.mk\n",
        "include $(INCLUDE_DIR)/package.mk\n\nMAKE_FLAGS += EXTRA=\"\" BUILD_DYNAMIC_LIB=1 BUILD_STATIC_LIB=0\n",
        1,
    )

active = "\n".join(line.partition("#")[0] for line in res.splitlines())
if "BUILD_DYNAMIC_LIB" not in active or "include $(INCLUDE_DIR)/package.mk" not in active:
    raise SystemExit(f"unexpected i2c-tools Makefile layout in {mk}")
if re.search(r"python|py-smbus|Py3Build|Py3Package", active, re.I):
    raise SystemExit(f"unhandled Python dependency in {mk}")

if res != orig:
    mk.write_text(res)
print(f"strip-python.py: updated {mk} ({len(orig)} -> {len(res)} B)")
