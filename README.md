<p align="center">
  <img src="docs/images/icon.svg" width="200" alt="A Nexus 4 with a grid of app icons on its screen">
</p>

<h1 align="center">iOS on the Nexus 4</h1>

<p align="center">
  <b>Apple's real iOS 9.3.5 kernel, running directly on a 2012 Android phone.</b><br>
  No Android or Linux underneath. No emulator.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/iOS-9.3.5%20(13G36)-4f7bff" alt="iOS 9.3.5 (13G36)">
  <img src="https://img.shields.io/badge/device-Nexus%204%20(mako)-34d17b" alt="Device: Nexus 4 (mako)">
  <img src="https://img.shields.io/badge/GPU-Adreno%20320-c04bff" alt="GPU: Adreno 320">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0-ff7a45" alt="License: GPL-3.0"></a>
</p>

This boots Apple's own 32-bit XNU kernel and the iPhone 4S's user space on the Nexus 4 (Snapdragon S4 Pro, APQ8064), with a loader, kernel patches and drivers of our own.

## What works

| | State |
|---|---|
| Boot to the lock screen and Home screen | ✅ |
| Touch: unlocking, opening apps, scrolling in Settings | ✅ |
| Internal storage (eMMC) | ✅ |
| Screen drawn by the GPU, through Mesa's freedreno behind iOS's own OpenGL | ✅ about 26 pictures per second while scrolling |
| Safari and other apps | ❔ not checked yet |
| Power and volume buttons, Home by a swipe up from the bottom edge | ✅ |
| More than one processor core | ❌ |
| Battery | 🚧 iOS notices the cable, but the level is wrong (24 % instead of 67 %). A fix is planned |
| Sound, Wi-Fi, charging, system sleep | ❌ |

It is an early port, not a phone to use every day. Every start is from RAM over USB (`fastboot boot`); iOS's files are on `userdata`, which replaces what was there. Runs end by themselves after a few minutes.

## Before you try it

- There are no Apple, Google or Qualcomm files, keys or ready-made images here. You need your own copies.
- There is no step-by-step guide yet. [docs/NOTES.md](docs/NOTES.md) is the nearest thing to one.
- Some tools write to the phone and **erase what is on it**. Read a script before you run it, and back up the partitions with the IMEI and the radio calibration first.

## What's in here

| File | What's in it |
|---|---|
| [docs/PLAN.md](docs/PLAN.md) | Milestones, each with a pass test, and the open questions |
| [docs/NOTES.md](docs/NOTES.md) | Findings with sources: reference projects, hardware addresses, risks |
| [docs/APP-ROUTE.md](docs/APP-ROUTE.md) | The other way (iOS 6 as an Android app). Not chosen; kept as a fallback |
| [docs/HANDOFF.md](docs/HANDOFF.md) | How to start the next session |
| `reference/` (not in the repository) | Source code we read, not ours: the three ports, the Nexus 4 kernel, Qualcomm's bootloader |
| `backup/` (not in the repository) | The phone's partitions. Private: IMEI and calibration |
| [tools/make_rescue.py](tools/make_rescue.py) | Makes the rescue image (root shell over USB, no writes) from TWRP |
| [probe/](probe/) | Our first program: reports what the bootloader leaves behind, on the screen and in a RAM log. Also the emulator tests for the drivers and the GPU code (`emulate_*`) |
| [xnu/](xnu/) | The kernel: loader, patches, our code linked into it (`shim.c`, and drivers for storage, display, touch, buttons, battery, backlight and GPU), log collector. `build.py` makes the images. Partly from ios-jflte and 5420Xnu |
| [tools/analysis/](tools/analysis/) | Small scripts for reading the kernel (strings and calls in a range, callers, device tree), iOS's programs (`app_dis.py`) and its library cache (`dsc_class.py`, `dsc_dis.py`) |
| [tools/unpack_rootfs.py](tools/unpack_rootfs.py) | Decrypts and unpacks the root filesystem from the IPSW, checked against Apple's checksum |
| [tools/patch_rootfs.py](tools/patch_rootfs.py), [tools/make_var.py](tools/make_var.py) | Change the root filesystem for a normal boot; make the volume for `/private/var` (needs `hfsprogs`) |
| [tools/write_userdata.py](tools/write_userdata.py) | **Overwrites `userdata`** with one of the two volumes and compares it (`blockio.c` is its helper on the phone) |
| [tools/run_image.sh](tools/run_image.sh) | Runs an image on the phone from RAM and fetches its log into `logs/` |
| [user/](user/) | Our programs inside iOS: `touchd.c` passes the fingers on as a virtual touch screen, `gl/` puts Mesa behind iOS's own OpenGL. `build.py` needs `cctools` |
| [tools/speedtest.c](tools/speedtest.c) | Measures the processor and its L2 cache under Linux on the rescue image, to compare with our own numbers |
| [tools/screenshot.py](tools/screenshot.py), [tools/read_var.py](tools/read_var.py) | Fetch the last pictures, or a copy of `/private/var`, after a run. Only read |
| [CLAUDE.md](CLAUDE.md) | Working rules for this project |

## Thanks

The way was shown by [m0xnu](https://github.com/dipa-studio/m0xnu), 5420Xnu and ios-jflte, which brought iOS to other phones and whose code is used here in part, and by [Mesa](https://mesa3d.org)'s freedreno, which drives the GPU.

## License

[GPL-3.0](LICENSE), as the projects it builds on. `probe/font8x8_basic.h` is in the public domain.

This project has nothing to do with Apple, Google, LG or Qualcomm. All trademarks belong to their owners.
