# EKA2L1 • PS Vita

**Experimental PS Vita port by [Lukemcpe](https://github.com/Lukemcpe)** · [По-русски](vita/README.ru.md) · [Build instructions](#build-the-vpk) · [Original EKA2L1 README](README.upstream.md)

This fork brings the [EKA2L1](https://github.com/EKA2L1/EKA2L1) ARM interpreter to PS Vita homebrew. **Demo 0.1** runs a small interactive ARMv4T program and calls two functions from the project's Symbian 8.1a test DLL. Commercial N-Gage games, SIS packages and arbitrary Symbian apps cannot run yet.

![The guest draws a ship over a sunset. The Vita front end shows the E32 DLL check, frame count and program counter.](vita/assets/demo.png)

*Frame captured from the ARM executable with simulated Vita system calls. Testing on a physical PS Vita is pending.*

## What the demo runs

- Dyncom executes ARM and Thumb code. The guest reads input, calls TickCount and draws a 208 × 176 image. The Vita front end scales it 3× and draws the diagnostics panel.
- At startup, the demo checks `E32Dll` and export 7 (`VibraSettings`) in the bundled [VibraCtrl DLL](src/patch/vibractrl). These two calls need no import resolution.
- An optional inspector reads the header of a local E32 file. Your file is never executed.

## Build the VPK

Use Linux or WSL with Git, CMake, Ninja and the hard-float [VitaSDK](https://vitasdk.org/). Set `VITASDK` to your SDK directory. The Vita target builds directly from this repository without downloading submodules or a phone ROM.

```sh
git clone --depth 1 https://github.com/Lukemcpe/EKA2L1-PSVITA.git
cd EKA2L1-PSVITA
export VITASDK=/usr/local/vitasdk
export PATH="$VITASDK/bin:$PATH"
cmake -S vita -B build/vita -G Ninja -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake"
cmake --build build/vita -j4
```

Install `build/vita/EKA2L1-Vita-0.1.vpk` with VitaShell. The title ID is `LKEK00001`. Look for **E32 DLL PASS**, a moving scene and an increasing frame count.

| Control | Action |
| --- | --- |
| D-pad or left stick | Move the ship |
| Hold Cross | Boost |
| Start | Pause or resume |
| Select | Toggle the header inspector |

Put an optional E32 file at `ux0:data/eka2l1/probe.exe`. Reopen the inspector after changing the file. If the demo crashes, save `ux0:data/eka2l1/vita-demo.log` before restarting. The next launch replaces the log.

## Development

The [Vita directory](vita/) contains the front end, guest program and tests. The standalone build reuses [Dyncom](src/emu/cpu/src/dyncom) and the upstream E32 structures. Only the demo target uses a 4 MiB translation cache. The next milestone is an EKA1 loader that can relocate a program and resolve one DLL import.

For local tests and the memory map, see [developer notes](vita/README.md). For the desktop and mobile emulator, see [upstream build instructions](BUILDING.md).

## Credits and license

Based on [EKA2L1 revision a487fca](https://github.com/EKA2L1/EKA2L1/commit/a487fca2b4d1a8860a5ddfe98580d6d9878bbf8a). Thanks to the EKA2L1 contributors, the Citra project and the VitaSDK community. This is an independent fork. See [GPLv3](LICENSE) and the license notices in individual files.
