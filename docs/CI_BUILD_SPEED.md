# CI Build Speed, Caching Architecture & Self-Hosted Runner Guide

Reference notes for OpenWrt (`realtek/rtl960x`, pinned snapshot `b4e9ce138397`) GitHub Actions builds defined in [`.github/workflows/build-initramfs.yml`](../.github/workflows/build-initramfs.yml) and [`.github/workflows/weekly-release.yml`](../.github/workflows/weekly-release.yml).

## 1. Measured CI baseline

### [Run `51698687333`](https://github.com/Mr-T-443/hg323dac-openwrt/actions/runs/51698687333) — `15m42s`

On 2026-12-25, `main` at `b905f6c` built `hg323dac-wifi5-test.config` with four threads. The run lasted **15m42s** (01:03:55–01:19:37 UTC). The build job started 37s into the run and took **15m05s**, including **758s (12m38s)** for `make -j4`. The earlier run below used a different config, so the difference cannot be attributed to a cache change alone.

The Actions step timestamps give **50s** for the four restores. Archive sizes come from the transfer logs. The last column shows post-build `du -sh` readings.

| Cache | Restore time | Restored bytes | Saved bytes | Disk usage under `openwrt/` |
|---|---:|---:|---:|---|
| `hg323-dl-v3` | 9s | 1,407,889,782 | skipped | `dl` 1.5G |
| `hg323-feeds-v2` | 2s | 57,210,599 | skipped | `feeds/packages` 100M (LuCI unreported) |
| `hg323-tc-v1` | 36s | 1,388,960,608 | skipped | `staging_dir/host` 1.2G, `hostpkg` 83M, `toolchain-*` 312M, `build_dir/host` 3.8G, `build_dir/hostpkg` 698M |
| `hg323-ccache-v1` | 3s | 414,620,217 | 414,607,656 | `.ccache` 500M |

Downloads, feeds and toolchain matched their exact keys. Despite `ccache hit=false`, the restore prefix matched `51696539337-1`. The workflow saved a new archive under the `51698687333-1` suffix in 4s. After pruning, GitHub reported 10 caches totaling 6,281,355,132 bytes.

| Other steps | Duration |
|---|---:|
| Checkout / install dependencies / fetch source | 1s / 19s / 3s |
| Apply port and generate config / download sources | 56s / 6s |
| Build firmware | 758s |
| Report cache stats / verify image / upload artifacts | 2s / 0s / 1s |
| Prune caches / post-checkout cleanup | 2s / 1s |

Within the build, consecutive `make[2]` log markers put `target/compile` at about 48s, `package/compile` at 669s and the two install phases at 37s combined. Package compilation dominated the build.

**Reported `ccache -s` counters** may include earlier runs because CI restores the directory without zeroing the counters.

| Metric | Count | Share |
|---|---:|---:|
| Cacheable calls | 158,250 / 193,963 | 81.59% |
| Hits | 135,736 / 158,250 | 85.77% |
| Direct hits | 132,651 / 135,736 | 97.73% |
| Preprocessed hits | 3,085 / 135,736 | 2.27% |
| Misses | 22,514 / 158,250 | 14.23% |
| Uncacheable calls | 35,713 / 193,963 | 18.41% |
| Local storage | 0.5 / 5.0 GB | 10.36% |

### Earlier run `51678399506`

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

### Recent CI run durations (`Build OpenWrt (HG323DAC v4.1)`)

