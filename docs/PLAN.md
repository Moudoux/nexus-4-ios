# Plan

State 2026-12-28: **milestones 0 to 5 done except the buttons**: iOS boots normally from the eMMC with a writable `/private/var`. The lock screen, Home screen and Settings work by touch. The user allows wiping or changing anything on the phone (the
CLAUDE.md exceptions still hold). Background: [NOTES.md](NOTES.md).

Decided: the real kernel, not the Android app (user, 2026-12-27). iOS 9.3.5 (13G36) for the
iPhone 4S (`iPhone4,1`, `n94ap`), because the existing patches are for that build.

## When it is done

Decided by the user, 2026-12-28. "iOS runs on the Nexus 4" is true already: Apple's real kernel boots, and the lock screen, Home screen and Settings work by touch, drawn by the GPU. The project is **done** when somebody else could be handed the phone for a demo:

- [ ] There is a way to press Home, and the power and volume buttons work (milestone 5).
- [ ] Safari and a few more apps draw correctly (milestone 6; so far only the lock screen, Home screen and Settings were checked).
- [ ] 30 minutes of normal use without a crash or wrong pixels, and three clean starts in a row. Runs end by themselves after 160 to 300 s so far.
- [x] Usable speed: 26 pictures per second while scrolling (`logs/m6-q-1.txt`).

**Order:** Home and the buttons, then Safari and more apps, then the long run. Step h3 of milestone 6 (fewer flushes) only if scrolling still bothers the user.

**Not needed for that**, each a project of its own: Wi-Fi, sound, battery and charging, sleep, several cores, starting without a computer.

## 0. Phone and tools

