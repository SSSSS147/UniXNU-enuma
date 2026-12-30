# 4 KiB 极限性能试验场 Wave 1 实测记录（2026-12-30）

## 摘要
- **设备**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB 页）
- **镜像**：`out/current/bootimg-0.bin` = **`182,534,144 B`（`174.08 MiB <= 176 MiB`）**，仅通过 `fastboot -s <serial> getvar product`（唯一命中 `enuma`）后 `fastboot boot` 引导，未刷写 `boot_a`。
- **分支**：`UniXNU-enuma` `main`（无额外特性分支）。
- **核心成果**：
  - **Wave 1A（四层无锁观测管线）**：新增 `scripts/enuma_app_profiler.py` 与单元测试 `scripts/tests/test_enuma_app_profiler.py`（4/4 PASS）；内核新增零热路径锁 `COM4 prof` 命令（`PROF_VENUS` / `PROF_CS4K` / `PROF_WIFI` / `PROF_DDR` / `PROF_UFS`）。
  - **Wave 1B（全栈减负与数据面修复）**：
    - ① `gpu-binding` 补齐 `--diag-level 0`（`profiles/enuma/profile.json`），消除 GPU ioctl 热路径多余 `mach_absolute_time()` 与 `call_ring` 开销；
    - ② `configs/enuma_ufs_boot.toml` 剥离生产 `kernel_args` 中的 `"-v", "serial=3"`；
    - ⑤ `EnumaVenus.h/.cpp` + `EnumaVenusMedia.cpp`：`enuma_venus_dcache_sync_desc()` 改为返回 `int`（无效物理段显式返回 `-14`），新增 `enuma_venus_dcache_inv_probe_desc()` 仅失效 192 B 零帧探针区（保留 `enuma-venus-fullsync=1` 调试回退）及原子 `civac` 遥测；
    - ⑦ `EnumaGpuStage1.cpp` + `EnumaSchedPolicy.h` + `EnumaCpuFreq.cpp`：新增动态 LPDDR5/LLCC（`MC0`/`SH0`）`960 ms` 突发保持（`enuma-ddr-dcvs=1` 默认），亮屏交互/GPU/启动突发抬升，桌面静置与息屏回落低功耗档；
    - ⑨ `EnumaAth11kNet.cpp`：补齐 `kEventFilter = 564`（SET/GET）及活跃期背景扫频节流（豁免用户显式 `wantSsid` 扫描）；
    - ⑧/⑩ 评估记录：`external/display-legacy-20261208` 不含 `presentNotDue`/`timedPresent`（未做盲目改写）；UFS `gUfsWcMap` 仅用于 UTRD/UCD 环，非零拷贝回退全机 6 小时运行仅 `bounce=1`。
  - **Wave 1C（4 KiB 页突破与沙盒缓存基础）**：
    - ⑬b 新增 `patches/xnu/enuma-4k-kernel-stack-32k.patch`（`KERNEL_STACK_MULTIPLIER=2`，真 `32 KiB` 内核栈），一次性编译并稳定启动至桌面；
    - ⑬a 新增 `package/compat/EnumaCs4kCache.h` 与主机单测 `test_cs4k_cache.c`，将 `ubc-object.py` 中 `CS_NATIVE4K_UNCACHED` 由 `32 MiB` 抬升至 `256 MiB` 并导出 `cs_native4k_cache_{hits,misses,writes}` 计数（完整盘持久化读写留待下阶段接线）；
    - ④ 内核侧新增 `patches/xnu/enuma-sandbox-metal-cache.patch`（`security/mac_vfs.c` 精确放行 `/private/var/mobile/Library/Caches/com.nativeadreno.metal` 与 `/private/var/db/cs4k`）；`NativeMetal` 用户态 `mac-mini` 侧已定位 `capMB=384ULL`、`@0700`、`0600`（留待下一轮连同 `mmap`/异步编译池合入重编）。
  - **`#23` 工程同步收尾**：同步更新 `porting.toml`（`cellular` -> `device-verified`, `ULOG v2`, `28/28` C 单测, 40 位 commit SHA）、`README.md` 与 `scripts/tests/test_enuma_arkv_package.py`（全量 `unittest discover` 95 项 **0 failure / 0 error**）。

