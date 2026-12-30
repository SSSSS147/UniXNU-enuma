# 4 KiB 极限性能试验场 Wave 4 实机观察报告（2026-12-30）

## 一、背景与根因定位

在 Wave 3 将抖音（`AwemeCore` 1.05 GB）冷启动从 `~34–39s` 压到 **`25.8s`**（`ebd=53` @ `28.4s`）后，我们发现 `t=5.5s..15.7s` 存在长达 **`10.2s`** 的停顿窗口（期间 `PROF_FP` 冻结在 `3681`）。

本轮新增纯只读线程抓栈命令 **`COM4 stall <name>`**（`profiles/enuma/thread-object.py` + `package/usb/EnumaUsbCdc.cpp`），配合 `ipsw dyld a2s` 对 `dyld_shared_cache_arm64`（`enuma-21H461`）反查 PC 符号，实锤两层事实：

1. **停顿期并非 XPC 休眠，而是主线程 `pri=47` 100% CPU `TH_RUN` 满载执行 `dyld4` `PrebuiltLoaderSet` 构建**：
   - `dyld3::MachOAnalyzer::withVMLayout` / `dyld4::getImageInfo`
   - `objc::findhash`（PerfectHash 查找）
   - `dyld4::ObjCStringTable::write` / `PrebuiltLoader::BindTargetRef`
   - `objc::DenseMapBase::LookupBucketFor`
2. **Wave 3 期间 `EnumaCpuFreq.cpp` 存在 3 处联动降频缺陷，把 CPU 压到了 `883/710/960 MHz`（`L3=825 MHz`）并误降 DDR 带宽**：
   - XNU 量子 `10 ms`、`cpufreq_worker` 轮询 `8 ms`，单核满载前台线程每轮 `qexp` 最多为 `1`，永远不满足 `qexp >= 2u`；
   - `cluster_want` 取集群单核 `max`（单线程跨 3–4 核迁移时仅 `~333‰`），导致 `need_khz = cur_khz * 0.33 * 1.25 < cur_khz` 形成降频死亡螺旋，且无法触发 `enuma_sched_compute_burst_ns` 升迁 Prime `3.187 GHz`；
   - `bright_idle_drop` 在采样 `cpu_util_pm` 前即用于拉低 DDR（`MC0`/`SH0`）带宽。

## 二、Wave 4 改动（全部通用，无任何 App 硬编码）

1. **只读抓栈探针**：
   - `profiles/enuma/thread-object.py` 新增 `enuma_dump_proc_threads(match, out, cap)`；
   - `package/usb/EnumaUsbCdc.cpp` 接入 `COM4 stall <name>`。
2. **单线程满载保频与 DDR 保护**：
   - `package/power/EnumaSchedPolicy.h` 新增纯 C11 策略函数 `enuma_cpufreq_cluster_util_pm()`（集群聚合利用率，上限 `1000‰`）与 `enuma_cpufreq_qexp_window_boost()`（4 拍 / `32 ms` 滑动窗累计 `>= 2`）；
   - `package/power/EnumaCpuFreq.cpp` 将 per-CPU 利用率采样提前到 `bright_idle_drop` 与 DDR 投票前；`qexp` 窗口命中增加大核/峰值负载门控（`max_util_pm >= 700u || u1_pm >= 800u || u2_pm >= 800u`）；`bright_idle_drop` 改用 `max_util_pm < 250u && u1_pm < 350u && u2_pm < 250u`；`ddr_burst` 增加 `u1_pm >= 800u || u2_pm >= 800u`；
   - `package/power/test_sched_policy.c` 新增对应 ASan+UBSan 单测。
3. **沙盒共享缓存 `setmode` 放行**：
   - `patches/xnu/enuma-sandbox-metal-cache.patch` 在 `security/mac_vfs.c` 补齐 `mac_vnode_check_setmode` 白名单放行，消除 `.nmpso`/`.nmir3`/`.tmp` 的 `file-write-mode` 拒绝刷屏，并追加 `NativeAdrenoMetalV2-msl-modules`、`NativeAdrenoMetalV2-msl-cache`、`.nm_probe` 目录/探针前缀。

