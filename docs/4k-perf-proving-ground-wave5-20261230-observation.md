# 4 KiB 极限性能试验场 Wave 5 实机观察与 Reviewer 闭环报告（2026-12-30）

## 一、本轮闭环项汇总

本轮在 `UniXNU-enuma` `main` 分支（未新建功能分支，`UniXNU-sm8250-common` 与 `uefi-enuma` 保持各自 `main` HEAD）闭环了 Wave 2–4 Strict Reviewer 检出的 4 项问题，并完成 Wave 5 性能与功耗诊断收尾：

1. **【隐私红线】Wave 4 观测文档脱敏（`#64 R1`）**
   - 将 `docs/4k-perf-proving-ground-wave4-20261230-observation.md` 第 31 行真实设备序列号替换为 `<enuma-serial>`，并全文检索确认 `docs/`、`README.md`、`porting.toml`、`ISSUES.md`、`AGENTS.md` 无其他序列号泄漏。
2. **【高危并发修复】EL1 硬件 AES/NEON 关抢占保护（`#66 R4`）**
   - `package/fairplay/HakiosFairPlayCore.h`：新增 `HAKIOS_FP_PREEMPT_DISABLE()` / `HAKIOS_FP_PREEMPT_ENABLE()` 默认宏与 `hakios_fp_aes128_cbc_decrypt_hw_chunked()`（按 `<= 4 KiB` 分块包裹，原位解密前先保存 `next_iv`）。
   - `package/fairplay/hakios_fairplay.c`：引入 `<kern/cpu_data.h>` 并绑定 `disable_preemption()` / `enable_preemption()`，新增 `hakios_fp_aes128_cbc_decrypt_hw_nopreempt()`，确保启动自检（disjoint + in-place）与正式解密路径 `g_hakios_fp_aes_hw_fn` 均走同一关抢占包装器。
   - `package/fairplay/test_fairplay_aes.c`：新增 `test_preempt_guarded_chunked_hw()` 验证多块（`2 × 4 KiB + 64 B`）disjoint / in-place / NULL-IV 逐字节一致且抢占计数严格配平。
3. **`cs_native4k_disk_store()` 原子落盘（`#64 R2`）**
   - `package/compat/EnumaCs4kCache.h`：新增 `enuma_cs4k_cache_tmp_path()`（`/private/var/db/cs4k/<40-hex-cdhash>.<16-hex-seq>.tmp`）与单测。
   - `profiles/enuma/ubc-object.py`：改为 `O_CREAT | O_EXCL | FWRITE` 写唯一临时文件、`vnode_close()` 后执行 `vn_rename()` 原子替换并更新 `vnode_update_identity()`（严格遵循 `nameidone()` 先于 `vnode_put()`）；失败路径统一 `unlink1()` 清理，仅在写+重命名均成功时递增 `cs_native4k_cache_writes`。
4. **Clang Metal PCH 跨进程缓存沙盒放行（`#67`）**
   - `patches/xnu/enuma-sandbox-metal-cache.patch`：新增 `enuma_is_clang_pcm_name()`（使用 XNU `libkern` 的 `strnstr`）与 `parent_is_msl_modules` O(1) 预过滤，放行 `NativeAdrenoMetalV2-msl-modules` 下 hash 子目录及 `monolithic_metal.pcm*`、`modules.timestamp`、`.pcm.lock*`、`.idx.lock*`（保持严格 `/` 边界检查）。
   - 修复 hunk 1 行号头为 `@@ -170,6 +170,90 @@`，同步 `profiles/enuma/profile.json` 哈希。
5. **`bright_idle_drop` 阻断因子诊断与 `wifi_active` 误阻断修复（`#68`）**
   - `package/power/EnumaSchedPolicy.h`：新增 `ENUMA_IDLE_BLK_*`（bit 0..13）与 `enuma_bright_idle_block_mask()`，及单测 `test_bright_idle_block_mask()`。
   - `package/power/EnumaCpuFreq.cpp` 与 `package/usb/EnumaUsbCdc.cpp`：在 `COM4 prof` 输出 `PROF_IDLE drop=%u blk=0x%x u=%u/%u/%u max=%u`。
   - **实机抓到真凶**：Wave 5a 采样显示 CPU 完全空闲（`u=0/0/0 max=0`）时，唯一阻断 `bright_idle_drop` 的 bit 为 `0x20`（`WIFI_ACTIVE`）——根因系 `package/wifi/EnumaAth11kStack.cpp:921` 在 `nw_wifi_step()` 控制面/扫描空转 `busy`（`rx=0 tx=0`）时刷新 `enuma_wifi_last_io_ns`。
   - **Wave 5b 修复**：在 `package/wifi/EnumaAth11kNet.cpp` 新增仅在真实 RX 数据帧到达时更新的 `enuma_wifi_data_io_ns`，并在 `EnumaCpuFreq.cpp` 优先读取该时间戳。

