#!/usr/bin/env python3
"""Host-side checks for cz-optocam.

No camera, panel, root or picamera2 is needed: numpy, picamera2 and evdev are
stubbed before the script is loaded, the sysfs tree is a temporary directory,
and the framebuffer ioctls are observed through mocked os/fcntl calls.
Pillow is used for the software-flip checks, because the app flips with
ImageOps.

Run: python3 tests/cz-optocam-host.py
"""
import importlib.util
import importlib.machinery
import io
import os
import pathlib
import sys
import tempfile
import types
from unittest import mock

sys.dont_write_bytecode = True

ROOT = pathlib.Path(__file__).resolve().parent.parent
APP = ROOT / "cz-optocam"

try:
    from PIL import Image
except ImportError:
    sys.exit("cz-optocam-host: Pillow (python3-pil) is required for the flip checks")


def load_app():
    """Load cz-optocam with the camera stack replaced by inert stubs."""
    saved = {name: sys.modules.get(name) for name in
             ("numpy", "picamera2", "evdev")}
    numpy = types.ModuleType("numpy")
    picamera2 = types.ModuleType("picamera2")
    picamera2.Picamera2 = type("Picamera2", (), {})
    evdev = types.ModuleType("evdev")
    evdev.InputDevice = type("InputDevice", (), {})
    evdev.ecodes = types.SimpleNamespace(EV_KEY=1)
    sys.modules.update({"numpy": numpy, "picamera2": picamera2, "evdev": evdev})
    try:
        loader = importlib.machinery.SourceFileLoader("cz_optocam_under_test", str(APP))
        spec = importlib.util.spec_from_loader(loader.name, loader)
        mod = importlib.util.module_from_spec(spec)
        loader.exec_module(mod)
    finally:
        for name, old in saved.items():
            if old is None:
                sys.modules.pop(name, None)
            else:
                sys.modules[name] = old
    return mod


mod = load_app()
FAIL = 0


def check(cond, name):
    global FAIL
    if cond:
        print("PASS:", name)
    else:
        print("FAIL:", name)
        FAIL = 1


def reds(img):
    return tuple(px[0] for px in img.getdata())


def test_panel_fb():
    with tempfile.TemporaryDirectory() as tmp:
        def mk(name, size):
            os.makedirs(os.path.join(tmp, name))
            with open(os.path.join(tmp, name, "virtual_size"), "w") as f:
                f.write(size + "\n")

        mk("fb0", "1920,1080")
        mk("fb1", "320,170")
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("CZ_OPTOCAM_FB", None)
            os.environ.pop("CZ_OPTOCAM_SYSFS", None)
            check(mod.resolve_panel_fb(sysfs=tmp) == "/dev/fb1",
                  "panel resolved by 320x170 size when HDMI holds fb0")
        os.remove(os.path.join(tmp, "fb1", "virtual_size"))
        mk("fb2", "170,320")
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("CZ_OPTOCAM_FB", None)
            check(mod.resolve_panel_fb(sysfs=tmp) == "/dev/fb2",
                  "rotated 170x320 panel is still located")
        with mock.patch.dict(os.environ, {"CZ_OPTOCAM_FB": "/dev/fb9"},
                             clear=False):
            check(mod.resolve_panel_fb(sysfs=tmp) == "/dev/fb9",
                  "CZ_OPTOCAM_FB overrides panel detection")
        with mock.patch.dict(os.environ, {"CZ_OPTOCAM_SYSFS": tmp},
                             clear=False):
            os.environ.pop("CZ_OPTOCAM_FB", None)
            check(mod.resolve_panel_fb() == "/dev/fb2",
                  "CZ_OPTOCAM_SYSFS relocates panel detection")
    with tempfile.TemporaryDirectory() as empty:
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("CZ_OPTOCAM_FB", None)
            check(mod.resolve_panel_fb(sysfs=empty) == mod.FB,
                  "no matching panel falls back to /dev/fb0")


def test_unblank():
    with mock.patch.object(mod.os, "open", return_value=42) as mopen, \
            mock.patch.object(mod.fcntl, "ioctl") as mioctl, \
            mock.patch.object(mod.os, "close") as mclose:
        mod.unblank("/dev/fb7")
    check(mopen.call_args.args == ("/dev/fb7", os.O_RDWR),
          "unblank opens the resolved panel framebuffer")
    check(mioctl.call_args.args == (42, 0x4611, 0),
          "unblank issues FBIOBLANK with VESA_NO_BLANKING")
    check(mclose.call_args.args == (42,), "unblank closes the framebuffer fd")