- [x] Answer the open questions below (only the serial cable is open, and it isn't needed now).
- [x] Tools through system-config, not by hand: `android-tools` and `arm-none-eabi-gcc` are installed. USBGuard blocks the phone
      at every reconnect; a rule for it is in system-config, uncommitted, for the user to apply. Later, for the GPU driver: `meson`, `zig`, and `ld64` from cctools-port.
- [x] Back up the phone's partitions: the first 152 MiB (partition table and everything before `system`) is in `backup/`, checksum
      equal to the phone's. Not backed up: `DDR` and `grow` (small, at the end), and `system`, `vendor`, `cache`, `userdata`,
      which the user doesn't need.
- [x] Clone the reference projects at the commits in NOTES.md (in `reference/`).

## 1. Our code runs on the phone

- [x] Positive control: `fastboot boot firmware/twrp/rescue.img` (TWRP without its main program, `tools/make_rescue.py`). No
      workaround needed.
- [x] Find out what the bootloader leaves behind (NOTES.md, "Measured by our own program"): screen on? framebuffer address, CPU mode, secure or non-secure, MMU and
      caches off, where the kernel image is loaded.
- [x] A tiny program of our own through `fastboot boot`: it draws on the screen, writes a log to RAM and resets the phone.
      Written: `probe/` (`build.sh`, checked in an emulator with `emulate.py`). `probe.img` resets after 10 s; `probe-hang.img`
      hangs on purpose to test the watchdog. Both ran on the phone and came back by themselves.
- [x] Get that log back on the PC without the screen: `tools/run_image.sh IMAGE LOG` does the whole round, about 25 s. How: write it in the stock
      kernel's crash log format, then `fastboot boot` a recovery and read `/proc/last_kmsg` (NOTES.md, "Log in RAM"). Both
      halves work: the rescue image has that file, and it showed the stock kernel's log from before a reset.

**Pass:** picture on the screen, log on the PC, and the phone returns to Android or the bootloader by itself. **Passed 2026-12-27**
(logs in `logs/`; the text on the screen is from the program's own checks, the user hasn't described it).

## 2. The kernel prints its first lines

- [x] Memory range: `0xB0000000` + 512 MB (NOTES.md, "The iPhone 4S kernel on this phone").
- [x] Kernelcache and device tree fetched into `firmware/n94-13G36/`.

**Design.** One boot image, started with `fastboot boot`; nothing is written to storage.

1. **Loader** at `0x80208000`, from the probe's code: watchdog, power chip, RAM log, screen. Checks the payload's checksum, copies it to
   `0xB0001000`, flushes, builds the fake device registers at `0xD0000000`, jumps to the kernel with the boot arguments.
2. **Patcher** (`xnu/build.py`): n94 patch sites from ios-jflte, 5420Xnu's interrupt entry, and the Krait patches in NOTES.md. Each
   site is checked against its original bytes.
3. **Shim** linked into the kernel's free space: console to RAM log first and screen second, clock and timer from DGT, interrupt
   controller emulation, exception records.
4. **Every run comes back:** the shim ends it after a set time (`--seconds`, 30 by default); a hang ends in the watchdog after 10 s.
5. One core, `cpus=1`, idle awake.

**Steps, one run and one log each:**

- [x] a. Loader with the full-size payload: the bootloader takes 19.5 MB, both checksums match, the DGT interrupt works (NOTES.md).
- [x] b. MMU on: the shim leaves a mark in RAM and the phone resets.
- [x] c. First kernel text in the log.
- [x] d. Timer ticking for over a minute.

**Pass:** `Darwin Kernel Version` and further boot messages, with the timer still ticking after a minute. **Passed 2026-12-27**
(`logs/m2-d-2.txt`), with one catch: a normal boot of this kernel never prints that line, so it comes from a deliberate panic at the end
of the same run.
**Stop and discuss:** the A5 kernel relies on Cortex-A9 behaviour that Krait lacks and that a small patch can't replace.

## 3. User space starts, still from RAM

- [x] Apple's small restore ramdisk (about 20 MB) as the root filesystem: `RAMDisk` in the device tree's `memory-map`, `rd=md0`
      (`build.py --ramdisk FILE`).
- [x] Get it onto the phone: in the boot image's own ramdisk slot (`0x81800000`). `fastboot boot` takes the 40 MB image, all checksums
      match (`logs/m3-a-1.txt`).
- [x] The code signing patch: AMFI reads its boot arguments. The trust cache patch from ios-jflte is still left out; it is only needed for
      programs of our own.

**Pass:** the first iOS program runs. Nothing has been written to the phone's storage so far. **Passed 2026-12-27**
(`logs/m3-b-1.txt`, repeated in `m3-b-2.txt`): `launchd` starts, then `syslogd` and `restored_external`.

## 4. iOS from internal storage

- [x] Read-only eMMC driver, from our loader: `xnu/emmc.c`, `build.py --emmc-test` (`logs/m4-a-1.txt`).
- [x] The same in the kernel, behind md0: `xnu/storage.c`, `build.py --storage-test` (`logs/m4-b-1.txt`, control `m4-b-control.txt`).
- [x] Where the root filesystem goes: only `userdata` is big enough (2015.51 MiB against `system`'s 1500; NOTES.md, "Root filesystem").
- [x] Fetch the root filesystem into `firmware/`, decrypt and unpack it: `tools/unpack_rootfs.py`, Apple's checksum matches.
- [x] Write it, unmodified, to the start of `userdata` (the user allowed overwriting `userdata`): same sha256 read back. Now `tools/write_userdata.py`.
- [x] md0 from the eMMC: `build.py --emmc-root VOLUME.hfsx` (`logs/m4-d-1.txt`). `/dev/rmd0` has its own routine, not seen working yet.
- [x] Normal boot (`rootdev=md0` instead of `rd=md0`): `tools/patch_rootfs.py` changes `/etc/fstab` and launchd (31 blocks), `build.py --normal-boot`.
- [x] A writable `/private/var` as md1, also in `userdata`: `tools/make_var.py`, and a driver that writes only to that range (`logs/m4-e-1.txt`).

**Pass:** launchd starts the normal services. **Passed** 2026-12-27: `logs/m4-f-1.txt`, and `m4-f-2.txt` from the same volume after an unclean stop.
Services still crash (NOTES.md, "Normal boot"); that is for the milestones that need them.

## 5. Something to see and touch

- [x] Display behind Apple's IOMobileFramebuffer: `xnu/display.c`, `build.py --display`. iOS's boot screen shows (`logs/m5-b-1.txt`, `m5-b-1-1.png`;
      the user saw it on the phone in the run before).
- [x] Past the boot screen: Home screen and Settings, seen by the user (`logs/m5-g-1.txt`). Changes to iOS travel in the image (`--overlay`).
- [x] Touch: `xnu/touch.c` and `user/touchd.c`. Opening apps and scrolling work.
- [x] The lock screen opened with a finger once (seen by the user, run m5-i-1), with the shine moving over "slide to unlock" off (NOTES.md, "Touch").
- [x] It ignored 20 swipes in m7-c-1, because the sound service crashed again and again (NOTES.md, "Touch"). Fixed in the overlay, unlocked in m7-d-1.
- [ ] Bring that shine back when drawing is fast enough: take `CACHE_CHANGES` out of `tools/patch_rootfs.py`.
- [x] Buttons: power, volume, and Home as a swipe. Done by the user's decision after `btn3` (`logs/m5-l-1.txt`); the five repetitions of the pass condition and the scrolling comparison weren't done.
      `btn1` ran (`logs/m5-j-1.txt`): volume right, power counted a bounce as a press, and swipes from the edges do nothing in iOS. Both causes are in NOTES.md. `btn2` has both fixed: Home by swipe and volume work on the phone (`logs/m5-k-1.txt`). `btn3`: power turns the screen dark and wakes it (NOTES.md, "Phone run with power"). Steps, each with its own image: `btn1` buttons in the log; `btn2` Home and volume into iOS; `btn3` power, with the screen dark and waking. Home, decided by the user on 2026-12-28: a swipe up from the left two thirds of the bottom edge, caught in touchd; the right third stays with iOS (Control Center).
- [x] How far software drawing gets: about 15 pictures per second, usable but choppy (NOTES.md, "Speed without a GPU driver").

**Pass:** the lock screen, unlocked with a finger. **Passed 2026-12-27.** Buttons are still open.

## 6. GPU

- [ ] Adreno 320: a kernel part, plus Mesa's freedreno built as an iOS OpenGL ES driver, as m0xnu did for the Mali-400.
  This comes next, before faster software drawing, 1512 MHz and the buttons (decided 2026-12-27). m0xnu and 5420Xnu both report it working on this same iOS with two different GPUs [reported], 5420Xnu with
  m0xnu's link between Apple's GLEngine and Mesa (`reference/m0xnu/gpu/ios-gl/`, `reference/5420Xnu/gpu/`). Freedreno is a Mesa Gallium driver like theirs. Each step has its own test, in this order:
  - [x] Read how m0xnu and 5420Xnu do it (NOTES.md, "GPU"). 5420Xnu's version is the base; its kernel patch points match our kernel.
  - [x] Download kgsl, Mesa 26.2.4 and the microcode (NOTES.md, "Downloaded").
  - [x] Read Linux's kgsl for the Adreno 320: power, clocks, memory protection unit (NOTES.md, "GPU"). Open: how to ask the power processor for the bus speed.
  - [x] The GPU is on and answers: scratch registers and its cycle counter at 27 and 128 MHz (`build.py --gpu-test`, `logs/m6-a-1.txt`).
        It replaces "reads its chip number": this GPU has no working register for that.
  - [x] The memory protection units answer and go on and off (`logs/m6-b-2.txt`; m6-b-1 stopped at a wrong check, NOTES.md, "Second test").
  - [x] It loads the microcode and runs commands that write numbers to memory, without iOS (`build.py --gpu-memory-test`, `logs/m6-b-2.txt`): 4096 numbers, none wrong.
  - [x] The GPU works through a page table with scattered pages, and goes on after a wrong address, without iOS (`build.py --gpu-table-test`, `logs/m6-c-1.txt`).
  - [x] The same from our kernel part in iOS. **Passed 2026-12-27.** Plan (2026-12-27, the user agreed to step a; background in NOTES.md, "Into iOS"):
    - [x] a. Without iOS (`build.py --gpu-queue-test`, 8 s): interrupts 112, 102 and 243 really arrive; two page tables switched while the GPU is idle, same address, different pages; a stuck GPU is
          reset and works again; ring, tables and memory at their final place above `0xE1000000`. **Passed on the phone 2026-12-27**
          (`logs/m6-d-1.txt`; NOTES.md, "Fourth test"). Line 243 came only from a fault made by hand; all real ones came from unit 0.
    - [x] b. `xnu/gpu_client.c` in the kernel and `user/gputest.c` in iOS (`build.py --gpu`), hidden from iOS's own graphics. A run of 120 s, nobody has to touch the screen.
      - [x] A service that isn't registered stays invisible to iOS's lookups (NOTES.md, "First step of b").
      - [x] Built, and passed in the emulator with and without faults: the bare test (`build.py --gpu-client-test`) and the finished image's own code (`probe/emulate_kernel.py`).
            `user/gputest.c` itself can't run there.
      - [x] On the phone: `gpuclient1.img`. **Passed 2026-12-27** by the log and both screenshots (`logs/m6-e-1.txt`; NOTES.md, "First run on the phone"): 4585 jobs, 4583 interrupts,
            2 resets, 3 faults, 0 early, 0 lost, 0 pages held, 0 display underruns, lock screen reached.
      - [x] The user watched the screen: "it just showed the lock screen".
    - Pass: every number right with memory from iOS, two programs at once, wrong addresses reported, a killed program cleaned up, as many interrupts as jobs, and iOS gets to the lock screen as before.
  - [x] It draws a triangle into memory, compared with the expected picture. Reading done (NOTES.md, "Drawing a triangle"), plan agreed on 2026-12-27:
    - [x] `meson`, `python-mako` and `python-yaml` through system-config; Mesa 26.2.4 built for this computer, and its own commands for the same triangle recorded.
    - [x] The GPU's cache invalidated before every job, in the shared code. On the way: our list of protected registers would have refused Mesa's first command; it is Android's now.
    - [x] A bare test without iOS (`build.py --gpu-draw-test`, 256 x 256 pixels, straight to memory, 128 MHz). It runs Mesa's recorded commands themselves, turned into a header by a script, so there are no registers
          of ours to compare. Passed in the emulator without and with faults; the earlier tests and the kernel part pass again with the changed shared code (NOTES.md, "The drawing test as built").
    - [x] On the phone, a few seconds. **Passed 2026-12-27, first run** (`logs/m6-f-1.txt`; NOTES.md, "First triangles on the phone"). Pass: a one-coloured triangle right in every pixel and nothing changed around it; a triangle with a colour gradient within 1 of 255; two triangles that share an edge without a gap;
          moved corners at the same address show up in the next picture (the cache); a picture at an address without a page is reported, and by which unit.
    - [x] The same from a program in iOS, in GPU memory and in memory of iOS. **Passed 2026-12-27, first run** (`logs/m6-g-1.txt`; NOTES.md, "First drawing from a program in iOS"): every pixel right, 5236 jobs,
          5234 interrupts, 2 resets, 0 early, 0 lost, 0 pages held, 0 underruns, lock screen reached. The bare test before it (`logs/m6-f-2.txt`) explained the 239 odd pixels: whole 64-byte lines with leftovers of the older picture.
  - [x] Mesa with freedreno built for iOS 9, and a small test program that draws with it. **Passed 2026-12-27, all steps** (reading: NOTES.md, "Mesa in iOS"; result: "Mesa in iOS, as built"):
    - [x] a. `zig` through system-config (only its headers), Mesa built for iOS 9 from a copy, and its size. Test: the linker finds every function in iOS 9.3.5's own export lists, and the program is at most 20 MB. **Passed 2026-12-27:** 13.9 MB.
    - [x] b. The stand-in for libdrm (`user/gl/drm.c`), first on this computer under the Mesa that is already built, with a pretended kernel part. Test: the same commands as recorded before; several lists per job; a buffer freed while its job runs isn't reused; full memory is reported. **Passed 2026-12-27.**
    - [x] c. Kernel part: a new call that submits several lists as one job; the five others stay. Test: all earlier emulator tests and faults again, plus a list that depends on the one before it, and a fault that loses the second list. **Passed 2026-12-27.**
    - [x] d. The test program with Mesa in the emulator. Test: apart from addresses the same commands as Mesa makes on this computer, the pictures of gputest right, and the drawing faults caught. **Passed 2026-12-27**, with one register that differs for a known reason (NOTES.md).
          In tiles (GMEM) the emulator only compares the commands, it doesn't draw them.
    - [x] e. Into the image: the program takes the place of `H4SURamDisk.dmg` in the overlay, the overlay moves to the image's RAM disk slot. Nothing is written to the phone. Test: read back from the finished volume, and the storage driver's own code in the emulator. **Passed 2026-12-27** (`firmware/build/mesa1.img`).
    - [x] f. Phone, first run, straight to memory. **Passed 2026-12-27, first run** (`logs/m6-h-1.txt`; NOTES.md, "First run of Mesa on the phone"). Pass: every pixel right in GPU memory and in memory of iOS, `gputest` still passes, interrupts + resets = jobs, 0 lost, 0 pages held, 0 underruns, lock screen reached.
    - [x] g. Phone, second run: clearing, several triangles in one job, tiles (GMEM), a texture, blending, Mesa's own threads. Pass: as f, blending within 1 of 255. **Passed 2026-12-27, first run** (`logs/m6-i-1.txt`, `firmware/build/mesa2.img`; NOTES.md, "Second run of Mesa on the phone").
    - Not reached: cached pages, more than 128 MHz, iOS's own graphics, the long flush under the lock.
  - [x] The kernel part no longer holds its lock during a flush of the whole cache, and flushes less than all of it for every job (longest per run: 760, 276, 51 and 758 ms).
    - [x] Reading done (NOTES.md, "Flushing less, and not under the lock"): during the long flushes the thread didn't have the processor. Waiting for the job before is also done under the lock, and can take longer.
    - [x] a. Measure who holds the lock and how long, b. flush by page, c. flush without the lock, d. wait and prepare memory without the lock. **Passed in the emulator 2026-12-27** (NOTES.md, "Flushing less, and not under the lock, as built").
    - [x] e. On the phone. **Passed 2026-12-27, first run** (`logs/m6-j-1.txt`, `firmware/build/flush1.img`; NOTES.md, "The phone run"): at most 0.39 ms. Pass: as m6-i-1, and the lock is never held for more than 1 ms of running time, apart from "GPU on or reset".
  - [ ] The OpenGL ES bundle, with `backboardd` drawing through it. Compare scrolling with 14.1 pictures per second.
    - [x] Reading done (NOTES.md, "Mesa behind iOS's own OpenGL: reading").
    - Plan, agreed for steps a to e (2026-12-27); every phone run needs its own yes. Until step g only our own test program may use the bundle; everything else is refused and draws in software as before.
    - Steps a to e **passed 2026-12-27, in the emulator only** (`firmware/build/gl1.img`; NOTES.md, "Mesa behind iOS's own OpenGL, as built").
    - [x] a. The function table, read from Apple's OpenGLES.framework (`user/gl/gl_table.py`): 409 places, all 391 of 5420Xnu's list are the same.
    - [x] b. The bundle (`user/gl/build_program.py bundle`, `tools/analysis/check_bundle.py`): 13.9 MB, all 129 names, only libraries and functions that iOS has.
    - [x] c. The bundle in the emulator (`probe/emulate_gl.py`, `user/gltest.c`): five tests with every pixel right after `glFlush`, 15 faults noticed, other programs refused.
    - [x] d. Kernel part (`xnu/build.py --gl`): registered, bundle name changed, count of mapped surfaces in the log. All earlier emulator tests and faults again: as before.
    - [x] e. Files (`tools/patch_rootfs.py`, third file): 6836 blocks changed, read back from the finished volume, storage driver in the emulator.
    - [x] f. Phone, first run: a test program in iOS draws through Apple's real EAGLContext, GLEngine and the bundle into IOSurfaces. backboardd still in software.
          Pass: every pixel right, no service crashes because the driver is now visible, and otherwise as m6-j-1 (0 lost, 0 pages held, 0 underruns, lock at most 1 ms apart from "GPU on or reset").
          **First run 2026-12-27: FAILED** (`logs/m6-k-1.txt`; NOTES.md, "First phone run of iOS's own OpenGL"). All five OpenGL tests right, but the old test "two programs at once" failed: the kernel part keeps only the last 64 results
          of all programs together. Fixed: 64 per program (`firmware/build/gl1b.img`, NOTES.md, "Results kept for each program"); all emulator tests and faults again: as before.
          **Second run 2026-12-27: passed** (`logs/m6-k-2.txt`, `gl1b.img`; NOTES.md, "Second phone run of iOS's own OpenGL").
    - [x] g. Phone, second run: backboardd too, at 128 MHz. Pass: lock screen, Home screen and Settings look right (user and screenshots), the log shows the OpenGL renderer, limits as in f. Measured: pictures per second while scrolling, shared surfaces, time per picture.
          **Built, and passed in the emulator 2026-12-27** (`firmware/build/gl2.img`; NOTES.md, "QuartzCore's shaders, and backboardd let in"). **Phone run 2026-12-27: passed** (`logs/m6-l-1.txt`): 24 to 26 pictures per second. Still to fix: OpenGL error 502, and surfaces that are copied instead of shared.
    - [x] g2. What g left: surfaces that are read-only for backboardd are shared too, and error 502 is gone. **Passed in the emulator 2026-12-27** (`firmware/build/ro2.img`; NOTES.md, "Read-only surfaces, and error 502"). **Phone run 2026-12-27: not passed** (`logs/m6-m-1.txt`): sharing works, 0 refused, but error 502 remains (`glDeleteProgram`), and waiting for the GPU takes about twice as long as in m6-l-1.
          **Causes found 2026-12-27, fixed, passed in the emulator** (`firmware/build/ro3.img`; NOTES.md, "Why the waits got longer, errors 502 and 500, and where a picture's time goes"). **Phone run 2026-12-27: passed** (`logs/m6-n-1.txt`; NOTES.md, "Phone run with the short waits"): 20 to 24 pictures per second with steady scrolling.
          In that run also: waits of about 5 to 6 ms on average while scrolling, and no error 500.
          Pass: as g, with only surfaces of an odd layout COPIED, no refusal with code 2, no error 502, 0 faults, 0 "found no place", lock at most 1 ms apart from "GPU on or reset". Compare with 24 to 26 pictures per second.
    - [ ] h. Only if g is right but slow: find out where the time goes (from the logs: done, NOTES.md as above), then a faster GPU clock (up to 320 MHz without a voltage change), each with its own yes.
          While scrolling steadily the processor is the limit, so these three come before the clock (user, 2026-12-27). Each in its own image, compared with m6-n-1 (20 to 24 pictures per second); details in HANDOFF.md, "THIS TASK".
      - [x] h1. Pictures completed one tick late (0.65 of all): follow the screen's own vsync. Pass: with the new rule pictures are completed within about 1 ms of the screen's vsync, 0 underruns, no tearing seen,
            the line stays on, and the time between pictures isn't longer than with the old rule in the same run. ("late" can only fall to about 0.25 while pictures are copied.) At most about 6 % more pictures per second can be expected.
            **Built, and passed in the emulator 2026-12-27** (`firmware/build/h1.img`; NOTES.md, "Late pictures: following the screen's vsync, as built"). **Phone run 2026-12-27: passed, but no faster** (`logs/m6-o-1.txt`): 53 us after the vsync instead of 8.2 ms, but 23.6 pictures per second against 23.4, which is within the noise. The new rule stays.
      - [x] h2. Show the picture without copying it (3.6 ms per picture). Pass: no copy, no tearing or old pictures seen by the user, 0 underruns.
            Reading done 2026-12-27 (NOTES.md, "Showing the picture without copying it"). **Plan, agreed 2026-12-27 (building and emulator; each phone run needs its own yes):** a page table for the display unit. Built (NOTES.md, "Showing the picture without copying it, as built").
        - [x] a. Bare test without iOS: MDP's units on while the screen runs, a picture from scattered pages, 0 underruns; at the end an address without a page, to see which unit and context report it. **Passed in the emulator** (`firmware/build/mdptable.img`). **Phone run 2026-12-28: passed** (`logs/m6-p-1.txt`): unit 0, context 0.
        - [x] b. `display.c`: show the surface through the table, copying stays as the way back. `--compare-direct` takes turns of 2 s. Emulator with a model of the units, the cache and a program that draws again. Passed there (`firmware/build/h2.img`).
        - [x] c. All earlier emulator tests and faults: done, as they should. **Phone run 2026-12-28: passed** (`logs/m6-q-1.txt`): 38.4 ms per picture instead of 41.7 in the same run (26.1 against 24.0 pictures per second), 0 faults, 0 refused, 0 underruns. Images are built with `--direct` from now on.
      - [ ] h3. Fewer flushes of the whole cache (2.9 ms per picture, 2 per job). Pass: clearly fewer, no wrong pixels, every emulator fault about flushing still noticed.
            Reading done 2026-12-28 (NOTES.md, "Flushing the whole cache less often"). **Put off by the user on 2026-12-28, after Home and the buttons.** Plan: flush once before a picture's first job and once after its last. Nothing built.
    - Later: SpringBoard and apps through the GPU, write-combined surfaces.

**Pass:** the Home screen, Settings and Safari draw correctly at a usable speed.

## 7. The rest

- [x] What the processor runs at and which voltages it has (NOTES.md, "Processor speed"): 918 MHz, with enough core voltage for 1512.
- [x] 1026 MHz with the L2 at 648, no voltage change, back to 918 MHz at 60 degrees: works from the RAM disk (`logs/m7-b-1.txt`).
- [x] The same in the normal image: `build.py --fast`, 300 s, no errors, 53 degrees at most (`logs/m7-c-1.txt`).
- [x] What it does for drawing: nothing visible, 14.5 pictures per second while scrolling (`logs/m7-d-1.txt`). Find out where `backboardd` spends its 60 ms per picture before going faster.
- [x] Why drawing is slow (`logs/m7-f-2.txt`, NOTES.md "Why it is slow"): the processor is never idle while scrolling, and three loops of Apple's software renderer take about 41 % of its time.
- [ ] Faster versions of those three loops in QuartzCore, through the overlay (`tools/patch_rootfs.py`). Only if the GPU driver gets stuck, which makes them unnecessary. Test: scrolling in Settings, 14.1 pictures per second before.
- [ ] 1512 MHz with the L2 at 1134, which needs two supplies raised. Helps, because drawing is limited by the processor: at most 1.47 times.
- [ ] **Next:** the battery level in iOS (HANDOFF.md; reading done 2026-12-28, NOTES.md, "Battery level: reading"). `bat1.img` ran on the phone (m5-m-1): bolt and unplugging work, voltage and current agree with Linux, but the level is wrong (24 % where Linux says 67 %), and the percentage switch does nothing. Causes found (NOTES.md, "Phone run m5-m-1"). Next is `bat2`: level from the chip's charge counter; not built, needs a yes for writing `0x224`.
- [ ] Several cores, charging, sound, Wi-Fi, sleep. Phone calls are not a goal.

## Open questions (for the user)

1. ~~Is the bootloader unlocked?~~ Yes (user, 2026-12-27).
2. ~~What is on the phone now, and can all of it be erased later?~~ Stock Android 4.2 kernel, changed partitions; yes, all of it.
3. ~~8 GB or 16 GB model?~~ 16 GB (user, and the bootloader says so).
4. ~~Is iOS 9.3.5 fine?~~ Yes (user, 2026-12-27).
5. Is there a headphone-jack serial cable, or are you willing to make one? It would be the best way to get logs.
