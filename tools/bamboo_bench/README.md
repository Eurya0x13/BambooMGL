<!-- Copyright (c) 2026 eurya0x13 -->

# Minecraft in-game FPS with BambooLauncher

Use the same Minecraft version, mods, render distance, resolution, world and
camera. For throughput, disable VSync and choose a frame cap above the expected
FPS. Keep capped play in a separate series. Do not compare runs with different
settings. Keep raw captures outside the repository.

## Bamboo Range 40 and Bamboo Flight

Use an isolated Python environment for the generator. Use the full map in
single-player Java Edition 1.20.1 and the separate flight map in 26.4.
Both include a data pack and enable commands. Build outside the checkout with unused output names.

```bash
python3 -m pip install nbtlib==2.0.4 numpy
python3 -B -m unittest discover -s tools/bamboo_bench
python3 tools/bamboo_bench/make_world.py /tmp/range.zip --catalog /tmp/scenes.json
python3 tools/bamboo_bench/make_world.py /tmp/flight.zip --flight-26 --catalog /tmp/flight.json
```

Extract the archive into an empty saves directory so the world has the path
`saves/BambooRange40/level.dat` or `saves/BambooFlight26/level.dat`.
Enter Bamboo Range 40. Walk to the end of a colored
lane. Step on emerald to advance a page or lapis to go back. Hold sneak for
half a second to return. Use `/trigger bm set 99` to return by command or
`/trigger bm set 18` to start gate 18 directly. A fresh trigger restores the
starting pose. Release movement keys and keep hands off the camera.

When deploying over adb, verify that Minecraft lists the world and loads it.
On Android, shell-owned files can match the expected hashes while remaining
unreadable to the game. If the destination inherits the shared app data group,
grant that group read and write access and directory traversal on the newly
extracted test world only.

| Page | Gate numbers in order |
| --- | --- |
| Overview | 01 empty horizon, 02 sunset city, 03 perforated glass, 04 forest, 05 armory, 06 particles, 07 light grid, 08 transit |
| Geometry | 09 opaque wall, 10 lattice, 11 leaves, 12 and 13 glass layers, 14 water tanks, 15 stairs, 16 canyon |
| Objects | 17 and 18 armor stands, 19 cows, 20 chests, 21 items, 22 text, 23 and 24 particles |
| Updates and weather | 25 local, 26 wide, 27 wide light, 28 rain, 29 noon, 30 midnight, 31 express, 32 rainy night with particles |
| Combined loads | 33 valley, 34 flight, 35 market, 36 rush, 37 clear, 38 rain, 39 snow, 40 dusk |

### Renderer coverage

Use `/trigger bm set 105` for the fifth page in 1.20.1. The standalone
26.4 edition starts at 33 and accepts 33, 34, 40 and 99 (return to 33).
Use the exact client version and rendering backend recorded for each series.
For a BambooMGL comparison verify the OpenGL backend and the mapped library.

| Workload | Controls and measurements |
| --- | --- |
| 33 static valley | Set 12 or 16 chunks, keep that value fixed, wait for uploads to settle and hold the view for 30 seconds. Compare render throughput and variance. Establish A/A noise before calling a small regression. |
| 34 flight | Same seed 1313, position and pitch. After 600 stationary ticks the spectator camera moves 1.5 blocks per tick for 800 ticks, then returns to 33. Compare frame-time P95, P99 and share above 25 ms. Correlate upload, deletion and fence waits with stalls. |
| 35 and 36 market | The same stands hold 96 or 192 each of chests, signs, banners, item frames and armored stands, plus 48 sheep. Inspect actual draws, program and texture switches, uniform updates and vertex uploads. Batching and culling affect the counts. |
| 37 to 39 overdraw | Use fancy leaves and all particles. Keep transparency settings identical. Twelve stained glass layers, water, foliage, two beacons, 13 campfires and 64 requested particles per tick share the same layout. Compare clear, rain and snowy biome precipitation. Check blending, texture updates and framebuffer traffic. |
| Sodium | Repeat 33 and 34 on the full map with a pinned Fabric and Sodium combination. Check the active renderer, multi-draw calls, region uploads, buffer storage and persistent mapping in a separate diagnostic trace. |
| Iris | Repeat 33, 40 and 34 with a pinned Sodium, Iris and shader pack preset. Record pack hash, shadow resolution and render scale. Measure first shader compilation separately from warm FPS. Inspect shadow passes, draw buffers, depth sampling and floating-point attachments. |

The shared valley extends beyond the 1200-block route. At 20 TPS the lead-in
lasts 30 seconds and flight lasts 40 seconds. Start a fresh pass after initial
chunk loading. Align samples by tick and position. A slow server stretches the
wall-clock duration. The default 15-second capture below covers only a segment.
For full passes retain the entire frame trace and exclude the teleport back.
The map supplies scene inputs. It cannot install mods, select driver extensions,
guarantee a draw count or measure GPU calls.

### Comparison matrix

- Compare 09, 10 and 11 with the same backdrop. Use 12 and 13 for 8 and
  48 translucent layers. Lock graphics quality because fast leaves can be opaque.
