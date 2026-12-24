# C-Only `i2c-tools` Override

`strip-python.py` removes `python-setuptools/host` and `python3-smbus` from
`feeds/packages/utils/i2c-tools/Makefile` immediately after `feeds install`,
preserving upstream `PKG_VERSION`/`PKG_SOURCE`/`PKG_HASH`, `libi2c`, and the C
CLI tools (`i2cdetect`, `i2cget`, `i2cset`, `i2cdump`) without triggering
Python 3, BlueZ, GLib2, D-Bus, or OpenSSL builds.
