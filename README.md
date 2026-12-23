# Dynasty Warriors 5: Empires — Static Recompilation (Web / Windows / Linux)

Static recompilation toolkit, native Windows/Linux/WebGPU runtime enhancements, hardware SPU2 audio parity upgrades, and a cross-platform GUI launcher for **Dynasty Warriors 5: Empires (USA / `SLUS_213.98`)**, built on [ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp).

> **Legal Notice:** This repository contains **only** original code and MIT/BSD-licensed runtime/tooling source code. **No game ISO, executable, overlays, assets, generated C++, or compiled game binaries are included.** Bring a legally owned disc image (`Dynasty Warriors 5 - Empires (USA).iso`) and build locally on your own machine.

## Highlights
- **Standalone `MWo3` Overlay Support**: Automatically discovers and statically translates `OVL_00.BIN`, `OVL_01.BIN`, and `OVL_02.BIN` (`0x0076D000`).
- **Windows Native Port (`ps2run.exe`)**: Win32 `HWND` WebGPU presentation (`WGPUSurfaceSourceWindowsHWND`), Win32 CPU/RAM metrics, HiDPI awareness, and `scripts/build_windows.ps1` (`wgpu-native` + SDL2 MinGW).
- **Hardware SPU2 Audio Parity**:
  - Exact 512-entry 4-point hardware Gaussian interpolation.
  - Full 24 kHz SPU2 hardware reverb engine (`[ESA..EEA]` circular SPU2 RAM buffer, all 32 address & coefficient registers, `PS2_SPU2_NO_REVERB` toggle).
  - Hardware `VMIXL`/`VMIXR`/`VMIXEL`/`VMIXER`, `MMIX`, `ATTR` mute, and Core 0 → Core 1 `AVOL` routing.
  - 1st-order DC blocker + soft-knee limiter (`soft_clip16`) for zero hard clipping and zero DC offset.
  - Smooth audio-clock PLL frame pacing on both Web and Native (`PS2_VOLUME`, `PS2_AUDIO_BUFFER_MS`, instant audio flush on quick-load).
- **Performance & WebGPU Hardening**:
  - Eliminated mid-frame WebGPU cache-wrap submit storms (**86% fewer GPU submits**).
  - 2×/3× HD sprite copy combing fix (`gs.wgsl`) and automatic `PS2_SCALE` step-down when a GPU adapter's storage buffer limit cannot fit 2×/3× scale.
  - Fast-path SPU2 reverb skip & division-free circular buffer wrapping.
  - x86-64 `-msse4.1` SIMD codegen for native targets.
- **Controls & 4-Slot Quick Save/Load**:
  - Rescaled gamepad analog deadzone, keyboard Right Stick camera (`U`/`O` and `Numpad 4/6/8/2`), `L3`/`R3` (`3`/`4`).
  - Thread-safe native 4-slot quick saves: **`F5`** Save, **`F9`** Load, **`F6`** cycle Slots 1–4 (`PS2_SAVE_SLOT=1..4`).
- **Cross-Platform GUI Launcher** (`launcher.py`, `Play DW5 Empires.bat`, `play-dw5e.sh`):
  - Supports **Windows Native**, **Web Browser** (WebAssembly + WebGPU via `serve.py` with COOP/COEP + HTTP Range streaming), and **Linux Native**.
  - Built-in `<1 ms` ISO 9660 + `SYSTEM.CNF` validator & auto-scanner, 1×/2×/3× internal resolution, 16:9 widescreen, Edge AA, volume/reverb/buffer controls, and one-click memory card backup.

## Quick Start

### 1. Translate & Build Web + Linux (Linux or WSL2 Ubuntu)
Place your legally owned `Dynasty Warriors 5 - Empires (USA).iso` in `Dynasty Warriors 5 - Empires (USA)/`, then run:

```bash
cd ps2-web-recomp-main
bash scripts/port.sh dw5e "../Dynasty Warriors 5 - Empires (USA)/Dynasty Warriors 5 - Empires (USA).iso"
```

This translates `SLUS_213.98` + `OVL_00..02.BIN`, records and AOT-compiles VU1 microprograms, and builds:
- `ps2-web-recomp-main/build/native-dw5e/ps2run` (Linux native)
- `ps2-web-recomp-main/build/web-dw5e/ps2web.html` (WebAssembly + WebGPU)

### 2. Build Windows Native (PowerShell on Windows with Clang/LLVM-MinGW, CMake, Ninja)
```powershell
powershell -ExecutionPolicy Bypass -File ps2-web-recomp-main\scripts\build_windows.ps1 -Game dw5e
```
Outputs `ps2-web-recomp-main/build/windows-dw5e/ps2run.exe` (+ `SDL2.dll` and `wgpu_native.dll`).

### 3. Launch
- **Windows**: Double-click `Play DW5 Empires.bat` (or run `python launcher.py`)
- **Linux**: Run `./play-dw5e.sh` (or `python3 launcher.py`)

### 4. Run Synthetic Runtime & Recompiler Tests (No Game Data Required)
```bash
cd ps2-web-recomp-main
cmake -S . -B build/tests -G Ninja -DCMAKE_BUILD_TYPE=Release -DPS2_BUILD_TESTS=ON
ninja -C build/tests
ctest --test-dir build/tests --output-on-failure
python3 tests/analysis_tailcall.py
python3 tests/elf_bss.py
python3 tests/codegen_fallthrough.py
```

## Credits & License
Built on [ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp) (MIT License). See `ps2-web-recomp-main/LICENSE` and `ps2-web-recomp-main/runtime/src/ipu/NOTICE`.
