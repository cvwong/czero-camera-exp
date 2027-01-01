# czero-camera-exp

Camera work for the **M5Stack CardputerZero** (Raspberry Pi Zero 2 W, 512 MB RAM,
320×170 SPI panel driven as a Linux framebuffer). Extracted from
[`cvwong/cardputerzero-OS-pigen`](https://github.com/cvwong/cardputerzero-OS-pigen),
the pi-gen build for that device's console-first OS image.

Two camera implementations live here. `cz-minicam` is the shipped native C++
camera, and `cz-camera` is only its console launcher now. `cz-optocam` is the
earlier Python attempt that never ran, and **the reason it did not is the most
useful thing in this repo** — it is not a camera problem at all. See
[The picamera2 failure](#the-picamera2-failure).

M5Stack's CameraApp was used as a temporary fallback while `cz-minicam` was
brought up. It has been removed from the image now that the native camera is
verified on the device.

## Contents

| File | What it is | State |
|------|------------|-------|
| `cz-camera` | Thin launcher: tmux guard, then `exec` of `cz-minicam` | works |
| `cz-camera-present` | Exit 0 if a camera sensor is actually bound, 1 if not | works |
| `cz-optocam` | Experimental picamera2 camera: live preview to the RGB565 framebuffer, keypad shutter, flip/mirror, gallery | **never ran on the device** — blocked by the Python bug below; host fixes and checks added |
| `tests/cz-camera.sh` | Host test for the launcher: tmux guard, missing/non-executable app and `cz-minicam` dispatch | passes |
| `tests/cz-optocam-host.py` | Host checks for `cz-optocam`: panel resolution, unblank ioctl, software flips, framebuffer validation, restore order | passes |
| `cz-minicam.cpp`, `cz-minicam-core.hpp` | Native C++17 camera: direct RGB565 framebuffer, `rpicam-vid` viewfinder, `rpicam-still` shutter, small bitmap UI. No Python, Pillow, LVGL or libcamera-dev. | **verified on the device** (viewfinder + stills) |
| `Makefile` | Builds `cz-minicam` and its host test | works on this host |
| `package-deb.sh` | Packages the built binary as `cz-minicam` | works on this host |
| `tests/cz-minicam-host.cpp` | Host checks for the native camera: panel resolution, sYCC→RGB565, scaling/crop, bitmap font | passes |

## The picamera2 failure

`cz-optocam` was written, committed, and never deployed. `python3-picamera2`
**could not even be imported** on the device. The cause was not picamera2, not
libcamera, and not the camera.

On Debian 13 trixie with **Python 3.13.5**, the Unicode `re.IGNORECASE` charset
optimisation allocates runaway memory. On a 512 MB board that allocation fails:

```python
re.compile('[a-z]', re.I)     # MemoryError, or segfault
```

`import logging` performs exactly that compile internally. **picamera2 imports
logging.** So the import chain dies before any camera code runs:

```
import picamera2  →  import logging  →  re.compile(..., re.I)  →  MemoryError
```

### What pinned the cause down

| Probe | Result | What it ruled out |
|-------|--------|-------------------|
| `re.I \| re.A` (add the ASCII flag) | compiles fine | it is the **Unicode** case-fold expansion specifically |
| `python3 -S` (skip site-packages) | still fails | nothing to do with picamera2 or any site hook |
| ~300 MB free at the time | still fails | not ordinary memory pressure |
| enabled an idle 467 MB disk swap file | **did not fix it** (zram swap was already active) | not solvable by adding swap |
| installed `3.13.5-2+deb13u5` | already the newest trixie candidate | no `apt upgrade` path |

The swap file was disabled again afterwards, leaving the device zram-only.

### An important refinement

The **same Python 3.13.5** on a large-RAM machine compiles `re.compile('[a-z]',
re.I)` without trouble. So this is not an unconditional version bug — it is that
allocation meeting a 512 MB ceiling. "Stdlib, not picamera2" is the correct
diagnosis of the *cause*; the board's RAM is what makes it fatal. Anyone
reproducing this on a desktop will see nothing wrong.

### Consequences beyond the camera

Anything on this board that imports `logging`, or compiles a Unicode
case-insensitive pattern, is exposed. In the source image the long-lived panel
apps therefore avoid `re` entirely — `cz-cal` states outright that `re` is
deliberately not imported. Prefer the C++ `rpicam-*` CLI tools, which use the same
libcamera backend and are unaffected.

## History: the M5 fallback

While the Python camera was blocked, the image wrapped M5Stack's `camera_app`
(C++/LVGL). It worked because it did not need the Python camera stack. Its
console problems are what drove the unblanking and panel-selection rules now
implemented by `cz-minicam`.

After `cz-minicam` was verified on the device, the M5 `.deb` was removed from the
image, the fallback path was deleted from `cz-camera`, and the launcher's
dependency on `camera_app` was dropped.

`cz-optocam` is kept here because it is a complete, original implementation and
becomes viable on a higher-RAM Pi, or once the CPython allocation is fixed. It was
**not** deleted for being bad code — it was deleted from the image for being
unrunnable on this board.

### cz-optocam details

- Live preview from the imx219 via picamera2/libcamera, rendered to the 320×170
  **RGB565** framebuffer.
- Keypad shutter via the TCA8418 keyboard event device; flip/mirror; a basic
  gallery of captures.
- The IMX219 is mounted upside down, so the app starts in the upright
  **180-degree** orientation (both flips). `F` cycles
  `flip:180 → flip:H → flip:V → flip:off`. Flips are done in software with
  Pillow: libcamera has no `HFlip`/`VFlip` controls, and Picamera2 raises on
  them.
- The panel framebuffer is resolved by its **320×170 `virtual_size`**, like
  `cz-minicam` and `cz-splash`, not hardcoded to `/dev/fb0`. The app unblanks the
  panel on entry and exit and refuses a framebuffer that is not 320×170 16bpp
  RGB565. `CZ_OPTOCAM_FB` forces a device; `CZ_OPTOCAM_SYSFS` relocates the
  sysfs tree for the host test.
- Original code. The approach was inspired by PiSugar's `whisplay-optocamzero`;
  nothing was copied from it.
- Requirements: `python3-picamera2`, `python3-evdev` (`python3-picamera2` pulls
  in `python3-numpy` and `python3-pil`). Both were dropped from the image's
  package list when this tool was removed.
- Do **not** name a new tool `cz-cam`: the device already ships a CLI by that name
  (`rpicam-still`/`rpicam-vid` into `~/captures`) which must not be clobbered.

## cz-minicam: native, no LVGL, no Pillow, no Python

`cz-minicam` is an original, self-contained C++17 app for the CardputerZero
camera entry point, without LVGL or any Python image stack. It needs only libc,
libstdc++ and the `rpicam-*` tools already installed by `rpicam-apps`.

- **Viewfinder:** spawns
  `rpicam-vid --codec yuv420 --width 384 --height 288 --rotation 180 --output -`,
  reads the raw frame, converts sYCC full-range to RGB565, scales the 4:3 frame
  to 320×240, crops its central 320×170, and writes it straight to the
  framebuffer. The width is 384 because the Raspberry Pi ISP aligns YUV420
  strides to 128 pixels; the raw frame therefore has no hidden padding.
- **Still capture:** Enter (or OK/Space) stops the preview, runs
  `rpicam-still --immediate --rotation 180 --width 1640 --height 1232`, then
  restarts the preview. Stills go to `~/Pictures/czminicam/` by default. The
  default is the same 2 MP binned mode as the Python prototype;
  `CZ_MINICAM_STILL_WIDTH`/`CZ_MINICAM_STILL_HEIGHT` override it.
- **UI:** a 5×7 bitmap font drawn directly over the preview; no LVGL, FreeType
  or Pillow. Shows a top bar, a `LIVE` mark, and a bottom hint/status line.
- **Console:** resolves the 320×170 panel framebuffer by size, switches the VT
  to `KD_GRAPHICS`, unblanks on entry and exit, restores `KD_TEXT`, flushes
  buffered keys and clears the console. Non-320×170 or non-RGB565 framebuffers
  are refused.
- **Device status:** verified on the device (viewfinder and stills). The image
  repo builds, tests and installs the package in `stage2/06`.
- **Not yet implemented:** video recording, audio, gallery, zoom, flip
  controls. The app is intended to be launched from the device console; the OS
  image wires `cz-camera` and the launcher Camera entry to it.

Build and test on the host:

```sh
make
make test
make deb
```

Copy the source to the device (or cross-compile it) and run `./build/cz-minicam`
from the panel console. `sudo make install` installs
`/usr/local/bin/cz-minicam`. Building only needs `make` and a C++17 compiler;
there is no libcamera-dev, LVGL, Pillow or Python dependency.

`make deb` writes `build/cz-minicam_0.1.0_<arch>.deb` (override `VERSION=` or
`ARCH=`, e.g. `make deb ARCH=arm64` for a cross-built binary). The package
installs `/usr/local/bin/cz-minicam` and depends on `rpicam-apps-lite |
rpicam-apps`.

`CZ_MINICAM_FB` forces a framebuffer, `CZ_MINICAM_SYSFS` relocates the sysfs
scan, `CZ_MINICAM_KEYPAD` forces the input device, and `CZ_MINICAM_DIR` sets
the photo directory.

## What the camera has to get right on the console

Getting a full-screen graphics app onto a **fbcon** panel and back is not just
"run it". The M5 wrapper used to handle these; `cz-minicam` now implements them
itself:

1. **`KD_GRAPHICS` detaches fbcon**, and the `panel-mipi-dbid` driver then powers
   the panel down. The old M5 app also issued its own `FBIOBLANK`. Restoring
   `KD_TEXT` alone undoes neither, so the camera explicitly unblanks on entry
   and exit (`FBIOBLANK` / `VESA_NO_BLANKING`) and clears the console after
   text mode is back.
2. **The panel's framebuffer index is not stable across boots.** `fb0` has been
   both `panel-mipi-dbid` and `vc4drmfb`, and was seen to swap between two boots.
   So the panel is resolved by its **320×170 size**, never by a hardcoded index —
   unblanking the wrong fb unblanks the monitor and leaves the panel dark, which
   is indistinguishable from not unblanking at all.
3. **Buffered keys** are flushed (`TCIFLUSH`) when returning to text mode, so keys
   typed during the camera do not leak into the menu.

`cz-camera` still refuses to run inside tmux, where `cz-minicam` could not own
the VT, before it execs the app. The old wrapper test that mocked the M5 VT calls
was removed with the wrapper; `tests/cz-camera.sh` now covers the thin launcher.

## What cz-camera-present actually solves

`/dev/video0` is **not** a valid presence test: the CSI controller registers
`unicam-image` whether or not a sensor answers. So this checks for a sensor driver
bound on I2C behind the CSI mux (`imx219`, `imx477`, `imx708`, `ov5647`), and falls
back to `rpicam-hello --list-cameras`, which enumerates only sensors that probed.
The result is cached in `/dev/shm` (per-boot tmpfs, writable without root).

## M5 CameraApp removed

M5Stack's CameraApp was the temporary fallback while `cz-minicam` was brought up.
After the native camera was verified on the device, the M5 `.deb` was removed
from the image, the fallback in `cz-camera` was deleted, and the launcher no
longer requires `camera_app`. The image stage also purges the retired package
(`camera`) from cached pi-gen rootfses.

**That binary was never redistributed here.** Its control file declared no
`License` field, and the only licence inside the package
(`usr/share/doc/camera_app/third-party-assets-license.txt`) covered **fonts and
icons**, not the application.

`cz-camera` and `cz-camera-present` are original shell scripts and stand alone.

## A different camera failure, often confused with this one

If `rpicam-hello` reports **"No cameras available"** while `libcamera-hello` works
when run as root, suspect **group membership**, not the sensor. A hand-made login
account can lack the groups the image's first-boot account gets:
`/dev/dma_heap/*` is `root:video`, so a user outside `video` cannot allocate
buffers. Check `id` before debugging the camera.

## Running the tests

```sh
bash tests/cz-camera.sh
python3 tests/cz-optocam-host.py
make test
```

No camera, no panel and no root needed. `tests/cz-camera.sh` stubs `cz-minicam`
and checks the tmux guard, the missing/non-executable-app errors and the exec
dispatch. It clears an inherited `TMUX` at the top; the tmux-guard case sets it
explicitly.

`tests/cz-optocam-host.py` stubs `numpy`, `picamera2` and `evdev`, fakes the
sysfs tree and the framebuffer ioctls, and checks the panel resolution,
unblanking, software flip states/orientation, RGB565 validation and the
entry/exit unblank order. It needs Pillow for the image transforms but no
camera, libcamera or root.

`make test` builds and runs `tests/cz-minicam-host.cpp`, which checks the
native app's panel selection, sYCC→RGB565 colour conversion, 384×288→320×170
mapping, bitmap text coverage and clipping. The app binary itself is compiled
by `make` but needs the panel, keypad and rpicam tools to run.

## Provenance

Extracted from `cvwong/cardputerzero-OS-pigen`:

- `cz-optocam` — added in `f192410` ("feat: add cz-optocam graphical camera
  (picamera2)"), removed in `25363f5` ("…drop picamera2/optocam"). Recovered here
  from `f192410`, then changed here to fix the upright default/software flips,
  resolve and unblank the panel framebuffer, and validate the RGB565 format
  (covered by `tests/cz-optocam-host.py`).
- `cz-camera`, `cz-camera-present` — original shell scripts from the source repo.
  `cz-camera` is now the thin launcher for `cz-minicam`; the old M5 wrapper and
  its restore test were removed.
- `cz-minicam.cpp`, `cz-minicam-core.hpp`, `Makefile` and
  `tests/cz-minicam-host.cpp` and `package-deb.sh` — original work for this repo.

The source repo's `LICENSE` is Raspberry Pi (Trading) Ltd's BSD-3-Clause for
**pi-gen itself**; it is not carried over here, because these scripts are not
Raspberry Pi's work and copying it would misattribute them.

## Licence

**MIT** — see [LICENSE](LICENSE). `Copyright (c) 2026-2027 cvwong`. The range
covers the original scripts from the source repo plus the native camera code and
this extraction.

MIT covers the original code and documentation in this repository **only**.
M5Stack's `camera_app` binary is not included and is not covered by it — its own
terms are unstated, as noted above. `cz-optocam` imports picamera2 (BSD-2-Clause)
and python-evdev (BSD-3-Clause) but contains none of their code, so nothing here
inherits their notices.
