# CI Build Speed, Caching Architecture & Self-Hosted Runner Guide

Reference notes for OpenWrt (`realtek/rtl960x`, pinned snapshot `b4e9ce138397`) GitHub Actions builds defined in [`.github/workflows/build-initramfs.yml`](../.github/workflows/build-initramfs.yml) and [`.github/workflows/weekly-release.yml`](../.github/workflows/weekly-release.yml).

## 1. Measured CI Baseline — Run `51678399506`

Observed on `workflow_dispatch` (`feat/p6-wifi-8192fr`, `ubuntu-latest` 4 vCPUs, `CONFIG_FILE=hg323dac-wifi24-test.config`, `2026-12-24T22:28:17Z`–`22:45:28Z`):

- **Total wall-clock time:** `17m11s` (`build` job `16m47s`).
- **Compile step (`make -C openwrt -j4`):** `841s` (**`14m01s`**).
- **Parallel settings kept intact:** `BUILD_THREADS=$(nproc)` (`4`), `XZ_DEFAULTS='-T0'`, `ZSTD_NBTHREADS='0'`.
- **Cache status:** All four layers restored warmly — `dl` HIT, `feeds` HIT, `tc` HIT, and `ccache` restore-key HIT (exact per-run key saves at the end).

| Step / Phase | Measured Duration | Notes |
|---|---:|---|
| Runner setup, apt deps & shallow OpenWrt fetch | `~41s` | `Set up job` through `Fetch pinned OpenWrt source` |
| Restore `dl` (`hg323-dl-v2-*`) | `8s` | HIT (`1.5G` uncompressed / `~678 MiB` compressed) |
| Restore `feeds` (`hg323-feeds-v2-*`) | `3s` | HIT (`openwrt/feeds/packages` `100M` uncompressed / `~55 MiB` compressed) |
| Restore `tc` (`hg323-tc-v1-*`) | `39s` | HIT (`~1.29 GiB` compressed; `staging_dir/host` `1.2G`, `toolchain-*` `312M`) |
| Restore `ccache` (`hg323-ccache-v1-*`) | `6s` | Restore-key HIT (`~325 MiB` restored -> `~348 MiB` saved, `446M` uncompressed) |
| `scripts/apply-port.sh` + `defconfig` | `46s` | Includes `tools`/`toolchain` mtime alignment + feed install |
| `make download -j4` | `9s` | Delta fetch only (cached tarballs skipped) |
| `make -j4` (`target/compile`) | `~2m44s` | Skipped `tools/` and `toolchain/` completely |
| `make -j4` (`package/compile`) | `~10m42s` | Largest share of compile time (`20,914` ccache misses + unpacking/linking) |
| `package/install` + `target/install` | `~33s` | Rootfs & image assembly |
| Artifact upload, ccache save & cache prune | `~9s` | Active repo cache total after prune: `~2.97 GiB` (`6` caches) |

### `ccache` Telemetry (Run `51678399506`)

Settings: `CCACHE_MAXSIZE=5G`, `CCACHE_COMPRESS=1`, `CCACHE_COMPRESSLEVEL=1`, `CCACHE_DIRECT=true`, `CCACHE_NOHASHDIR=true`, `CCACHE_SLOPPINESS=time_macros,file_macro,include_file_mtime,include_file_ctime`.

| Metric | Value |
|---|---|
| Cacheable calls | `116,662 / 142,261` (`82.01%`) |
| **Hits** | **`95,748 / 116,662` (`82.07%`)** |
| Direct / Preprocessed hits | `91,351` (`95.41%`) / `4,397` (`4.59%`) |
| Misses | `20,914 / 116,662` (`17.93%`) |
| Uncacheable calls | `25,599 / 142,261` (`17.99%`) |
| Storage used | `0.5 / 5.0 GB` (`9.24%`, `446M` on disk) |

## 2. Shared Download Cache Key (`hg323-dl-v3-<commit>`)

