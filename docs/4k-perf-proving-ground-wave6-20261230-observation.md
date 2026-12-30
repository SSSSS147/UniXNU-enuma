# 4 KiB 极限性能试验场 Wave 6 实机观察与性能大升级报告（2026-12-30）

## 一、本轮落地内容汇总

本轮在 `UniXNU-enuma` `main` 分支（`UniXNU-sm8250-common` 与 `uefi-enuma` 保持干净不动，严禁新建功能分支）推进 Wave 6 性能大升级，覆盖 `#64` R3 收口、`#69` `NativeMetal` 升级与 GPU 非阻塞主动回收，以及 `#70` 低成本调度微优化；默认 `enuma-baseband=0` 保持不变：

1. **`#64` R3：`.mtlb` 沙盒白名单放行**
   - `patches/xnu/enuma-sandbox-metal-cache.patch`：补充 `parent_is_msl_cache`（`"NativeAdrenoMetalV2-msl-cache"`）与 `.mtlb` 后缀白名单，保持严格 `/` 路径边界与 O(1) `v_name` 预过滤；修复 hunk 1 行号头为 `@@ -170,6 +170,94 @@`（验证全部 12 个 hunk `OK=True`）。
2. **`#69`：`NativeMetal` 编译/加载升级 + 内核 GPU 非阻塞主动回收**
   - `mac-mini` `NativeMetal`（`feat/enuma-a650`，保留原有 3 文件未提交改动）：
     - 移植 `Kerfand-UniXNU-fuxi/patches/adreno740/fuxi-nm-v2-vertex-attributes.patch`：`NMV2VertexAttribute`、`NMV2StageInputAttribute`、`_cachedVertexAttributes`/`_cachedStageInputAttributes`、`nm_v2_parse_mtlb_vertex_attributes()`，替换 `vertexAttributes` / `stageInputAttributes` 空桩；
     - `NMV2AsyncPipelinePool` 队列由 `std::vector` + `erase(begin())` 改为 `std::deque` + `pop_front()`（O(1) 出队），保留既有零拷贝只读 `mmap` `.metallib` + `MADV_DONTNEED`、4 线程 `4 MiB` 栈 `QOS_CLASS_USER_INITIATED` 异步管线编译池与 `llvm.memset` 兼容；
     - 4K 页重签（`CDHash=9ce90e063d7ced4d1eaec755d48764fe84573588`），重新打包 `NativeAdrenoMetal.bundle.tar.gz`（`14,516,434 B`，含 `air-cache.nmpack` `30M`）并组装 `.cache/firmware/adreno/gpuaddon-nativemetal.bin`（`28,810,056 B`, 51 entries）与 `owner-trust-nativemetal.bundle`（`62,560 B`, `macho=31/31 sig=1/1 extra=17/17 OK`）。
   - 内核非阻塞回收钩子：
     - 新增纯 C 状态机 `package/gpu/EnumaGpuPurgeCore.h` 与 ASan+UBSan 单测 `package/gpu/test_gpu_purge.c`（节流 `250 ms`、单批上限 `64`、忙跳过不推进 `last_run_ns`），同步接入 `scripts/run_host_c_tests.sh`（`.github/workflows/ci.yml` 更新为 31 项）；
     - `profiles/enuma/binding_gpu.py` 在 `NativeAdrenoPublish.cpp` 注入 `extern "C" uint64_t enuma_gpu_jetsam_reclaim(void)`（`IOLockTryLock` 非阻塞）与 `enuma_gpu_get_purge_stats()`，并在 `package/usb/EnumaUsbCdc.cpp` 的 `COM4 gpu` 增加 `GPU_PURGE` 遥测；
     - `profiles/enuma/kern-memorystatus-object.py` 在 `memorystatus_kill_hiwat_proc()` 前接入 `enuma_gpu_jetsam_reclaim()`（使用 `__attribute__((weak))` 默认弱定义，确保 `bootstrap-native` 静态链接与 `final-native` 强符号覆盖均干净通过）。
3. **`#70`：低成本调度微优化**
   - `package/power/EnumaCpuFreq.cpp`：修复 `clock_get_uptime(&cb_now)` 误当纳秒写入 `enuma_sched_compute_burst_ns` 的缺陷（改经 `absolutetime_to_nanoseconds()` 转换）；
   - `package/power/EnumaSchedPolicy.h` 与 `test_sched_policy.c`：活跃突发期 `compute_burst` 放宽 `UT (pri 11..20)` 借用 Prime 7 与 `AST_QUANTUM` upmigrate（保留 `panel_dark` 锁死与 `BG <= 10` 隔离）；`enuma_conn_tg_match_name()` 新增 `logd`/`diagnosticd`/`symptomsd` E 簇隔离；
   - **`presentNotDue` 2:2 等距呈现（评估暂缓）**：`external/enuma-full-ext/display-legacy-20261208/package/LegacyABI.in.h` 尚未定义 `kRequestSwapInfoA`（`Requested_presentation` 偏移），遵循不盲猜偏移原则暂不改动。

## 二、实机验证与 Wave 5 → Wave 6 对比（`enuma`, `<enuma-serial>`, `COM4`）