| Run | Commit | Wall-clock (UTC) | Duration | Status | Notes |
|---|---|---|---|---|---|
| [`51744510973`](https://github.com/Mr-T-443/hg323dac-openwrt/actions/runs/51744510973) | `f11e0a2` | 2026-12-25 07:05:30–07:23:04 | `17m34s` | `success` | `rtl8812fe` `load_cal_once()` refactor |
| [`51748868730`](https://github.com/Mr-T-443/hg323dac-openwrt/actions/runs/51748868730) | `1c1ad13` | 2026-12-25 07:38:38–07:52:44 | `14m06s` | `success` | `8812fe` 4-seg TXBD + primary RX ch; `8192fe` default join ACK |
| [`51759454801`](https://github.com/Mr-T-443/hg323dac-openwrt/actions/runs/51759454801) | `7508a3b` | 2026-12-25 09:00:46–09:13:36 | `12m50s` | `success` | Round P6 merge (`VHT80` validation build) |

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

**Keep both `build_dir/host` and `build_dir/hostpkg` in `hg323-tc-v1`.** In run `51698687333`, [`scripts/apply-port.sh`](../scripts/apply-port.sh) detected the cached tools and aligned source mtimes. The log went straight to `target/compile` without a top-level tools or toolchain rebuild.

The host build trees occupied 3.8G and 698M on disk, compared with 1.2G and 83M for the staged host trees. The log gives only a combined compressed size. Even eliminating the entire restore would save at most 36s on this run. Dropping the build trees would also discard per-package stamps such as `.prepared*`, `.configured*` and `.built`, risking host rebuilds that could erase the savings.

Before changing either workflow, compare warm runs with and without the build trees using an isolated cache key, the same commit and the same configs. Check for repeated host builds and compare total restore plus build time across editions.

### `CI-01` `build_dir/host*` Sizing Experiment Plan

Do not alter the production `hg323-tc-v1-${{ env.OPENWRT_COMMIT }}` cache key or drop `build_dir/host*` until a controlled A/B run measures both restore savings and host rebuild cost.

1. **Exact sizing step (non-destructive `CI-01` telemetry in `build-initramfs.yml`):**
   ```bash
   echo "=== CI-01 sizing telemetry ==="
   du -sh \
     openwrt/build_dir/host* \
     openwrt/build_dir/toolchain* \
     openwrt/build_dir/target* \
     openwrt/staging_dir/* \
     openwrt/dl \
     openwrt/feeds/packages \
     openwrt/feeds/luci \
     openwrt/.ccache 2>/dev/null || true
   ```
   Wrapped with `2>/dev/null || true` so missing paths never fail a build.

   **Dead-step audit (`>20s` threshold):** No obvious dead step wastes `>20s` in `build-initramfs.yml`. Apart from `make -j4` (`758s`) and `apply-port.sh` + `defconfig` (`56s`), the only step above `20s` is `hg323-tc-v1` restore (`36s`), which is already the subject of this `CI-01` experiment (`Install OpenWrt build dependencies` took `19s`).
   Optional deeper breakdown on an experiment branch (read-only):
   ```bash
   du -sh openwrt/build_dir/host openwrt/build_dir/hostpkg \
     openwrt/staging_dir/host openwrt/staging_dir/hostpkg \
     openwrt/staging_dir/toolchain-* 2>/dev/null | sort -h
   ```

2. **Expected archive savings (from run `51698687333`):**
   - Uncompressed `build_dir/` trees measured on disk: `build_dir/host` **`3.8G`**, `build_dir/hostpkg` **`698M`** (`~4.5G` combined).
   - Remaining `hg323-tc-v1` trees: `staging_dir/host` `1.2G`, `staging_dir/hostpkg` `83M`, `staging_dir/toolchain-*` `312M` (`~1.6G` combined).
   - The combined compressed `hg323-tc-v1` archive was `1,388,960,608` bytes (`36s` restore). GitHub logs do not report per-directory compressed sizes, so even a hypothetical zero-byte restore saves at most **`36s`**, and dropping `build_dir/host*` would discard `.prepared*`, `.configured*`, and `.built` stamps—potentially triggering host rebuilds that exceed the restore savings.
   - Expected benefit of omitting `build_dir/host*` is primarily **repository cache quota headroom** (roughly ~`0.9–1.0 GiB` compressed estimated from the `4.5G / 6.1G` uncompressed share, to be confirmed by the A/B archive size) rather than major wall-clock speedup.

3. **Isolated A/B test protocol (no production impact):**
   - On a temporary branch, switch only the experiment job to an isolated key `hg323-tc-exp-v1-${{ env.OPENWRT_COMMIT }}` containing only `openwrt/staging_dir/host`, `openwrt/staging_dir/hostpkg`, and `openwrt/staging_dir/toolchain-*`.
   - Build the exact same commit and config twice (cold save + warm restore) and compare against a warm `hg323-tc-v1` baseline:
     - compressed archive bytes saved/restored,
     - `Restore host tools & cross-toolchain cache` duration,
     - total `make -j4` time and any `tools/*/compile` or `hostpkg` rebuild markers in the build log.
   - Promote only if `restore_saved_secs > host_rebuild_secs` across configs or if the 10 GB repo cache quota requires the headroom.

4. **Safe rollback:**
   - Restore the production path list (`staging_dir/host`, `staging_dir/hostpkg`, `staging_dir/toolchain-*`, `build_dir/host`, `build_dir/hostpkg`) and key `hg323-tc-v1-${{ env.OPENWRT_COMMIT }}`.
   - Delete only the temporary experiment cache so production caches remain intact:
     ```bash
     gh cache list --repo "${GITHUB_REPOSITORY}" --limit 100 --json id,key        --jq '.[] | select(.key | startswith("hg323-tc-exp-v1-")) | .id'        | xargs -r -n1 gh cache delete --repo "${GITHUB_REPOSITORY}"
     ```

## 4. Why `build_dir/target-*` Stays Uncached

GitHub Actions enforces a **10 GB per-repository cache limit**. In OpenWrt:

- Run `51698687333` reported about `5.85 GiB` of active caches after pruning.
- `openwrt/build_dir/target-mips_24kc_musl/` contains unpacked kernel, module, and userspace build trees plus staging stamps and typically spans **several gigabytes** (often `5–15+ GB` uncompressed depending on packages and debug symbols).
- Even compressed, caching `build_dir/target-*` per config would quickly blow past the `10 GB` cap, cause cache eviction churn of `dl`/`feeds`/`tc`/`ccache`, and likely spend minutes downloading/uploading archives on every run (often slower than `ccache` + `make -j4`).
- Keeping `dl`, `feeds`, `tc`, and `ccache` (`0.5 / 5.0 GB` used) cached gives `82%+` compile reuse while staying comfortably under the quota.

## 5. Why `KERNEL_DEBUG_INFO=n` Helps

Disabling kernel DWARF debug info reduces compile time, disk I/O, and artifact/cache growth:

- **Faster compile & link:** Skipping DWARF generation and `.debug_info` section emission saves CPU and RAM during `vmlinux` and `.ko` builds (most noticeable on 4-core hosted runners) and shrinks `ccache` objects and `build_dir/target-*` footprint.
- **Release status:** [`hg323dac-wired-router.config`](../openwrt-port/config/hg323dac-wired-router.config) and [`hg323dac-minimal-onu.config`](../openwrt-port/config/hg323dac-minimal-onu.config) already disable `CONFIG_KERNEL_DEBUG_INFO`, `CONFIG_KERNEL_DEBUG_INFO_REDUCED`, and `CONFIG_KERNEL_DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT` (and `weekly-release.yml` enforces `# CONFIG_KERNEL_DEBUG_INFO is not set`).
- **Bench configs:** [`hg323dac-gui-router.config`](../openwrt-port/config/hg323dac-gui-router.config), `hg323dac-router-base.config`, and `hg323dac-initramfs.config` inherit OpenWrt's default unless explicitly overridden. Leave DWARF off on routine CI/release builds; enable it only temporarily when symbolizing a kernel oops with `addr2line`/`gdb`.

## 6. Self-Hosted Runner for `1–3 min` Incremental Builds

Hosted `ubuntu-latest` runners start clean every run (`4` vCPUs, no persistent `build_dir/target-*`, network cache restore/save overhead), which is why the two warm compiles above took `12m38s` and `14m01s`, dominated by `package/compile`.

A persistent Linux x86_64 self-hosted runner keeps `openwrt/` (`dl`, `feeds`, `staging_dir`, `build_dir`, and `.ccache`) on local NVMe/SSD so `make -j$(nproc)` only rebuilds changed packages or kernel files — typically **`1–3 min`** for incremental driver, DTS, or userspace edits (and usually faster on `8–16+` cores).

### Practical Setup Outline

1. **Dedicated unprivileged runner host:** Install the OpenWrt build prerequisites listed in [`INSTALLATION.md`](INSTALLATION.md) (same package set as `build-initramfs.yml`) on a dedicated Linux machine or VM with at least `40–60 GB` free SSD space.
2. **Register with GitHub Actions:** Add the runner to the repository using a custom label such as `self-hosted,linux,x64,openwrt-fast` (keep private repos only for untrusted PR safety — never expose a persistent self-hosted runner to unreviewed fork PRs).
3. **Persistent worktree outside ephemeral checkout:** Store the OpenWrt tree in a fixed path (for example `~/openwrt-hg323dac-ci/`) rather than wiping it between runs:
   - Reuse `dl/`, `feeds/`, `staging_dir/`, `build_dir/`, and `.ccache/` directly on local disk.
   - Skip `actions/cache/restore` and `actions/cache/save` on self-hosted jobs (local disk is already warm).
   - Run `scripts/apply-port.sh ~/openwrt-hg323dac-ci "${CONFIG_FILE}"` and `make -C ~/openwrt-hg323dac-ci -j"$(nproc)"` (avoid `make clean` or `dirclean` on routine incremental runs; run `make target/linux/clean` only after kernel config/patch churn).
4. **Keep `ubuntu-latest` as the clean reference:** Continue running clean hosted CI builds and `weekly-release.yml` on `ubuntu-latest` for reproducible release artifacts and cache verification.