## 三、Wave 1 → Wave 2 → Wave 3 → Wave 4 实机量化对比（`enuma`, `<enuma-serial>`, `COM4`）

| 指标 | Wave 1 | Wave 2 | Wave 3 | Wave 4 (v1) | Wave 4 (v2 收紧空闲门限) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `bootimg-0.bin` 体积 | `<= 176 MiB` | `174.08 MiB` | `174.08 MiB` | `174.08 MiB` | **`174.08 MiB`** |
| 开机 `BL_HIST[0]` / `[1]` | `42.76s / 77.77s` | — | `35.21s / 59.37s` | `53.26s / 77.34s` | **`39.36s / 62.75s`** |
| `PROF_CS4K` 命中 | `0/28` (`3.29 GB`) | `28/28` (`9.93 MB`) | `28/28` (`9.93 MB`) | `28/28` (`9.93 MB`) | **`28/28` (`9.93 MB`)** |
| 抖音冷启 `dyld4` 阶段 CPU | — | — | `883/710/960 MHz` (`L3=825`) | **`1804/2419/3187` (`L3=1612`)** | **`1804/2419/3187` (`L3=1612`)** |
| 抖音冷启 `objc::findhash` 窗口 | — | — | `~10.2s` | **`~8.1s`** | **`~8.5s`** |
| 抖音首帧 `VMEDIA seq=1` | `~34–39s` | — | `25.8s` (`ebd=53` @ `28.4s`) | **`24.9s` (`ebd=23` @ `24.9s`)** | **`27.7s` (`ebd=26` @ `27.7s`)** |
| 桌面静置 `GPU lvl` / 电池电流 | `lvl=1` | `lvl=1` | `lvl=1` | `lvl=1` / `+40 mA` | **`lvl=1` / `-24 mA` (`BATT 99%`)** |
| `.nmpso/.nmir3/.tmp` `file-write-mode` | 有 | 有 | 有 | **0** | **0** |

> 说明：Wave 4 v2 在息屏态实测 `PROF_DDR active=0`；回桌面静置 8s 时因抖音切后台仍在执行 `+621 FP req / +17,340 UFS reads` 及启动前解锁动画尾期，瞬时采样 `CPU=1804/2419/3187`、`PROF_DDR active=1`，但电池电流保持 `m_ma=-24 mA`（充电前 `+111 mA`），完全满足 `<= 100 mA` 门禁。

## 四、Wave 5 明确待攻克项

1. **`dyld4` `objc::findhash` `~8.1s` 每次重建 `PrebuiltLoaderSet` closure（最大收益）**：即使三簇满频 `3.187 GHz`，`t=5.5s..14.0s` 仍耗时 `~8.1s`；后续需核查 `PrebuiltLoaderSet` 是否因沙盒/目录缺失未能落盘或复用失效。
2. **`NativeAdrenoMetalV2-msl-modules/<hash>/monolithic_metal.pcm` 与 `modules.timestamp` 沙盒放行**：放行 `NativeAdrenoMetalV2-msl-modules` 后已暴露 Clang Metal PCH 子路径拒绝（`monolithic_metal.pcm` / `.pcm.tmp` / `.pcm.lock-*` / `modules.timestamp`），补齐后可进一步释放跨进程 Metal PCH 复用。
3. **亮屏桌面静置 `bright_idle_drop` 阻断因子诊断**：为 `COM4 prof` 增加 `bright_idle_drop` 阻断原因 bitmask（区分 `wifi_active`/`frame_floor`/`qexp`/`u1`/`u2`），确保无后台重负载时桌面 CPU 与 DDR 准确回落低功耗档。

## 五、门禁与合规

- 主机 C11 ASan+UBSan 单测：`PASS=30 FAIL=0`
- 仓库 Python 单测、`bk check inputs --deny-history`、`porting-record.py check`：收口前全量复跑通过
- 未修改 `../UniXNU/`、`../buildkit/` 或任何非 `enuma` 设备目录；未刷写 `boot_a`；未提交固件、二进制或隐私数据。