| 指标 | Wave 5b 基线 | Wave 6 实测 | 说明 |
| --- | ---: | ---: | --- |
| `bootimg-0.bin` 体积 | `174.08 MiB` (`182,534,144 B`) | **`174.08 MiB` (`182,534,144 B`)** | 距 `176 MiB` 余量 `1.92 MiB` |
| `COM4` 就绪时间 | — | **`48.076s`** | `GPU st=10 pub=1 ok=1 err=0` |
| `PROF_CS4K` / `.tmp` 残留 | `28/28` (`9.93 MB`) / `0` | **`28/28` (`9.93 MB`) / `0`** | `/private/var/db/cs4k` 共 28 个 `.cs4k` |
| 抖音冷启 `tap` → `vt: session` | `~28s` | **`~24.6s`**（`309.5s` → `334.16s`） | `1150x720 hvc1` 硬解一次拉起 |
| `.mtlb` / `msl-cache` / `msl-modules` / `file-write-mode` 拒绝 | 有 `.mtlb` `file-read-data` | **`0`** | 全量 `klog` 零相关拒绝 |
| 共享缓存落盘分片 | `pso-v1` 103 / `air-v3` 138 | **`pso-v1` 103 / `air-v3` 138 / `msl-cache` 16 `.mtlb`** | 全部持久可读 |
| `PROF_FP`（EL1 HW AES） | `2.28–2.36 µs/pg` | **`2.83–2.97 µs/pg`**（`97,212` 页 / `289,198 µs`） | 零崩溃、零解密错误 |
| `VENUS` 硬解稳态 | 正常 | **`seq=2 ebd=1130 fbd1=1131(nz=1130) smmu=0 err=0x0 sfail=0x0/0x0`** | `PROF_VENUS civac=93.49 MB / 6.80 ms vt_copies=0` |
| 桌面/转场 `FRAMETIME`（`flips=3679`） | — | **`avg=112.9 fps (8.85 ms) p50=8.32 ms p95=10.18 ms p99=32.08 ms jank33=2`** | `GPU lvl=1 busy=0%`（回桌面自动降档） |
| `GPU_REC` / `GPU_PURGE` | `GPU_REC n=0` / 无 | **`GPU_REC n=0 ok=0 fail=0` / `GPU_PURGE calls=0 objs=0 kb=0 busy=0 thr=0`** | `GPU_MEM err=0 guard_deny=0` |
| `BO_MEM` / `IMP_MEM` 峰值 | — | `BO_MEM live=64M peak=131M` / `IMP_MEM live=56(242.7M) peak=345.0M` | `GPU_JOB n=5439` |
| 电量 / 电流（基线 → 播毕回桌面稳态） | `100%` / `0 mA` | `100%` / `0 mA` → **`-49 mA`**（`4447 mV`, `T=51/45/30°C`） | 满足 `<= 100 mA` 净放电门禁 |

## 三、残余说明（如实记录）

1. **`#64` R3 `NativeMetal` 精确 PSO/AIR 命中率 `%`**：本轮已在 `klog` 证实 `.mtlb` / `msl-cache` / `msl-modules` / `file-write-mode` 拒绝为 **`0`** 且分片持久存在（`pso-v1` 103、`air-v3` 138、`msl-cache` 16 `.mtlb`），但用户态 `os_log` 输出的 `nmv2-air-cache` / `nmv2-pso-cache` 计数未被 `COM4 klog` 回显，本轮未取得 `> 0%` 的数值日志，待后续经用户态 `log stream` / `idevicesyslog` 补采精确命中率后闭环 `#64`。
2. **B 站二次冷启**：受本轮时间与无界面图标坐标限制，本轮优先完成了抖音实机冷启与 1,130 帧硬解回归；B 站二次冷启与 `os_log` 命中率待下轮一并补采。
3. **`#70` `presentNotDue` 2:2**：因 `display-legacy-20261208/package/LegacyABI.in.h` 缺乏 `kRequestSwapInfoA` ABI 偏移定义，保持暂缓。

## 四、5 项主机门禁结果

- `out/current/bootimg-0.bin`：**`182,534,144 B`（`174.08 MiB <= 176.00 MiB`，余量 `1.92 MiB`）**
- `bk check inputs --profile profiles/enuma/profile.json --deny-history`：**`512 unique files, 0 failures, 0 historical dependencies — PASS inputs`**
- `porting-record.py check --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma`：**`14 structured areas checked`**
- `bash scripts/run_host_c_tests.sh`（ASan+UBSan）：**`PASS=31 FAIL=0`**
- `unittest discover -s scripts/tests -p 'test_*.py'`：**`Ran 95 tests in 2.140s — OK (skipped=2)`**

## 五、红线与隐私合规

- 仅操作 `enuma`（`COM4`, `<enuma-serial>`），仅使用 `fastboot boot`，未刷写 `boot_a`，未触碰 `nuwa` 或任何高危分区；
- 未修改 `../UniXNU/`、`../buildkit/` 或任何只读参考仓；零新增 `-Wno-*`；零二进制/固件/照片/真实序列号/MAC/BSSID/SSID/IP/凭证入 Git。
