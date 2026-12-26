#!/usr/bin/env python3
"""Analyze fzero-gx-pc performance CSV logs for FPS, input lag, and frametime spikes."""

import argparse
import csv
import math
import os
import sys
from pathlib import Path


def find_latest_log() -> Path | None:
    home = Path.home()
    candidates: list[Path] = []
    xdg_data = os.environ.get("XDG_DATA_HOME")
    search_dirs = [
        home / ".var/app/io.github.fzerogx.FZeroGXPC/data/fzero-gx-pc/logs",
        (Path(xdg_data) / "fzero-gx-pc/logs") if xdg_data else (home / ".local/share/fzero-gx-pc/logs"),
    ]
    for d in search_dirs:
        if d.is_dir():
            candidates.extend(d.glob("perf_*.csv"))
    if not candidates:
        return None
    return max(candidates, key=lambda p: p.stat().st_mtime)


def percentile(sorted_vals: list[float], p: float) -> float:
    if not sorted_vals:
        return 0.0
    idx = max(0, min(len(sorted_vals) - 1, math.ceil(p * len(sorted_vals)) - 1))
    return sorted_vals[idx]


def classify_spike(row: dict[str, float]) -> str:
    stages = [
        ("GAME_CPU", row["sim_ms"]),
        ("GPU_OR_VSYNC_WAIT", row["render_wait_ms"]),
        ("VK_RECORD_SUBMIT", row["render_record_ms"]),
        ("PRESENT", row["present_ms"]),
        ("INPUT_POLL", row["input_poll_ms"]),
    ]
    top_name, top_val = max(stages, key=lambda kv: kv[1])
    accounted = sum(v for _, v in stages)
    if row["frame_ms"] - accounted > max(top_val, 8.0):
        return "OS_SCHEDULER_OR_SLEEP"
    return top_name