Previously, `build-initramfs.yml` keyed `openwrt/dl` on `hg323-dl-v2-${OPENWRT_COMMIT}-${hashFiles('openwrt-port/config/hg323dac-gui-router.config')}`, and `weekly-release.yml` hashed `matrix.config_file`. That caused two problems:

1. Editing any flag in [`hg323dac-gui-router.config`](../openwrt-port/config/hg323dac-gui-router.config) forced a `1.5G` download cache miss and re-upload even when source tarballs barely changed.
2. Switching `config_file` (for example to a Wi-Fi test config or release edition) could not share one exact key across both workflows.

Both workflows now key `openwrt/dl` on **`hg323-dl-v3-${{ env.OPENWRT_COMMIT }}`** with `restore-keys` falling back to `hg323-dl-v2-${{ env.OPENWRT_COMMIT }}-`, `hg323-dl-v1-${{ env.OPENWRT_COMMIT }}-`, `hg323-dl-v2-`, and `hg323-dl-v1-`.

- **First run after change:** Restores warmly via the `v2` fallback, runs a short `make download`, and saves once under `hg323-dl-v3-<commit>`.
- **Subsequent runs on any config:** Exact `v3` HIT (`cache-hit=true`); `Save OpenWrt downloads cache` is skipped. Any tarball added solely by an alternate config is fetched as a small delta by `make download`.
- **Quota cleanup:** Prune loops cover `hg323-dl-v3-`, `hg323-dl-v2-`, and `hg323-dl-v1-`. After `v3` is confirmed populated on `main`, stale `v1`/`v2` archives (`~1.3 GiB` across `hg323-dl-v1-*`, `hg323-dl-v2-*`, and `hg323-feeds-v1-*`) can be deleted manually via `gh cache delete` if desired.

## 3. Keeping `build_dir/host` & `build_dir/hostpkg` in `hg323-tc-v1`

`hg323-tc-v1-${{ env.OPENWRT_COMMIT }}` caches `openwrt/staging_dir/host`, `openwrt/staging_dir/hostpkg`, `openwrt/staging_dir/toolchain-*`, `openwrt/build_dir/host`, and `openwrt/build_dir/hostpkg`.

**Decision: keep both `build_dir/host` and `build_dir/hostpkg` for now.**

- In OpenWrt, [`scripts/apply-port.sh`](../scripts/apply-port.sh) aligns `tools/` and `toolchain/` mtimes to `2020-01-01` when `staging_dir/host/stamp` and `staging_dir/toolchain-*/stamp/.*` exist, allowing top-level `tools/compile` and `toolchain/compile` to short-circuit (confirmed in run `51678399506`, which went straight to `target/compile`).
- However, individual host-tool and `hostpkg` build stamps (`.prepared*`, `.configured*`, `.built`) live inside `build_dir/host/*` and `build_dir/hostpkg/*`. If a config change or package Makefile dependency triggers a host-package stamp check, missing those directories can cause unexpected host rebuilds and add `10+` minutes of compile time.
- Without running a full OpenWrt CI matrix to prove zero stamp regressions, dropping them is not clearly safe. The whole `hg323-tc-v1` archive currently restores in `39s` (`~1.29 GiB` compressed), so the upside is modest compared to the rebuild risk.
- `build-initramfs.yml` now includes `openwrt/staging_dir/hostpkg`, `openwrt/build_dir/host`, and `openwrt/build_dir/hostpkg` in its read-only `du -sh` log line so future runs report their exact sizes before considering an `hg323-tc-v2` split.

## 4. Why `build_dir/target-*` Stays Uncached

GitHub Actions enforces a **10 GB per-repository cache limit**. In OpenWrt:

