#!/usr/bin/env python3
"""Render a single FastBoot Firecracker launch as a phase timeline."""

import argparse
import json
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("result", type=Path, help="fastboot fc-prof JSON result")
    parser.add_argument("--run", type=int, default=1, help="one-based run number (default: 1)")
    parser.add_argument("--out", type=Path, help="output image (default: RESULT.timeline.png)")
    args = parser.parse_args()

    result = json.loads(args.result.read_text())
    if result.get("kind") != "firecracker_cold_start":
        parser.error("result must be a Firecracker profile JSON file")
    if args.run < 1 or args.run > len(result.get("runs", [])):
        parser.error(f"run must be between 1 and {len(result.get('runs', []))}")

    run = result["runs"][args.run - 1]
    phases = run["phases"]
    if not phases:
        parser.error("selected run has no phase spans")
    output = args.out or args.result.with_name(args.result.stem + ".timeline.png")
    rows = list(reversed(phases))
    timeline_end_ms = max(phase["end_ns"] for phase in phases) / 1_000_000
    figure, axis = plt.subplots(figsize=(12, max(3.0, 0.62 * len(rows) + 1.6)))
    for row, phase in enumerate(rows):
        start_ms = phase["start_ns"] / 1_000_000
        end_ms = phase["end_ns"] / 1_000_000
        duration_ms = end_ms - start_ms
        width = max(duration_ms, 0.03)
        axis.barh(row, width, left=start_ms, height=0.58, color="#2878b5", alpha=0.88)
        axis.text(start_ms + width, row, f"  {duration_ms:.3f} ms", va="center", fontsize=9)

    total_ms = run["total_ns"] / 1_000_000
    axis.set_yticks(range(len(rows)), [phase["name"] for phase in rows])
    axis.set_xlim(left=0, right=max(timeline_end_ms * 1.08, 0.1))
    axis.set_xlabel("Time from launcher entry (ms)")
    axis.set_title(f"FastBoot launch {args.run}: {total_ms:.3f} ms to {result['ready_phase']}")
    axis.grid(axis="x", color="#d9e1e8", linewidth=0.8)
    axis.set_axisbelow(True)
    figure.tight_layout()
    output.parent.mkdir(parents=True, exist_ok=True)
    figure.savefig(output, dpi=160)
    print(output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