- Use 17, 05 and 18 for 48, 192 and 384 equipped stands on identical steps.
  Gate 19 has 144 cows with AI off. Compare 192 chests, 192 item displays and
  96 text displays separately. These are placed counts. Visibility and culling
  depend on the client.
- Use 23, 06 and 24 for 8, 32 and 128 particles requested per tick. Keep
  particle settings fixed. Particle paths and weather effects are randomized.
- Every ten ticks, 25 and 26 switch the material of 256 and 4096 blocks.
  Gate 27 adds lighting changes over the same 4096 blocks. Gate 07 toggles
  3072 lights. Include server tick delays in the run notes.
- Compare the same city in 29, 28, 02 and 30. Gate 32 combines effects.
- Gates 08 and 31 wait 100 ticks, then advance 0.2 and 0.4 blocks per tick
  for 1200 ticks before resetting. At 20 TPS a pass lasts 60 seconds after
  the five-second lead-in. Use the same tick window on every pass. Discard
  unsynchronized samples and windows crossing a reset.

Use eight chunks of render distance and five of simulation distance as a
starting profile for gates 01 to 32. Use the valley profile for 33, 34 and 40. Restore a fresh
copy per slot. Allow at least 40 ticks for scene setup, then wait for chunks,
weather and lighting to settle before timing static views. Hide the HUD.
For each gate merge its numbered catalog entry into the scenario below.
The catalog contains the entry pose, game version, workload and archive hash.
Record the actual route phase separately for moving shots. Keep each gate's
A/B/B/A results separate. Check a new slow result against an A/A repeat
before attributing the difference to the driver.

## Capture a scene

Use a debuggable validation APK built with the release profile,
BAMBOO_ANDROID_FRAME_BASELINE=system-egl and frame timeline off. Use a
file-backed DirectGLES library readable by run-as. Use a separate folder per
device and scene. Prepare a repeatable static view in a pre-generated world
with fixed weather and time. Restore the snapshot and camera, warm the caches
and wait for chunk loading to complete before each capture. Use separate series
for uncapped throughput and capped smoothness. Keep profiling off except for
the same Launcher capture trace in every run.

Create scene.json with the following fields. Replace the placeholders with the
SHA-256 of the world archive and of a fixed manifest covering Launcher source,
JDK, game files, mods, options, shaders and resource packs excluding the tested
library. The operator attests to these inputs, profile, cache state and camera.
Use the actual integer maxFps value from options.txt.

```json
{
  "workload": "static village",
  "world_archive_sha256": "<64 lowercase hex digits>",
  "stack_sha256": "<64 lowercase hex digits>",
  "game_version": "1.21.1",
  "player_position": [10, 72, 20],
  "camera": [90, 0],
  "resolution": [2400, 1080],
  "renderer": "DirectGLES",
  "profile": "release",
  "cache": "warm",
  "panel_hz": 120,
  "target_fps": 60,
  "vsync": false
}
```

With the game open, run once per slot in order, selecting the appropriate build
before each run. Set SERIES to a fresh output directory, SLOT to the slot name,
OPTIONS to an adb-readable options.txt on the device and PROCESSOR to the host
trace processor. Keep the phone on the same boot. The wrapper checks mapped
path, PID and hash before and after Launcher's 25 s warmup and 15 s capture.
When Android exposes a separate game SurfaceView, the wrapper selects its
BLAST layer. It uses the system-EGL presentation log to distinguish the
Minecraft render thread from Android's overlay thread. Ambiguous matches
invalidate the run. Check that logcat for the game PID includes both
BAMBOO_PRESENT_STATE and BAMBOO_DISPLAY_MODE. The report rejects missing
markers even if a trace contains enough swaps to calculate FPS.

```bash
python3 tools/bamboo_bench/android_capture.py ../BambooLauncher "$SERIES/$SLOT" \
    --serial "$ANDROID_SERIAL" --scenario scene.json --options "$OPTIONS" \
    --trace-processor "$PROCESSOR"
```

Use slots 01-A, 02-B, 03-B, 04-A in that order. For another block append
05-A, 06-B, 07-B, 08-A before reporting. A is the reference build and B the
candidate. Using the same library in both positions gives an A/A noise check.

```bash
python3 tools/bamboo_bench/baseline.py report "$SERIES" --launcher ../BambooLauncher
```

The headline compares Minecraft render FPS from the game's EGL swap intervals.
The report shows each side's median and the median of paired percentage changes.
Check each pair in report.json before drawing a conclusion. If signs disagree
or both runs hit the FPS cap, repeat with a more demanding scene.

The frame count is the number of render-thread swaps in the measured window.
The 1% low uses the slowest render intervals. Display FPS and P95/P99 display
intervals use actual SurfaceFlinger presentation timestamps. Review these for
stutter and panel limits. No synthetic workload contributes to the comparison.

The tool rejects changed conditions, trace loss, fallback paths, inconsistent
library hashes or windows, thermal warnings at the endpoints and battery
temperature spread above 2 °C. It writes report.json once per series.
