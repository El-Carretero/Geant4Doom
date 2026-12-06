# Geant4 RGB Doom

DoomGeneric runs the game and supplies three video signals. Geant4 tracks the corresponding particles through a vacuum and scores their intersections with the virtual screen. The default mode builds a lookup table of these intersections at startup and reuses them for each frame. The window paints the resulting RGB hit map. This build runs silently.

## RV32 GST runner

The [RV32 GST runner and DEMO3 benchmark](docs/rv32-gst-benchmark.md) run the guest through a simulated RV32 core with GST ADD/SUB fault sampling and optional 4 KiB instruction-page reads. The guide covers the headless and Geant4 CRT builds and links to the measured results.

## Particle display

Tilted CRT gameplay from a development build.

https://github.com/user-attachments/assets/1192c538-9ded-4716-8e80-214da54b4eee

| Display channel | Particle | Source energy |
| --- | --- | --- |
| Red | Electron | 18 keV |
| Green | Positron | 18 keV |
| Blue | Gamma photon | 511 keV |

**"The door requires a blue keycard. Drawing the keycard requires 511 keV gamma rays."**

The source is 100 mm from the 160 × 120 mm screen. A 320 × 200 raster sets the launch directions and track weights. Geant4 bends the charged tracks in a 0.5 mT field parallel to the tube axis. Launch angles are calibrated for their opposite curvatures. The gamma tracks travel straight. The modeled detector assigns each particle species to one RGB channel and uses its weight for brightness. The detector has ideal species selectivity and absorption.

Press F2 to open or hide the command console. Use `/doom/display/status` to inspect hit and emission counts for each channel. `/doom/display/beam false` blacks out the screen while the game keeps running. `/doom/display/beam true` resumes the scan.

## Play

Run `./run.sh` in a graphical Linux session. It opens Doom shareware v1.9 at E1M1 when `data/doom1.wad` is installed. It otherwise starts Freedoom Phase 1 at E1M1. Use `./run.sh --freedoom` to choose Freedoom explicitly. Focus the game pane and press F8 to capture the pointer during play.

| Input | Action |
| --- | --- |
| WASD | Move and strafe |
| Left and right arrows or horizontal mouse movement | Turn |
| Left mouse button or Ctrl | Fire |
| Hold right mouse button | Reposition the pointer without turning |
| E or Space | Open, interact |
| Shift | Run |
| Tab | Automap |
| 1–7 | Select weapon |
| Esc | Open or close the game menu |
| F2 | Geant4 command console |
| F7 | CRT beam focus presets **"The Focus"** |
| F8 | Capture relative mouse motion |
| Shift+F8 | Capture desktop cursor motion |
| F9 | Release the pointer |
| F11 | Toggle fullscreen |

Horizontal mouse motion turns the player. On X11, relative capture reads XInput 2.2 motion and keeps turning while the mouse moves even when the desktop cursor reaches an edge. For Chrome Remote Desktop, enable **Relative mouse mode** in the browser's session options before capturing with F8. Use F9 before switching the browser back to absolute input. If relative input is unavailable, Shift+F8 reads absolute cursor motion. Hold the right mouse button to reposition the cursor without turning. The Doom menu pauses capture and restores it on close if capture was enabled. Opening the Geant4 console or CRT focus menu, or switching away from the game pane, releases the pointer until you capture it again.

For another IWAD you already own, run `./run.sh -iwad /absolute/path/to/game.wad`.

### Geant4 command line

```text
/doom/play forward 20
/doom/play turn-right 12
/doom/play fire 25
/doom/play use 2
/doom/status
```

Actions queue in order. Use `forward`, `back`, `strafe-left`, `strafe-right`, `turn-left`, `turn-right`, `fire` or `use`. The optional duration is measured in Doom input tics, with 12 by default and a range of 1–350. `/doom/stop` clears the queue and releases the current command. `/doom/status` reads the current map, position, heading, health, bullets and kills from the running game. It reports the state at the time you enter it. Geant4 macros can queue actions with `/control/execute`.

## Display modes

| `G4DOOM_DISPLAY_MODE` | Transport and display |
| --- | --- |
| `lut` | Trace all 192,000 source pixel/channel pairs at startup. Apply the calibrated hits and the current RGB intensities on each game frame. |
| `crt` (default) | Distribute drive over the finite beam spot using the calibrated steering directions, then display at Doom tic cadence. |
| `lut-paced` | Apply the same local LUT and schedule each Qt wake-up at the next Doom tic. |
| `direct` | Rerun Geant4 transport for each frame. |
| `lut-worker` | Calibrate and apply the LUT in a separate process. Keep at most one pending video frame. |
| `direct-worker` | Run per-frame Geant4 transport in a separate process with the same bounded queue. |

The table belongs to the geometry, energies, launch directions and field of its Geant4 run. Its entries include missed trajectories. The display adds intensities with saturation when multiple tracks hit the same channel and pixel. This model tracks particles in vacuum and applies an ideal detector response that is linear below saturation.

Run `G4DOOM_DISPLAY_MODE=direct ./run.sh` to play while transporting the particles for each frame.

## CRT focus

The original display traces each aimed direction in Geant4. CRT mode distributes a source pixel's brightness over adjacent aiming directions before applying that transport mapping. Overlapping beams with the same direction share one weight. A separable Gaussian profile supplies three weights per axis by integrating over each destination cell and normalizing the retained weights. Rays outside the raster aperture contribute no brightness. The in-game focus menu adjusts the weights and reuses the calibrated hit lookup.