## 二、Wave 1–5 实机量化对比（`enuma`, `<enuma-serial>`, `COM4`）

| 指标 | Wave 1 | Wave 3 | Wave 4 (v1/v2) | Wave 5a | Wave 5b |
| --- | ---: | ---: | ---: | ---: | ---: |
| `bootimg-0.bin` 体积 | `<= 176 MiB` | `174.08 MiB` | `174.08 MiB` | `174.08 MiB` | **`174.08 MiB` (`182,534,144 B`)** |
| `PROF_CS4K` 命中 / `.tmp` 残留 | `0/28` | `28/28` | `28/28` | `28/28` / `0` | **`28/28` (`9.93 MB`) / `0`** |
| `PROF_FP` 硬件 AES 单页耗时 | SW | `~3.6 µs/pg` | `~3.6 µs/pg` | **`3.55 µs/pg`**（`88,411` 页，初期 `2.19 µs/pg`） | **`2.28–2.36 µs/pg`**（`64,346` 页，`151,981 µs`） |
| 抖音冷启 `VMEDIA seq=1` | `~34–39s` | `25.8s` | `24.9s / 27.7s` | **`~15.0s`（`ebd=21` @ `~16.4s`）** | `~28s`（`t=3.8..14.2s` 仍有 `PROF_FP=3695` 冻结） |
| `msl-modules` 沙盒拒绝 | — | 有 | 有 | 仅 `modules.idx.lock-*` | **`0`**（`.pcm`/`.idx`/`.idx.lock` 全部放行） |
| 桌面静置 `CPU` / `GPU lvl` / `T` / `m_ma` | — | `lvl=1` | `lvl=1` / `-24 mA` | **`518/940/1190 L3=518` / `lvl=1` / `38/36/30°C` / `0 mA`** | **`lvl=1` / `45/41/30°C` / `0 mA` (`BATT 100%`)** |
| `PROF_IDLE` `0x20` 误阻断 | — | — | 未观测 | 存在（`blk=0x20` @ `u=0/0/0`） | **已清零**（`PROF_DDR active=0` 正常回落） |

## 三、实机残余发现（留待后续波次）

1. **`#64` / `#67` 顺带发现**：抖音运行 `klog` 捕获到 `NativeAdrenoMetalV2-msl-cache/*.mtlb` 的 `file-read-data` 沙盒拒绝，后续可在 `enuma-sandbox-metal-cache.patch` 补齐 `.mtlb` 后缀并继续补采 `NativeMetal` 精确 PSO/AIR 命中率计数（当前已确认 `pso-v1` 103 分片、`air-v3` 138 分片、`monolithic_metal.pcm` 与 `modules.idx` 持久落盘）。
2. **`#66` `dyld4` `PrebuiltLoaderSet` 持久化波动**：Wave 5a 抖音冷启未见冻结窗且 `VMEDIA seq=1` 压至 `~15.0s`；Wave 5b 冷启仍见一次 `t=3.8..14.2s` `PROF_FP=3695` 停顿窗（`VMEDIA seq=1` @ `~28s`），需后续结合固定偏移抓栈继续定位 `dyld4` closure 复用失效条件。

## 四、门禁与合规

- `out/current/bootimg-0.bin`：`182,534,144` 字节（`174.08 MiB <= 176 MiB`）
- `bk check inputs --profile profiles/enuma/profile.json --deny-history`：`511 unique files, 0 failures, 0 historical dependencies — PASS`
- `porting-record.py check --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma`：`14 structured areas checked — PASS`
- `scripts/run_host_c_tests.sh`（ASan+UBSan）：`PASS=30 FAIL=0`
- `unittest discover -s scripts/tests -p 'test_*.py'`：`Ran 95 tests in 2.298s — OK (skipped=2)`
- 严守红线：未修改 `../UniXNU/`、`../buildkit/` 或任何非 `enuma` 仓库；未刷写 `boot_a`；零固件/二进制/序列号/MAC/BSSID/SSID/凭证入 Git。