## Pre-Wave-1 vs Post-Wave-1 实机对比
| 指标 | Pre-Wave-1（旧镜像） | Post-Wave-1（新镜像） | 备注 |
| --- | --- | --- | --- |
| `bootimg-0.bin` | `174.09 MiB` | **`174.08 MiB`** (`182,534,144 B`) | 满足 `<= 176 MiB` |
| 内核栈 | `16 KiB` (`MULT=1`) | **`32 KiB` (`MULT=2`)** | 一次启动稳定进桌面 |
| `gpu-binding` 诊断等级 | 默认 `2`（漏传） | **`0`** | 消除热路径多余开销 |
| 生产 `kernel_args` | 含 `"-v", "serial=3"` | **已剥离** | `COM4 klog`/`prof` 正常 |
| 桌面静置 GPU / 电流 / 温度 | `lvl=1 busy=0%`, `m_ma=0`, `T=34/33/27` | **`lvl=1 busy=0%`, `m_ma=0`, `T=39/34/28`** | 守住 `#57` 静置低功耗 |
| `PROF_DDR`（动态 `MC0`/`SH0`） | 无 | **`boost_votes=4 active=0`** | 突发抬升、静置自动回落 |
| `PROF_WIFI`（扫频节流） | 无 | **`scan_throttled=2 scan_air=1`** | 活跃期成功抑制背景扫描 |
| `PROF_CS4K` | 无 | `bytes=3294543872 read_ticks=536572817 hash_ticks=70094734` | `CS_NATIVE4K_UNCACHED=256MiB` |
| `PROF_UFS` | `bounce=1`, `err=0`, `pk=31` | **`r=284895 w=6588 pk=31 bounce=1 err=0 sense=0x0`** | 31 槽满载零错 |
| `AKS` / `GPU_REC` | `has_pw=0`, `GPU_REC n=0` | **`has_pw=0 locked=0 ACM miss=0`, `GPU_REC n=0`** | 无回归 |
| `BM SpringBoard` / `FLIP_1` | — | `SpringBoard +26.6s`, `FLIP_1 +44.4s`, `FLIP_4 +45.6s` | `CS4K wall_ms=21035` |

> **注**：本轮新镜像启动后 `flips=4` 时 `FRAMETIME` 窗口尚待人工打开 B 站 / 抖音 / 微信触发重负载场景；Pre-Wave-1 桌面滑动 `FRAMETIME` 基线为 `avg=125.8 fps, p50=8.26 ms, p95=8.44 ms, p99=8.44 ms, jank8/16/33=5/0/0`。所有原始采集数据保存在本地临时目录，未提交任何 SSID/BSSID/MAC/序列号或截图。

## 验证命令
- 主机 C 单测：`bash scripts/run_host_c_tests.sh` → **`PASS=28 FAIL=0`**（含新增 `test_cs4k_cache` 与 `test_ddr_bw_hold`）
- Python 全量单测：`PYTHONPATH=../../buildkit python3 -m unittest discover -s scripts/tests -p "test_*.py"` → **`Ran 95 tests, OK (skipped=2)`**
- 输入门禁：`PYTHONPATH=../../buildkit python3 -m bk check inputs --profile profiles/enuma/profile.json --deny-history` → **`PASS inputs (510 unique files, 0 failures, 0 historical dependencies)`**
- 官方记录校验：`python3 ../../UniXNU/scripts/porting-record.py check --device .` → **`enuma: 14 structured areas checked`**

