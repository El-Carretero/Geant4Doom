"""Run DEMO3 through the RV32 GST runner and record frame timing."""
import argparse
import csv
import hashlib
import json
from math import ceil
import os
from pathlib import Path
import signal
from statistics import median
import subprocess

MODES = {
    "gst-direct": ("gst", "direct"),
    "gst-candidate-direct": ("gst-candidate", "direct"),
    "gst-page": ("gst", "page"),
    "gst-candidate-page": ("gst-candidate", "page"),
    "interpreter-direct": ("interpreter", "direct"),
}
WARMUP_TIC = 70
TIC_RATE = 35
TRACE_FIELDS = ("frame", "gametic", "instructions", "virtual_ms", "fnv64", "keys")
REPORT_FIELDS = (
    "wall_seconds", "first_rendered_seconds", "frames", "instructions",
    "last_gametic", "final_frame_fnv64", "frame_sequence_fnv64",
    "instruction_page_reads", "gst_add_sub_operations", "gst_nand_evaluations",
    "gst_candidates", "gst_expanded_operations", "gst_flipped", "gst_invalid",
)


def percentile(gaps, fraction):
    return sorted(gaps)[ceil(len(gaps) * fraction) - 1]


def measure_frame_timing(rows):
    active = [(float(row["wall_seconds"]), int(row["gametic"])) for row in rows
              if int(row["gametic"]) >= WARMUP_TIC]
    if len(active) < 2:
        raise ValueError("DEMO3 did not produce enough frames after warmup")
    elapsed = active[-1][0] - active[0][0]
    gaps = [(current[0] - previous[0]) * 1000
            for previous, current in zip(active, active[1:])]
    return {
        "frame_rate": len(gaps) / elapsed,
        "tic_rate": (active[-1][1] - active[0][1]) / elapsed,
        "frame_p95_ms": percentile(gaps, 0.95),
        "frame_p99_ms": percentile(gaps, 0.99),
        "frame_max_ms": max(gaps),
        "frame_gaps_over_two_tics": sum(gap > 2000 / TIC_RATE for gap in gaps),
    }


def run_case(args, name, trial):
    cpu, fetch = MODES[name]
    run_dir = args.out / f"{trial:02d}-{name}"
    run_dir.mkdir()
    print(f"Running {run_dir.name}", flush=True)
    command = [
        str(args.runner), "--elf", str(args.elf), "--wad", str(args.wad),
        "--cpu", cpu, "--fetch", fetch, "--gst-rays", "2048",
        "--gst-seed", "73531", "--ram-mib", "32", "--metrics", "frames.csv",
        "--report", "run.json",
    ]
    if args.core is not None:
        command[:0] = ["taskset", "-c", str(args.core)]
    if args.realtime:
        command += ["--realtime", "--frame", "frame.ppm", "--first-frame", "first.ppm"]
    command += ["--", "-playdemo", "DEMO3"]
    with (run_dir / "engine.log").open("w") as engine_log:
        if args.viewer is None:
            subprocess.run(command, cwd=run_dir, stdout=engine_log,
                           stderr=subprocess.STDOUT, timeout=180, check=True)
        else:
            env = dict(os.environ, G4DOOM_DISPLAY_MODE="crt")
            with (run_dir / "crt.log").open("w") as crt_log:
                viewer = subprocess.Popen([str(args.viewer), "--frame", "frame.ppm"],
                                          cwd=run_dir, env=env, stdout=crt_log,
                                          stderr=subprocess.STDOUT, start_new_session=True)
                try:
                    subprocess.run(command, cwd=run_dir, stdout=engine_log,
                                   stderr=subprocess.STDOUT, timeout=180, check=True)
                    if viewer.poll() is not None:
                        raise RuntimeError(f"CRT viewer exited early. See {run_dir / 'crt.log'}")
                finally:
                    try:
                        os.killpg(viewer.pid, signal.SIGTERM)
                    except ProcessLookupError:
                        pass
                    try:
                        viewer.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        os.killpg(viewer.pid, signal.SIGKILL)
                        viewer.wait()
            if "CRT_FRAME " not in (run_dir / "crt.log").read_text(errors="replace"):
                raise RuntimeError(f"CRT viewer did not paint a frame. See {run_dir / 'crt.log'}")
    report = json.loads((run_dir / "run.json").read_text())
    with (run_dir / "frames.csv").open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    if report["reason"] != "guest_exit" or report["guest_status"] or report["frames"] != len(rows):
        raise RuntimeError(f"DEMO3 did not finish normally. See {run_dir / 'run.json'}")
    if not rows or (fetch == "page") != (report["instruction_page_reads"] > 0):
        raise RuntimeError(f"Missing frame output or unexpected page count in {run_dir}")
    record = {field: report[field] for field in REPORT_FIELDS}
    if args.realtime:
        record.update(measure_frame_timing(rows))
    trace = [tuple(row[key] for key in TRACE_FIELDS) for row in rows]
    return record, trace


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("runner", "elf", "wad", "out"):
        parser.add_argument(f"--{argument}", required=True, type=Path)
    parser.add_argument("--realtime", action="store_true", help="use the 35-tic/s game clock")
    parser.add_argument("--viewer", type=Path, help="Geant4 CRT executable for a real-time run")
    parser.add_argument("--core", type=int, help="Linux CPU number for runner affinity")
    parser.add_argument("--repeats", type=int, default=2)
    parser.add_argument("--mode", choices=MODES, action="append", help="repeat to select modes")
    args = parser.parse_args()
    if args.repeats < 1 or (args.core is not None and args.core < 0):
        parser.error("repeats must be positive and core must be nonnegative")
    if args.viewer and not args.realtime:
        parser.error("--viewer requires --realtime")
    for name in ("runner", "elf", "wad", "out", "viewer"):
        if path := getattr(args, name):
            setattr(args, name, path.resolve())
    modes = args.mode or list(MODES)[:4 if args.realtime else len(MODES)]
    if len(set(modes)) != len(modes):
        parser.error("each mode may be selected once")
    args.out.mkdir(parents=True)
    results = {name: [] for name in modes}
    reference = None
    for trial in range(1, args.repeats + 1):
        order = modes if trial % 2 else reversed(modes)
        for name in order:
            row, trace = run_case(args, name, trial)
            if not args.realtime:
                if reference is None:
                    reference = trace
                if trace != reference:
                    raise RuntimeError(f"{name} trial {trial} differs from the reference frame trace")
            results[name].append(row)
            print(f"  {row['wall_seconds']:.3f} s, {row['frames']} frames", flush=True)
    summary = {
        "clock": "realtime" if args.realtime else "virtual",
        "viewer": args.viewer is not None,
        "core": args.core,
        "guest_elf_sha256": hashlib.sha256(args.elf.read_bytes()).hexdigest(),
        "iwad_sha256": hashlib.sha256(args.wad.read_bytes()).hexdigest(),
        "results": results,
        "median_wall_seconds": {name: median(r["wall_seconds"] for r in trials)
                                for name, trials in results.items()},
    }
    (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(args.out / "summary.json", flush=True)


if __name__ == "__main__":
    main()

