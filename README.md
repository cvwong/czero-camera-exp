# czero-camera-exp

Camera work for the **M5Stack CardputerZero** (Raspberry Pi Zero 2 W, 512 MB RAM,
320×170 SPI panel driven as a Linux framebuffer). Extracted from
[`cvwong/cardputerzero-OS-pigen`](https://github.com/cvwong/cardputerzero-OS-pigen),
the pi-gen build for that device's console-first OS image.

Two camera approaches live here. One works on this board; the other does not, and
**the reason it does not is the most useful thing in this repo** — it is not a
camera problem at all. See [The picamera2 failure](#the-picamera2-failure).

## Contents

| File | What it is | State |
|------|------------|-------|
| `cz-camera` | Runs the M5 `camera_app` on the panel, then hands the console back cleanly | **works; this is the shipping path** |
| `cz-camera-present` | Exit 0 if a camera sensor is actually bound, 1 if not | works |
| `cz-optocam` | Experimental picamera2 camera: live preview to the RGB565 framebuffer, keypad shutter, flip/mirror, gallery | **never ran on the device** — blocked by the Python bug below |
| `tests/cz-camera-restore.sh` | E2E test for the console-restore path, with the ioctls *observed* through a mocked `python3` | passes |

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

## Why the M5 path won

`cz-camera` wraps M5Stack's `camera_app` (C++/LVGL). It needs no Python camera
stack, so the bug above never applies. The alternative that *does* work in Python
is shelling out to `rpicam-still` / `rpicam-vid`.

`cz-optocam` is kept here because it is a complete, original implementation and
becomes viable on a higher-RAM Pi, or once the CPython allocation is fixed. It was
**not** deleted for being bad code — it was deleted from the image for being
unrunnable on this board.

### cz-optocam details

- Live preview from the imx219 via picamera2/libcamera, rendered to the 320×170
  **RGB565** framebuffer.
- Keypad shutter via the TCA8418 keyboard event device; flip/mirror; a basic
  gallery of captures.
- Original code. The approach was inspired by PiSugar's `whisplay-optocamzero`;
  nothing was copied from it.
- Requirements: `python3-picamera2`, `python3-evdev`. Both were dropped from the
  image's package list when this tool was removed.
- Do **not** name a new tool `cz-cam`: the device already ships a CLI by that name
  (`rpicam-still`/`rpicam-vid` into `~/captures`) which must not be clobbered.

## What cz-camera actually solves

Getting a full-screen graphics app onto a **fbcon** panel and back is not just
"run it". `cz-camera` handles three things that each looked like a dead device:

1. **`KD_GRAPHICS` detaches fbcon**, and the `panel-mipi-dbid` driver then powers
   the panel down. `camera_app` also issues its own `FBIOBLANK`. Restoring
   `KD_TEXT` on exit undoes *neither*, so the menu repaints into a dark panel.
   The exit trap therefore restores text mode **and** explicitly unblanks
   (`FBIOBLANK` / `VESA_NO_BLANKING`) **and** resets the console.
2. **The panel's framebuffer index is not stable across boots.** `fb0` has been
   both `panel-mipi-dbid` and `vc4drmfb`, and was seen to swap between two boots.
   So the panel is resolved by its **320×170 size**, never by a hardcoded index —
   unblanking the wrong fb unblanks the monitor and leaves the panel dark, which
   is indistinguishable from not unblanking at all.
3. **Buffered keys** are flushed (`TCIFLUSH`) when returning to text mode, so keys
   typed during the camera do not leak into the menu.

It also refuses to run inside tmux, where it cannot own the VT.

`tests/cz-camera-restore.sh` mocks `python3` so the ioctls are **observed**, not
merely grepped for in the source, and tests *which* fb gets unblanked as hard as
the unblank itself.

## What cz-camera-present actually solves

`/dev/video0` is **not** a valid presence test: the CSI controller registers
`unicam-image` whether or not a sensor answers. So this checks for a sensor driver
bound on I2C behind the CSI mux (`imx219`, `imx477`, `imx708`, `ov5647`), and falls
back to `rpicam-hello --list-cameras`, which enumerates only sensors that probed.
The result is cached in `/dev/shm` (per-boot tmpfs, writable without root).

## The M5 binary is not included

`cz-camera` expects `/usr/bin/camera_app`, provided by M5Stack's package
`Camera_1.0.4_m5stack1_arm64.deb` (`Package: camera`, `Version: 1.0.4-m5stack1`,
`Maintainer: M5Stack <support@m5stack.com>`).

**That binary is deliberately not redistributed here.** Its control file declares
no `License` field, and the only licence inside the package
(`usr/share/doc/camera_app/third-party-assets-license.txt`) covers **fonts and
icons**, not the application. With no clear grant, republishing it would be
guesswork. Obtain it from M5Stack / the CardputerZero package pool.

`cz-camera` and `cz-camera-present` are original shell scripts and stand alone.

## A different camera failure, often confused with this one

If `camera_app` or `rpicam-hello` reports **"No cameras available"** while
`libcamera-hello` works when run as root, suspect **group membership**, not
picamera2 and not the sensor. A hand-made login account can lack the groups the
image's first-boot account gets: `/dev/dma_heap/*` is `root:video`, so a user
outside `video` cannot allocate buffers. Check `id` before debugging the camera.

## Running the test

```sh
bash tests/cz-camera-restore.sh
```

No camera, no panel and no root needed — `python3`, `fgconsole` and `clear` are
mocked, and the sysfs layout is faked. The only change from the source repo is the
path on line 19, which now points at `../cz-camera` in this flat layout.

## Provenance

Extracted from `cvwong/cardputerzero-OS-pigen`:

- `cz-optocam` — added in `f192410` ("feat: add cz-optocam graphical camera
  (picamera2)"), removed in `25363f5` ("…drop picamera2/optocam"). Recovered here
  from `f192410`, unmodified.
- `cz-camera`, `cz-camera-present`, `tests/cz-camera-restore.sh` — current tree at
  the time of extraction, unmodified apart from the test path noted above.

The source repo's `LICENSE` is Raspberry Pi (Trading) Ltd's BSD-3-Clause for
**pi-gen itself**; it is not carried over here, because these scripts are not
Raspberry Pi's work and copying it would misattribute them.

## Licence

**MIT** — see [LICENSE](LICENSE). `Copyright (c) 2026-2027 cvwong`. The range
covers authorship (these scripts were written between 2026-11-20 and 2026-12-03 in
the source repo) and this extraction.

MIT covers the original scripts and documentation in this repository **only**.
M5Stack's `camera_app` binary is not included and is not covered by it — its own
terms are unstated, as noted above. `cz-optocam` imports picamera2 (BSD-2-Clause)
and python-evdev (BSD-3-Clause) but contains none of their code, so nothing here
inherits their notices.