## 2026-12-30 三方 App 实测补充修复与结果
- **`COM4 snap` 混帧闪屏根因定位（已记入 `ISSUES.md #65`）**：在 B 站活跃期调用 `COM4 snap` 会翻转全局 `gEnumaSnapLinearHold=true` 并注入 `(1,1)` 触控唤醒，使 3 槽 swapchain 退化为线性旧帧与 UBWC 新帧混合轮转（物理屏幕在两张完整帧间闪烁，`DPU VIG0` 从 `0xca014000` 退至 `0xca000000`/`0xcc000000`）。后续硬要求：`COM4 snap` 必须完全只读、零干扰画面输出与输入逻辑，视觉取证改用外部 `OsmoAction5pro` 摄像头。
- **Venus 硬解 `err=-40` 修复（2/2 次冷启实机通过）**：`venus_bringup_worker()` 原在 `enuma_wait_lockscreen_flips(15, 180000)` 之后（4 KiB 页已被碎片化）才申请 2 MiB 连续 HFI DMA；改为开机早期预分配 `g_hfi_buf`（优先 `1 MiB` 原生 1 MiB 对齐、失败回退 `2 MiB`）并区分 `-40`/`-44`。实机连续 2/2 次冷启输出：`VENUS st=3 err=0 fw=1974900 irq=3 hfi=ok smmu=0 ctrl=0x40000001 pas=0 ver=14:VIDEO.VPU.1.0-00099-PROD-1`，`DPU VIG0: addr=0xce014000`（UBWC 4.0 `+0x14000` 完整），`CRASH=2`。
- **`mac_vfs.c` 热路径 `vn_getpath()` 优化（已重编上机验证）**：在 `enuma-sandbox-metal-cache.patch` 中为 `vn_getpath()` 增加 O(1) `vp->v_name` 快速白名单过滤，`BM FLIP_1` 从 `86.3s (+44.4s)` 缩短至 `82.9s (+44.0s)`，`BM SpringBoard` 从 `68.5s` 缩短至 `65.4s`。
- **开机期 `!ui_ready` DDR 带宽保护（已上机验证）**：排查发现 `PROF_DDR boost_votes=8 active=0` 在开机未进桌面（`!ui_ready`）期间误将 `MC0`/`SH0` 降至 `0x0400` 且清零 ACV。已在 `EnumaCpuFreq.cpp` 强制 `!ui_ready` 保持高带宽，并将 `EnumaGpuStage1.cpp` 低功耗档调整为安全中低档 `0x1000u` + 保持 `acv=0x8u`。
- **开机时间回退根因修复（已实机回归正常）**：
  - **根因**：`profiles/enuma/ubc-object.py` 将 `CS_NATIVE4K_UNCACHED` 从 `32 MiB` 抬高至 `256 MiB` 后，52 个 `dyld_shared_cache` subcache（每个 ~50–100 MiB）全部退出 8 核并行 `cs_native4k_pass`（退化为 `blobs=53 par=1`, `wall_ms=21,038 ms`），同时 3 GiB 数据挤入页缓存引发内存回收抖动，导致 `FLIP_1` 后卡在苹果 Logo 长达 ~130 秒。
  - **修复与实机恢复对比**：恢复 `CS_NATIVE4K_UNCACHED = (32 * 1024 * 1024)` 并叠加 `!ui_ready` DDR 带宽保护后：
    | 指标 | 异常（`256 MiB`） | 修复后（`32 MiB` + DDR 保护） | 变化 |
    | --- | --- | --- | --- |
    | `CS4K par` | `1`（退化单核） | **`26`（8 核并行恢复）** | `+25` |
    | `CS4K wall_ms` | `21,038 ms` | **`11,992 ms`** | **`-9.05 s`** |
    | `BM SpringBoard` | `65.4s (+26.5s)` | **`57.6s (+18.3s)`** | **`-8.2 s`** |
    | `BM FLIP_1` | `82.9s (+44.0s)` | **`75.5s (+36.1s)`** | **`-7.9 s`** |
    | `BM FLIP_4` | `87.5s (+45.6s)` | **`76.6s (+37.3s)`** | **`-8.3 s`** |
    | `VENUS`（冷启） | 3/3 预分配后正常 | **`st=3 err=0 irq=3 hfi=ok`** | 稳定 3/3 |
    | `PROF_DDR` | `boost_votes=8 active=0`（开机误降） | **`boost_votes=2 active=0`**（静置后降档） | 正常 |
    | `BATT` | `100%` | **`99% 4472 mV m_ma=+247 mA`（净充电）** | 正常 |
- **B 站 HD（`pid=348`，Venus 修复前软解基线）与桌面**：
  - 桌面翻页：`avg=99.6 fps`, `p50=8.33 ms`, `p95=17.15 ms`, `p99=22.14 ms`, `>33.3ms=0`（另一段稳态 `avg=120.6 fps, p50=8.32 ms, >33.3ms=0`）；
  - B 站活跃期：`IMP=108.1 MiB`, `BO=16.8 MiB`, `GPU lvl=6..7 busy=93%..99.9%`, `GPU_REC n=0`, `BO_METH free=520,074 µs (321次, 均值 1.62 ms/次)`, `PROF_WIFI scan_throttled=125 scan_air=1`, `PROF_DDR boost_votes=29->75`, `PROF_UFS async_r=744k async_w=112k pk=31 err=0 sense=0x0`。
  - 触控坐标勘误：`enuma_touch_inject_point(x_px, y_px)` 输入范围为 `X=0..2559, Y=0..1599`（对应竖屏宽/高比例缩放）。

