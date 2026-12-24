# Vita developer notes

[Overview and VPK build](../README.md) · [По-русски](README.ru.md)

The Vita target is a separate CMake project. Run all commands from the repository root. The tested cross-compiler is arm-vita-eabi-g++ 15.2.0 from the 2026-12-20 hard-float VitaSDK snapshot.

## Run the host tests

Use a C++20 compiler with GNU extensions, CMake and Ninja. These targets do not need VitaSDK.

```sh
cmake -S vita -B build/host -G Ninja
cmake --build build/host -j4
ctest --test-dir build/host --output-on-failure
build/host/preview > build/host/preview.ppm
```

The test runs 600 frames. It checks the DLL entry point, three return values of ordinal 7, input, movement limits, tick counts and palette indices. It also rejects corrupted or truncated E32 headers. To test another header, pass the file path to `build/host/check_guest`.

## Exercise the linked ARM executable

After building the VPK, run the following in a Python environment with `unicorn` 2.1 and `pyelftools` installed.

```sh
python3 vita/tools/arm_smoke.py build/vita/eka build/vita/frame.ppm
```

This starts at main and simulates memory allocation, TLS, input, timing, logging and display calls. It checks eight frames including a pause and resume. It does not exercise the SELF loader, VitaShell installation or physical hardware. The reported frame rate applies only to this guest scene.

## Code and guest interface

| Component | Responsibility |
| --- | --- |
| [machine.cpp](src/machine.cpp) | Maps 256 KiB of guest memory, installs CPU callbacks and handles two supervisor calls |
| [dll.cpp](src/dll.cpp) | Runs two import-free paths from the bundled VibraCtrl image at its linked base |
| [e32_header.cpp](src/e32_header.cpp) | Adapts [the EKA2L1 header reader](../src/emu/loader/src/e32img.cpp) to a bounded byte stream |
| [sky.c](guest/sky.c) | Handles input and draws an indexed framebuffer on the emulated CPU |
| [vita.cpp](src/vita.cpp) | Polls controls, writes the log and swaps two display buffers in 4 MiB of CDRAM |

The guest code starts at `0x10000`. The framebuffer is at `0x20000` and the static sky is at `0x30000`. The mailbox at `0x40000` holds five 32-bit words for buttons, X, Y, frame and tick count. The stack grows down from below `0x50000`.

The guest calls EKA1 TickCount (`SVC 0x70`, 64 Hz) and yields a frame through the demo-specific `SVC 0xEA01`. It uses a private interface. There is no generic Symbian process loader, import linker or window server. Only the bundled programs are trusted to execute.

To change the guest, edit [sky.c](guest/sky.c) and run `python3 vita/tools/mkguest.py` with VitaSDK on PATH. Commit the regenerated `sky.e32` alongside its source. CMake embeds the guest and [VibraCtrl](../src/patch/vibractrl/group/vibractrl_v81a.dll) at configure time. The ordinary desktop build retains its original translation cache size.