Press F7 in CRT mode to open the beam focus menu, then choose a preset with 1–6 or the mouse. The default is preset 4. The vertical sigma is 0.8 × the horizontal sigma.

| Key | Preset | Horizontal σ (pixel) |
| --- | --- | ---: |
| 1 | Sharp | 0.00 |
| 2 | Very light | 0.30 |
| 3 | Light | 0.36 |
| 4 | Classic (default) | 0.43 |
| 5 | Soft | 0.53 |
| 6 | Wide | 0.65 |

Run `G4DOOM_CRT_SPOT_SIGMA=0.55 ./run.sh` to start with a custom width. Custom values range from 0 to 0.65 pixel. Select a preset during play to replace that value. The horizontal and vertical raster pitches are 0.50 and 0.60 mm, respectively.

## Frame processing

DoomGeneric writes its native 320 × 200 framebuffer directly. The display converts those pixels to the beam raster and reuses the local Geant4 exposure until Qt copies it into its backing image. Qt clears the letterbox bars and paints the opaque game image over the viewport.

## Benchmark

Build the application and run the benchmark in a fixed Xvfb display. It uses the installed Doom Shareware IWAD when present and Freedoom otherwise. Use `--iwad PATH` to select one explicitly.

```bash
GEANT4_PREFIX=/path/to/geant4 xvfb-run -a -s "-screen 0 1280x960x24" python3 benchmark.py results
```

The benchmark runs E1M1 with the same scripted movement, turns and fire commands at the same game tics. It measures each mode for 30 seconds in three interleaved repeats. Test configurations and save directories are temporary. The benchmark records the first completed Qt paint for each new tic. A turn probe measures the interval from its scheduled game tic to the first paint showing that tic or a later one. The numbers measure painting on the server and exclude keyboard hardware, monitor scanout and remote desktop latency.

| Points | Measure |
| --- | --- |
| 60 | Fraction of the 35 target tics per second painted by the scheduled time plus 50 ms |
| 25 | `min(1, 60 ms / p95 turn-probe latency)` |
| 15 | `min(1, 50 ms / p99 gap between new painted tics)` |

The score requires a 320 × 200 raster and exact agreement with direct Geant4 for all verification cases. The verification compares screen RGB bytes, particle emissions and screen hits using test patterns and an E1M1 raster, with fresh calibration at 0.50 mT and 0.65 mT. `results/summary.json` contains the median scores and the verification cases. Per-run JSON files contain frame timestamps, probe latency, startup calibration time and server load averages. A missing latency is recorded as null when a probe does not reach a painted frame within the trial.

The previous CRT benchmark compared the point beam and the default CRT spot. Reproduce it by adding `--modes lut-paced crt` to the benchmark command. The verification covers both sharp and finite beams at 0.50 and 0.65 mT. The finite-spot impulse check also records its 3×3 response.

## Test build

`test-results.json` records the Linux/X11 E1M1 smoke tests, CRT checks and instrumented runs for this source snapshot. The patches replace the plane-edge sentinel indexing and keep wall angles within the tangent lookup table.

Build and run the CRT checks with the commands above. To check an instrumented build, configure a separate build directory with the same Geant4 prefix and these flags:

```sh
sanitizers='-fsanitize=address,bounds -fno-sanitize-recover=bounds'
cmake -S . -B build-sanitized -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_PREFIX_PATH=/path/to/geant4 \
  -DCMAKE_C_FLAGS="$sanitizers" -DCMAKE_CXX_FLAGS="$sanitizers" \
  -DCMAKE_EXE_LINKER_FLAGS="$sanitizers"
cmake --build build-sanitized --parallel
```

Set up the Geant4 runtime libraries and datasets as described by your Geant4 installation. Run the instrumented executable under Xvfb from a temporary directory with `G4DOOM_BENCH_SECONDS=15`, `G4DOOM_BENCH_FILE=/path/to/results.json` and arguments `-nosound -iwad /path/to/freedoom1.wad -warp 1 1 -skill 2`. The recorded tests set `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1`.

## Build

Requires a Linux C/C++ toolchain, CMake, Qt 6 Widgets, X11 and XInput development libraries (libx11-dev and libxi-dev on Debian/Ubuntu), and a Qt-enabled Geant4 11.4 installation.

1. Install `curl`, `tar`, `patch` and Python 3, then run `bash fetch-dependencies.sh` to fetch the pinned DoomGeneric source and Freedoom IWAD and apply the renderer bounds fixes. To install Doom shareware v1.9 as the default campaign, also run `bash fetch-dependencies.sh --shareware`. This verifies the original id Software archive and extracts the WAD directly.
2. Configure with `cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/geant4`. Set `CC` and `CXX` when using a Geant4 prefix with its own toolchain.
3. Run `cmake --build build --parallel`.
4. Run `GEANT4_PREFIX=/path/to/geant4 bash run.sh`.

The adapter is GPL-2.0-or-later. See `LICENSE` for the GPL version 2 text. DoomGeneric and its copyright notices are fetched from the pinned upstream commit. Freedoom's license accompanies its locally downloaded IWAD in `data/freedoom-LICENSE.txt`.

This product includes software developed by Members of the Geant4 Collaboration (https://geant4.web.cern.ch/).

**Get outta here and go back to your boring programs.**
