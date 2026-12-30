#!/usr/bin/env python3
"""Zero-blocking 4-layer continuous profiler & A/B comparator for UniXNU-enuma.

Polls COM4 telemetry (`status`, `gpu`, `fps`, `ufs`, `venus`, `wifi`, `batt`,
`temp`, `prof` when available) through `enuma_autotest.py`'s strict enuma port
discovery so it never touches other devices (e.g. nuwa).

Raw snapshots and summaries are written to local scratch/temp paths only; SSID,
BSSID, MAC, and account identifiers are scrubbed before persisting.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
import time
from pathlib import Path
from typing import Any, Callable

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

_KV_RE = re.compile(r"([A-Za-z0-9_]+)=([^\s|]+)")
_NUM_RE = re.compile(r"^-?\d+$")
_FLOAT_RE = re.compile(r"^-?\d+\.\d+$")
_CPU_RE = re.compile(r"CPU=(\d+)/(\d+)/(\d+)")
_TEMP_RE = re.compile(r"\bT=(\d+)/(\d+)/(\d+)")
_MAC_RE = re.compile(r"\b(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}\b")
_SSID_RE = re.compile(r"(ssid\s*=\s*)([^\s,;]+)", re.IGNORECASE)
_BSSID_RE = re.compile(r"(bssid\s*=\s*)([^\s,;]+)", re.IGNORECASE)


def sanitize_text(text: str) -> str:
    """Scrub MAC addresses, SSIDs, and BSSIDs from diagnostic text."""
    text = _MAC_RE.sub("<mac>", text)
    text = _SSID_RE.sub(r"\1<redacted>", text)
    text = _BSSID_RE.sub(r"\1<redacted>", text)
    return text


def _parse_num(value: str) -> int | float | str:
    if _NUM_RE.match(value):
        return int(value)
    if _FLOAT_RE.match(value):
        return float(value)
    return value


def parse_kv_pairs(text: str) -> dict[str, int | float | str]:
    out: dict[str, int | float | str] = {}
    for key, val in _KV_RE.findall(text):
        out[key] = _parse_num(val)
    return out


def parse_status_line(text: str) -> dict[str, Any]:
    res: dict[str, Any] = {"raw_sanitized": sanitize_text(text.strip())}
    m = _CPU_RE.search(text)
    if m:
        res["cpu_mhz"] = [int(m.group(1)), int(m.group(2)), int(m.group(3))]
    m = _TEMP_RE.search(text)
    if m:
        res["temp_c"] = [int(m.group(1)), int(m.group(2)), int(m.group(3))]
    kv = parse_kv_pairs(text)
    for k in ("L3", "lvl", "busy", "ok", "err", "rc", "th", "icl", "rb", "bnc", "pk", "pkb", "slp", "wzc"):
        if k in kv:
            res[k] = kv[k]
    m = re.search(r"zc=(\d+)/(\d+)", text)
    if m:
        res["ufs_zc_ops"] = int(m.group(1))
        res["ufs_slots"] = int(m.group(2))
    m = re.search(r"irq=(\d+)/(\d+)", text)
    if m:
        res["ufs_irq_mode"] = int(m.group(1))
        res["ufs_irq_count"] = int(m.group(2))
    return res


def parse_fps_output(text: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for line in text.splitlines():
        line = line.strip()
        if "FRAMETIME" in line or "avg=" in line or "p50=" in line:
            kv = parse_kv_pairs(line)
            for k in ("n", "avg", "p50", "p95", "p99", "max", "idle"):
                if k in kv and isinstance(kv[k], (int, float)):
                    out[f"ft_{k}"] = kv[k]
            m = re.search(r">16\.7(?:ms)?=(\d+)", line)
            if m:
                out["gt_16_7ms"] = int(m.group(1))
            m = re.search(r">33\.3(?:ms)?=(\d+)", line)
            if m:
                out["gt_33_3ms"] = int(m.group(1))
            m = re.search(r">50(?:\.0)?(?:ms)?=(\d+)", line)
            if m:
                out["gt_50ms"] = int(m.group(1))
            m = re.search(r"avg_fps=([0-9.]+)", line)
            if m:
                out["avg_fps"] = float(m.group(1))
    return out


def parse_prof_output(text: str) -> dict[str, Any]:
    """Parse structured `PROF_*` lines emitted by COM4 `prof` command."""
    out: dict[str, Any] = {}
    for raw in text.splitlines():
        line = sanitize_text(raw.strip())
        if not line or line.startswith("=== END"):
            continue
        parts = line.split(None, 1)
        tag = parts[0]
        if tag.startswith("PROF_") and len(parts) == 2:
            out[tag.lower()] = parse_kv_pairs(parts[1])
    return out


def parse_batt_output(text: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for line in text.splitlines():
        if line.startswith("BATT_FG"):
            kv = parse_kv_pairs(line)
            for k in ("m_ok", "m_mv", "m_ma", "m_soc", "m_t"):
                if k in kv:
                    out[k] = kv[k]
    return out


def parse_gpu_output(text: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for line in text.splitlines():
        s = sanitize_text(line.strip())
        if s.startswith("GPU_REC"):
            out["gpu_rec"] = parse_kv_pairs(s)
        elif s.startswith("GPU_DCVS") or s.startswith("DCVS"):
            out["gpu_dcvs"] = parse_kv_pairs(s)
        elif s.startswith("BO_MEM") or s.startswith("BO_METH") or s.startswith("IMP_MEM"):
            tag = s.split(None, 1)[0].lower()
            out[tag] = parse_kv_pairs(s)
    return out


def parse_ufs_output(text: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("UFS_ASYNC"):
            out["ufs_async"] = parse_kv_pairs(s)
        elif s.startswith("UFS_LINK"):
            out["ufs_link"] = parse_kv_pairs(s)
        elif s.startswith("UFS "):
            out["ufs_base"] = parse_kv_pairs(s)
    return out


def parse_venus_output(text: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("VENUS"):
            kv = parse_kv_pairs(s)
            out.update(kv)
    return out


def parse_wifi_output(text: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for line in text.splitlines():
        s = sanitize_text(line.strip())
        if s.startswith("WIFI_SCAN") or s.startswith("WIFI_NET") or s.startswith("WIFI "):
            tag = s.split(None, 1)[0].lower()
            out[tag] = parse_kv_pairs(s)
    return out


def compute_deltas(first: dict[str, Any], last: dict[str, Any]) -> dict[str, Any]:
    """Compute numeric deltas across nested telemetry dicts for a capture window."""
    deltas: dict[str, Any] = {}
    for key in sorted(set(first.keys()) & set(last.keys())):
        a, b = first[key], last[key]
        if isinstance(a, dict) and isinstance(b, dict):
            sub = compute_deltas(a, b)
            if sub:
                deltas[key] = sub
        elif isinstance(a, (int, float)) and isinstance(b, (int, float)) and not isinstance(a, bool):
            deltas[key] = round(b - a, 4) if isinstance(a, float) or isinstance(b, float) else (b - a)
    return deltas


def run_com4_command(cmd: str, timeout: float = 4.0) -> str:
    import enuma_autotest  # local import so unit tests run without COM4

    return enuma_autotest.run_text_command(cmd, timeout=timeout)


def collect_snapshot(exec_cmd: Callable[[str], str], include_extended: bool = True) -> dict[str, Any]:
    ts = time.time()
    snap: dict[str, Any] = {"timestamp": ts}
    snap["status"] = parse_status_line(exec_cmd("status"))
    snap["batt"] = parse_batt_output(exec_cmd("batt"))
    snap["fps"] = parse_fps_output(exec_cmd("fps"))
    if include_extended:
        snap["ufs"] = parse_ufs_output(exec_cmd("ufs"))
        snap["gpu"] = parse_gpu_output(exec_cmd("gpu"))
        snap["venus"] = parse_venus_output(exec_cmd("venus"))
        snap["wifi"] = parse_wifi_output(exec_cmd("wifi"))
        prof_raw = exec_cmd("prof")
        if "PROF_" in prof_raw:
            snap["prof"] = parse_prof_output(prof_raw)
    return snap


def format_comparison_markdown(pre: dict[str, Any], post: dict[str, Any]) -> str:
    lines = [
        "| Metric | Pre-Wave-1 | Post-Wave-1 | Delta |",
        "| --- | --- | --- | --- |",
    ]
    pre_f = pre.get("last", {}).get("fps", {})
    post_f = post.get("last", {}).get("fps", {})
    for key in ("avg_fps", "ft_p50", "ft_p95", "ft_p99", "gt_16_7ms", "gt_33_3ms", "gt_50ms"):
        pv, qv = pre_f.get(key), post_f.get(key)
        if pv is not None or qv is not None:
            d = round(qv - pv, 2) if isinstance(pv, (int, float)) and isinstance(qv, (int, float)) else "n/a"
            lines.append(f"| `fps.{key}` | `{pv}` | `{qv}` | `{d}` |")
    pre_b = pre.get("last", {}).get("batt", {})
    post_b = post.get("last", {}).get("batt", {})
    if "m_ma" in pre_b or "m_ma" in post_b:
        pv, qv = pre_b.get("m_ma"), post_b.get("m_ma")
        d = (qv - pv) if isinstance(pv, int) and isinstance(qv, int) else "n/a"
        lines.append(f"| `batt.m_ma` | `{pv}` | `{qv}` | `{d}` |")
    pre_d = pre.get("deltas", {})
    post_d = post.get("deltas", {})
    for path in (
        ("prof", "prof_venus", "civac_calls"),
        ("prof", "prof_venus", "civac_bytes"),
        ("prof", "prof_cs4k", "read_ticks"),
        ("prof", "prof_cs4k", "hash_ticks"),
        ("prof", "prof_cs4k", "cache_hits"),
        ("prof", "prof_cs4k", "cache_misses"),
        ("prof", "prof_wifi", "scan_throttled"),
        ("prof", "prof_ddr", "boost_votes"),
        ("ufs", "ufs_async", "r"),
        ("ufs", "ufs_async", "w"),
    ):
        def _dig(d: dict[str, Any], keys: tuple[str, ...]) -> Any:
            cur: Any = d
            for k in keys:
                if not isinstance(cur, dict) or k not in cur:
                    return None
                cur = cur[k]
            return cur
        pv, qv = _dig(pre_d, path), _dig(post_d, path)
        if pv is not None or qv is not None:
            d = (qv - pv) if isinstance(pv, (int, float)) and isinstance(qv, (int, float)) else "n/a"
            lines.append(f"| `delta.{'.'.join(path)}` | `{pv}` | `{qv}` | `{d}` |")
    return "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="UniXNU-enuma 4-layer continuous profiler")
    parser.add_argument("--label", default="capture", help="Scenario label")
    parser.add_argument("--duration", type=float, default=15.0, help="Capture duration in seconds")
    parser.add_argument("--interval", type=float, default=2.0, help="Polling interval in seconds")
    parser.add_argument("--output", type=Path, required=True, help="Output JSON path (local scratch)")
    parser.add_argument("--compare", type=Path, default=None, help="Optional baseline JSON to compare against")
    parser.add_argument("--reset-fps", action="store_true", help="Send fps-reset before starting")
    parser.add_argument("--lite", action="store_true", help="Poll only status/batt/fps for minimal overhead")
    args = parser.parse_args(argv)

    if args.reset_fps:
        try:
            run_com4_command("fps-reset")
        except Exception:
            pass

    samples: list[dict[str, Any]] = []
    start = time.monotonic()
    while True:
        snap = collect_snapshot(run_com4_command, include_extended=not args.lite)
        snap["elapsed_s"] = round(time.monotonic() - start, 3)
        samples.append(snap)
        if time.monotonic() - start >= args.duration:
            break
        time.sleep(max(0.2, args.interval))

    result = {
        "label": args.label,
        "duration_s": round(time.monotonic() - start, 3),
        "sample_count": len(samples),
        "first": samples[0],
        "last": samples[-1],
        "deltas": compute_deltas(samples[0], samples[-1]),
        "samples": samples,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(f"Wrote {args.output} ({len(samples)} samples, {result['duration_s']}s)")

    if args.compare and args.compare.exists():
        pre = json.loads(args.compare.read_text(encoding="utf-8"))
        print(format_comparison_markdown(pre, result))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