def analyze(csv_path: Path, top_n: int, spike_override: float | None) -> int:
    meta_lines: list[str] = []
    rows: list[dict[str, float]] = []
    spike_ms = 25.0

    with csv_path.open("r", encoding="utf-8") as f:
        data_lines: list[str] = []
        for raw in f:
            if raw.startswith("#"):
                meta_lines.append(raw.strip())
                if "spike_ms=" in raw:
                    try:
                        spike_ms = float(raw.split("spike_ms=")[1].split()[0])
                    except ValueError:
                        pass
            elif raw.strip():
                data_lines.append(raw)

    if spike_override is not None:
        spike_ms = spike_override

    reader = csv.DictReader(data_lines)
    for r in reader:
        try:
            rows.append({
                "frame_idx": float(r["frame_idx"]),
                "elapsed_s": float(r["elapsed_s"]),
                "game_frame": float(r["game_frame"]),
                "mode": float(r["mode"]),
                "submode": float(r["submode"]),
                "is_interp": float(r["is_interp"]),
                "frame_ms": float(r["frame_ms"]),
                "sim_ms": float(r["sim_ms"]),
                "input_poll_ms": float(r["input_poll_ms"]),
                "render_wait_ms": float(r["render_wait_ms"]),
                "render_record_ms": float(r["render_record_ms"]),
                "present_ms": float(r["present_ms"]),
                "input_to_present_ms": float(r["input_to_present_ms"]),
                "event_to_present_ms": float(r["event_to_present_ms"]),
                "gx_draws": float(r["gx_draws"]),
                "gx_verts": float(r["gx_verts"]),
                "gx_efb_copies": float(r["gx_efb_copies"]),
            })
        except (KeyError, ValueError):
            continue

    if not rows:
        print(f"No frame samples found in {csv_path}")
        return 1

    n = len(rows)
    duration_s = rows[-1]["elapsed_s"] - rows[0]["elapsed_s"]
    frame_ms = sorted(r["frame_ms"] for r in rows)
    in_pres = sorted(r["input_to_present_ms"] for r in rows)
    ev_pres = sorted(r["event_to_present_ms"] for r in rows if r["event_to_present_ms"] >= 0.0)
    spikes = [r for r in rows if r["frame_ms"] >= spike_ms]
    interp_count = sum(1 for r in rows if r["is_interp"] > 0.5)

    avg_ms = sum(frame_ms) / n
    p50 = percentile(frame_ms, 0.50)
    p95 = percentile(frame_ms, 0.95)
    p99 = percentile(frame_ms, 0.99)
    p999 = percentile(frame_ms, 0.999)
    max_ms = frame_ms[-1]

    fps = lambda ms: (1000.0 / ms) if ms > 0.001 else 0.0

    print(f"Log: {csv_path}")
    for m in meta_lines:
        if not m.startswith("# SUMMARY"):
            print(f"  {m}")
    print(f"\nOverview ({n} frames, {duration_s:.1f}s, {interp_count} interpolated):")
    print(f"  FPS:        avg {fps(avg_ms):.1f} | 1% low {fps(p99):.1f} | 0.1% low {fps(p999):.1f}")
    print(f"  Frametime:  avg {avg_ms:.2f} ms | P50 {p50:.2f} | P95 {p95:.2f} | P99 {p99:.2f} | max {max_ms:.2f} ms")
    print(f"  Spikes:     {len(spikes)} frames >= {spike_ms:.1f} ms ({100.0 * len(spikes) / n:.2f}%)")
    print(
        f"  Stages avg: sim {sum(r['sim_ms'] for r in rows)/n:.2f} ms | "
        f"poll {sum(r['input_poll_ms'] for r in rows)/n:.2f} ms | "
        f"wait {sum(r['render_wait_ms'] for r in rows)/n:.2f} ms | "
        f"record {sum(r['render_record_ms'] for r in rows)/n:.2f} ms | "
        f"present {sum(r['present_ms'] for r in rows)/n:.2f} ms"
    )
    print(
        f"  Input lag:  Input->Present avg {sum(in_pres)/n:.2f} ms "
        f"(P99 {percentile(in_pres, 0.99):.2f} ms, max {in_pres[-1]:.2f} ms)"
    )
    if ev_pres:
        print(
            f"              Event->Present avg {sum(ev_pres)/len(ev_pres):.2f} ms "
            f"(P99 {percentile(ev_pres, 0.99):.2f} ms, max {ev_pres[-1]:.2f} ms, n={len(ev_pres)})"
        )
    else:
        print("              Event->Present: no discrete input events recorded")

    if spikes:
        worst = sorted(spikes, key=lambda r: r["frame_ms"], reverse=True)[:top_n]
        print(f"\nTop {len(worst)} Frametime Spikes (>= {spike_ms:.1f} ms):")
        print("  frame    time_s  mode/sub  frame_ms  sim_ms  wait_ms  rec_ms  pres_ms  draws  efb  cause")
        for r in worst:
            print(
                f"  {int(r['frame_idx']):6d}  {r['elapsed_s']:7.2f}  "
                f"{int(r['mode']):4d}/{int(r['submode']):<4d}  "
                f"{r['frame_ms']:8.2f}  {r['sim_ms']:6.2f}  {r['render_wait_ms']:7.2f}  "
                f"{r['render_record_ms']:6.2f}  {r['present_ms']:7.2f}  "
                f"{int(r['gx_draws']):5d}  {int(r['gx_efb_copies']):3d}  {classify_spike(r)}"
            )
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Analyze fzero-gx-pc performance CSV logs.")
    parser.add_argument("csv_path", nargs="?", help="Path to perf_*.csv (default: latest Flatpak/native log)")
    parser.add_argument("--top", type=int, default=10, help="Number of worst spikes to display (default: 10)")
    parser.add_argument("--spike-ms", type=float, default=None, help="Override spike threshold (ms)")
    args = parser.parse_args()

    path = Path(args.csv_path) if args.csv_path else find_latest_log()
    if path is None or not path.is_file():
        print("No performance CSV log found. Enable logging in Video tab or pass --perf-log.", file=sys.stderr)
        return 1
    return analyze(path, args.top, args.spike_ms)


if __name__ == "__main__":
    raise SystemExit(main())
