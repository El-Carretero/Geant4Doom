#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the native-resolution E1M1 benchmark in a fixed Xvfb desktop."""
import argparse
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent
MODES = ("direct", "lut", "lut-worker")
ALL_MODES = (*MODES, "lut-paced", "crt")
METRICS = ("raw_score", "displayed_fps", "on_time_tics", "input_p95_ms", "gap_p99_ms",
           "calibration_ms")

def run_logged(command, env, log, timeout, workdir=ROOT):
    with log.open("w") as output:
        subprocess.run(command, cwd=workdir, env=env, stdout=output,
                       stderr=subprocess.STDOUT, check=True, timeout=timeout)
    return log.read_text(errors="replace").splitlines()

def tagged(lines, prefix):
    return [line[len(prefix):] for line in lines if line.startswith(prefix)]

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--seconds", type=int, default=30)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--iwad", type=Path)
    parser.add_argument("--modes", nargs="+", choices=ALL_MODES, default=MODES)
    args = parser.parse_args()
    if not 3 <= args.seconds <= 300 or args.repeats < 1:
        parser.error("Use 3–300 seconds and at least one repeat.")
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    wad = ROOT / "data" / "doom1.wad"
    if args.iwad is not None:
        wad = args.iwad.resolve()
    elif not wad.is_file():
        wad = ROOT / "data" / "freedoom1.wad"
    if not wad.is_file():
        parser.error("Run fetch-dependencies.sh or pass an existing IWAD with --iwad.")

    prefix = Path(os.environ.get("GEANT4_PREFIX", str(Path.home() / "physics/geant4-root")))
    env = dict(os.environ, QT_QPA_PLATFORM="xcb", G4DOOM_BENCH_SECONDS=str(args.seconds))
    env["LD_LIBRARY_PATH"] = str(prefix / "lib") + ":" + env.get("LD_LIBRARY_PATH", "")
    data = sorted((prefix / "share/Geant4/data").glob("ENSDFSTATE*"))
    if data:
        env["G4ENSDFSTATEDATA"] = str(data[-1])
    spot_sigma = float(env.get("G4DOOM_CRT_SPOT_SIGMA") or "0.43")
    if not 0 <= spot_sigma <= 0.65:
        parser.error("G4DOOM_CRT_SPOT_SIGMA must be 0–0.65 pixels.")
    binary = str(ROOT / "build" / "g4-doom")
    modes = tuple(dict.fromkeys(args.modes))
    if not {"lut", "lut-paced", "crt"}.intersection(modes):
        parser.error("Include lut, lut-paced, or crt to capture the comparison raster.")
    runs = {mode: [] for mode in modes}
    load_start = os.getloadavg()
    with tempfile.TemporaryDirectory(prefix="g4-doom-bench-") as tmp:
        capture = Path(tmp) / "e1m1.rgb"
        for repeat in range(args.repeats):
            for offset in range(len(modes)):
                mode = modes[(repeat + offset) % len(modes)]
                name = f"{repeat + 1}-{mode}"
                config = Path(tmp) / name
                config.mkdir()
                result = out / f"{name}.json"
                child_env = dict(env, XDG_CONFIG_HOME=str(config), G4DOOM_DISPLAY_MODE=mode,
                                 G4DOOM_BENCH_FILE=str(result))
                if not capture.exists() and mode in ("lut", "lut-paced", "crt"):
                    child_env["G4DOOM_BENCH_CAPTURE"] = str(capture)
                else:
                    child_env.pop("G4DOOM_BENCH_CAPTURE", None)
                print(f"Running {name}", flush=True)
                loads = os.getloadavg()
                log = run_logged([binary, "-nosound", "-iwad", str(wad), "-warp", "1", "1", "-skill", "2"],
                                 child_env, out / f"{name}.log", args.seconds + 120, config)
                metrics = json.loads(result.read_text())
                if (metrics["episode"], metrics["map"], metrics["width"], metrics["height"]) != (1, 1, 320, 200):
                    raise RuntimeError(f"{name} did not run E1M1 at 320x200")
                calibrations = tagged(log, "DOOM_LUT_MS ")
                metrics["calibration_ms"] = float(calibrations[0]) if calibrations else None
                if mode != "direct" and not calibrations:
                    raise RuntimeError(f"{name} did not report a Geant4 calibration")
                metrics["load_average_start"] = loads
                result.write_text(json.dumps(metrics, indent=2) + "\n")
                runs[mode].append(metrics)
                print(f"  {metrics['raw_score']:.2f} points, {metrics['displayed_fps']:.2f} FPS", flush=True)

        verification = []
        spot_response = []
        profiles = [0.0, spot_sigma] if "crt" in modes and spot_sigma else [0.0]
        for sigma in profiles:
            for field in ("0.5", "0.65"):
                print(f"Validating byte identity at {field} mT with spot sigma {sigma}", flush=True)
                log = run_logged([binary, "--verify-display", field, str(capture), str(sigma)], env,
                                 out / f"verify-{field}-sigma-{sigma}.log", 120)
                verification += [json.loads(line) for line in tagged(log, "DOOM_VERIFY ")]
                spot_response += [json.loads(line) for line in tagged(log, "DOOM_SPOT ")]

    expected_cases = 12 * len(profiles) + sum(sigma >= .30 for sigma in profiles)
    validation_passed = (len(verification) == expected_cases and all(test["exact"] for test in verification)
                         and any(test["field_mT"] == 0.65 and test["changed_from_input"]
                                 for test in verification))
    summaries = {}
    for mode, results in runs.items():
        summary = {}
        for metric in METRICS:
            values = [run[metric] for run in results]
            median = statistics.median(float("inf") if value is None else value for value in values)
            summary[metric] = median if median != float("inf") else None
        summary["score"] = summary["raw_score"] if validation_passed else None
        summaries[mode] = summary
    report = {
        "seconds": args.seconds, "repeats": args.repeats,
        "system": platform.platform(), "cpu_count": os.cpu_count(), "load_average_start": load_start,
        "resolution": [320, 200], "iwad": wad.name, "map": "E1M1", "skill": 2,
        "presentation": "Server-local Qt paint completion on Xvfb",
        "verification_passed": validation_passed, "verification": verification, "medians": summaries,
        "crt_spot_sigma_pixels": spot_sigma if "crt" in modes else None, "spot_response": spot_response,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(summaries, indent=2), flush=True)
    return 0 if validation_passed else 1

if __name__ == "__main__":
    raise SystemExit(main())