class FakePicam:
    def __init__(self):
        self.control_sets = []
        self.started = False

    def create_preview_configuration(self, **kwargs):
        return kwargs

    def configure(self, cfg):
        pass

    def start(self):
        self.started = True

    def stop(self):
        pass

    def close(self):
        pass

    def set_controls(self, controls):
        self.control_sets.append(controls)


def test_camera_flips():
    mod.Picamera2 = FakePicam
    cam = mod.Camera()
    check(cam.picam2.started, "camera started")
    check((cam.hflip, cam.vflip) == (1, 1),
          "camera defaults to the upright 180-degree orientation")
    labels = [cam.cycle_flip() for _ in range(4)]
    check(labels == ["flip:H", "flip:V", "flip:off", "flip:180"],
          "F cycles flip:H -> flip:V -> flip:off -> flip:180")
    check(cam.picam2.control_sets == [],
          "flips never call set_controls with nonexistent HFlip/VFlip controls")

    src = Image.new("RGB", (3, 2))
    src.putdata([(1, 0, 0), (2, 0, 0), (3, 0, 0),
                 (4, 0, 0), (5, 0, 0), (6, 0, 0)])
    expected = {
        (0, 0): (1, 2, 3, 4, 5, 6),
        (1, 0): (3, 2, 1, 6, 5, 4),
        (0, 1): (4, 5, 6, 1, 2, 3),
        (1, 1): (6, 5, 4, 3, 2, 1),
    }
    for state, want in expected.items():
        cam.hflip, cam.vflip = state
        check(reds(cam._orient(src)) == want,
              "software orient %s yields the expected pixels" % (state,))


def screen_error(params, needle):
    with mock.patch.object(mod, "fb_params", return_value=params), \
            mock.patch.object(mod, "log"):
        try:
            mod.Screen("/dev/fb0")
        except RuntimeError as e:
            return needle in str(e)
    return False


def test_screen_validation():
    check(screen_error((1920, 1080, 32, (16, 8, 8, 8, 0, 8), 7680),
                       "expected the 320x170 panel"),
          "a non-panel framebuffer is refused")
    check(screen_error((320, 170, 32, (16, 8, 8, 8, 0, 8), 1280),
                       "not 16bpp RGB565"),
          "a non-RGB565 framebuffer is refused")
    check(screen_error((320, 170, 16, (11, 5, 5, 6, 0, 5), 320),
                       "line length"),
          "a too-short framebuffer line is refused")


def run_main(raise_in_run=False):
    events = []

    class FakeApp:
        def __init__(self, fb):
            events.append(("app_init", fb))

        def run(self):
            events.append(("run",))
            if raise_in_run:
                raise RuntimeError("boom")

        def close(self):
            events.append(("close",))

    out = io.StringIO()
    err = io.StringIO()
    with mock.patch.object(mod, "resolve_panel_fb",
                           return_value="/dev/fbPANEL"), \
            mock.patch.object(mod, "vt_graphics",
                              side_effect=lambda on: events.append(("vt", on))), \
            mock.patch.object(mod, "unblank",
                              side_effect=lambda p: events.append(("unblank", p))), \
            mock.patch.object(mod, "App", FakeApp), \
            mock.patch.object(mod.os.path, "exists", return_value=True), \
            mock.patch.object(mod.sys, "stdout", out), \
            mock.patch.object(mod.sys, "stderr", err), \
            mock.patch.dict(os.environ, {}, clear=False):
        os.environ.pop("TMUX", None)
        try:
            rc = mod.main()
        except RuntimeError:
            rc = "raised"
    return rc, events, out.getvalue(), err.getvalue()


def test_main_order():
    rc, events, out, err = run_main()
    check(rc == 0, "main returns 0 on a clean run")
    check(events == [
        ("vt", True), ("unblank", "/dev/fbPANEL"),
        ("app_init", "/dev/fbPANEL"), ("run",), ("close",),
        ("vt", False), ("unblank", "/dev/fbPANEL"),
    ], "main unblanks on entry and exit, with KD_TEXT before the exit unblank")
    check(out == "\033c", "main clears the console after restoring text mode")
    check(err == "", "a clean run leaves stderr empty")

    rc, events, out, err = run_main(raise_in_run=True)
    check(rc == "raised", "an App failure is propagated")
    check(events[-2:] == [("vt", False), ("unblank", "/dev/fbPANEL")],
          "a crash still restores text mode and unblanks the panel")
    check("fatal: boom" in err, "the failure is logged")


if __name__ == "__main__":
    test_panel_fb()
    test_unblank()
    test_camera_flips()
    test_screen_validation()
    test_main_order()
    print()
    if FAIL:
        print("CZ-OPTOCAM-HOST PROBLEM")
        sys.exit(1)
    print("CZ-OPTOCAM-HOST OK")