- Active caches already occupy about `~3.0 GiB` (even before counting per-edition `ccache` archives for `weekly-release.yml`).
- `openwrt/build_dir/target-mips_24kc_musl/` contains unpacked kernel, module, and userspace build trees plus staging stamps and typically spans **several gigabytes** (often `5–15+ GB` uncompressed depending on packages and debug symbols).
- Even compressed, caching `build_dir/target-*` per config would quickly blow past the `10 GB` cap, cause cache eviction churn of `dl`/`feeds`/`tc`/`ccache`, and likely spend minutes downloading/uploading archives on every run (often slower than `ccache` + `make -j4`).
- Keeping `dl`, `feeds`, `tc`, and `ccache` (`0.5 / 5.0 GB` used) cached gives `82%+` compile reuse while staying comfortably under the quota.

## 5. Why `KERNEL_DEBUG_INFO=n` Helps

Disabling kernel DWARF debug info reduces compile time, disk I/O, and artifact/cache growth:

- **Faster compile & link:** Skipping DWARF generation and `.debug_info` section emission saves CPU and RAM during `vmlinux` and `.ko` builds (most noticeable on 4-core hosted runners) and shrinks `ccache` objects and `build_dir/target-*` footprint.
- **Release status:** [`hg323dac-wired-router.config`](../openwrt-port/config/hg323dac-wired-router.config) and [`hg323dac-minimal-onu.config`](../openwrt-port/config/hg323dac-minimal-onu.config) already disable `CONFIG_KERNEL_DEBUG_INFO`, `CONFIG_KERNEL_DEBUG_INFO_REDUCED`, and `CONFIG_KERNEL_DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT` (and `weekly-release.yml` enforces `# CONFIG_KERNEL_DEBUG_INFO is not set`).
- **Bench configs:** [`hg323dac-gui-router.config`](../openwrt-port/config/hg323dac-gui-router.config), `hg323dac-router-base.config`, and `hg323dac-initramfs.config` inherit OpenWrt's default unless explicitly overridden. Leave DWARF off on routine CI/release builds; enable it only temporarily when symbolizing a kernel oops with `addr2line`/`gdb`.

## 6. Self-Hosted Runner for `1–3 min` Incremental Builds

Hosted `ubuntu-latest` runners start clean every run (`4` vCPUs, no persistent `build_dir/target-*`, network cache restore/save overhead), which is why warm CI compiles still take `~14 min` (dominated by `package/compile` unpacking, configure scripts, and `20,914` misses).

A persistent Linux x86_64 self-hosted runner keeps `openwrt/` (`dl`, `feeds`, `staging_dir`, `build_dir`, and `.ccache`) on local NVMe/SSD so `make -j$(nproc)` only rebuilds changed packages or kernel files — typically **`1–3 min`** for incremental driver, DTS, or userspace edits (and usually faster on `8–16+` cores).

### Practical Setup Outline

1. **Dedicated unprivileged runner host:** Install the OpenWrt build prerequisites listed in [`INSTALLATION.md`](INSTALLATION.md) (same package set as `build-initramfs.yml`) on a dedicated Linux machine or VM with at least `40–60 GB` free SSD space.
2. **Register with GitHub Actions:** Add the runner to the repository using a custom label such as `self-hosted,linux,x64,openwrt-fast` (keep private repos only for untrusted PR safety — never expose a persistent self-hosted runner to unreviewed fork PRs).
3. **Persistent worktree outside ephemeral checkout:** Store the OpenWrt tree in a fixed path (for example `~/openwrt-hg323dac-ci/`) rather than wiping it between runs:
   - Reuse `dl/`, `feeds/`, `staging_dir/`, `build_dir/`, and `.ccache/` directly on local disk.
   - Skip `actions/cache/restore` and `actions/cache/save` on self-hosted jobs (local disk is already warm).
   - Run `scripts/apply-port.sh ~/openwrt-hg323dac-ci "${CONFIG_FILE}"` and `make -C ~/openwrt-hg323dac-ci -j"$(nproc)"` (avoid `make clean` or `dirclean` on routine incremental runs; run `make target/linux/clean` only after kernel config/patch churn).
4. **Keep `ubuntu-latest` as the clean reference:** Continue running clean hosted CI builds and `weekly-release.yml` on `ubuntu-latest` for reproducible release artifacts and cache verification.
