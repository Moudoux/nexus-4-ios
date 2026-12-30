# Handoff

Written 2026-12-28, after step h2 passed on the phone (mdptable.img, h2.img); updated the same day after btn3; the next task is the battery level. Step h3 is read up on, not built. Update it when a milestone is done. Paste this into a new session:

```text
Work in ~/Desktop/nexus-4-ios. Goal: run Apple's real 32-bit iOS 9.3.5 (13G36, iPhone 4S, n94ap) directly on my Nexus 4 (mako, APQ8064,
Adreno 320, 16 GB), without Android or Linux underneath. Everything starts from RAM.

Read CLAUDE.md, docs/PLAN.md and docs/NOTES.md first (for this task: "The phone" and "Buttons: reading", for the power chip).

WHERE WE ARE
- The repo is public. Milestones 0 to 5 are done: iOS boots from the eMMC, I can unlock it with a finger, touch works on the Home screen and in Settings.
- backboardd draws the screen through the GPU: about 26 pictures per second while scrolling, against about 14 to 15 with Apple's software renderer. SpringBoard and apps still draw their own layers in software.
- Milestone 6 so far, all passed on the phone: our kernel part (xnu/gpu_client.c, calls in xnu/gpu_abi.h) runs jobs from programs in iOS, and Mesa 26.2.4 with freedreno
  draws through it: triangles, clearing, many triangles, a texture, blending, 300 buffers; straight to memory, in tiles, and with Mesa's own threads.
  Newest run, passed: logs/m6-q-1.txt, firmware/build/h2.img, backboardd on the GPU, pictures shown without copying: 6617 jobs, 0 lost, 0 OpenGL errors, 0 display underruns, nothing looked wrong. Run m6-k-2 (gl1b.img), had the GPU's own tests: all passed.
- The kernel part flushes by page up to 1 MB, otherwise everything, and never with its lock held. The lock was held for 0.33 ms at most without another thread in between, apart from switching the GPU on or resetting it (4.2 ms; 17.7 ms in m6-o-1).
- Steps a to h2 of milestone 6 have passed. Safari and other apps haven't been checked.

THIS TASK: THE BATTERY LEVEL (PLAN.md, "When it is done")
iOS shows an empty, red battery (logs/m5-l-1-0.png). Goal: it shows the real level, and whether the phone is charging. bat1.img ran on the phone (m5-m-1) and did NOT pass: 24 % where Linux says 67 %. Voltage and current are right; the battery sags too much for a level from voltage. NEXT: bat2, not approved yet: rest voltage and charge counter from the chip's battery monitor as Linux does (needs writes to 0x224), and SBShowBatteryLevel for the number. Details: NOTES.md, "Phone run m5-m-1". The battery isn't charged under iOS. Compare with the rescue image's Linux before and after (/sys/class/power_supply, unverified that it is there), do what btn3 left open, unplug USB for 20 s at the very end. Reading is done (NOTES.md, "Battery level: reading"). Only reading the chip: no charging settings, no voltages.
Plan for bat2 (I haven't said yes to building it yet):
1. Level as in Linux's pm8921-bms.c (git -C reference/mako-kernel show HEAD:drivers/power/pm8921-bms.c): rest voltage (output 5) and charge counter (outputs 4 low, 3 high; signed 32 bits, negative = into the battery) through 0x230/0x231. Write only 0x224: bit 1 holds the values, bits 2 to 4 choose the output; keep bit 7 (monitor on) and the
   rest, and put back what the bootloader left (0x95 in m5-m-1, which already selects output 5). Counter: raw * 86.8056 uV * 56 / (32764 * 3600) hours / 10 mOhm, corrected by the gain of the 25 mV reference. No 64-bit or signed division in the small text area (shim.ld).
2. Linux's details to decide on: at start it takes 51 off the raw rest voltage (not settled at power-on); a trim correction (delta 3 on this phone, about 5 mV; reading it needs writes to another register, so use a constant or leave it out); unusable charge (about 3 points here); adjust_soc's slow correction towards the voltage.
   Its 0x237 write is for a correction of under 1 mV here: leave it out.
3. Keep bat1's voltage, current and lines (they are right). SBShowBatteryLevel = true for the number (SEEDS in tools/make_var.py; needs a new root overlay under a new name). Whether iOS keeps the setting is not tried.
4. Emulator (probe/emulate_buttons.py): model the monitor, and a battery that sags about 0.8 Ohm over minutes. bat1's method must fail with it, bat2's must pass. Also faults: lost answers, counter changing between its halves, rest voltage renewed during the run.
5. Find out what the 84.8 ms step at the start was (bat1; probably other threads running in between, unverified).
Take care: only the button thread (xnu/buttons.c) may use the power chip's registers while iOS runs, without a lock. So the battery has to be read in that thread, without delaying the buttons.
Base: as btn3.img (touchd-btn3, mesatest-gl1b, glbundle4, rootfs-btn3.hfsx, --direct). New names (bat2 and so on); don't overwrite btn1.img to btn3.img or bat1.img.

DONE: HOME AND THE BUTTONS (btn1 to btn3; NOTES.md, "Buttons: reading" to "Phone run with power"). Logs m5-j-1, m5-k-1, m5-l-1. Never repeated five times in a row, and scrolling wasn't compared with m6-q-1 again: do both in the next phone run.
Tests: probe/emulate_buttons_all.sh, probe/emulate_light_all.sh, probe/emulate_display_all.sh, user/touchd_test.c. A run needs about 280 s in iOS (--seconds 280, 400 for run_image.sh): the lock screen takes about 80 s.

PUT OFF: FASTER SCROLLING, step h3 (only if scrolling still bothers me)
Make scrolling faster by fixing three things in our own kernel part (PLAN.md, milestone 6, steps h1 to h3). No phone run is approved.
State: 1 and 2 are done, both passed on the phone. 1: h1.img, logs/m6-o-1.txt, no faster. 2: mdptable.img (logs/m6-p-1.txt: DMA_P reads through unit 0, context 0) and h2.img (logs/m6-q-1.txt): 38.4 ms per picture instead of 41.7 in the same run,
26.1 pictures per second against 24.0, 0 faults, 0 refused, 0 underruns. Build with --direct from now on. h2.img used touchd-ro3, glbundle4, rootfs-ro3.hfsx; the emulator's tests use touchd-ro3test and mesatest-gl1b.
NEXT: the battery level, not 3. 3 is put off, only if scrolling still bothers me. Its reading is done (NOTES.md, "Flushing the whole cache less often: reading for step h3"), nothing is built, and its plan is: flush once before a picture's first job and once after its last.
Images now complete pictures by the screen's interrupt, 0.05 ms after its vsync; --compare-vsync brings the old rule back every other 2 s. Copies from before are in firmware/build/before-h1. The screen runs at 58.9 Hz.
Baseline for 3: m6-q-1, rule direct, reports from 100 to 140 s, 38.4 ms per picture; 7.7 to 8.4 flushes of everything per picture, 3.0 to 3.2 ms. Differences below about 5 % can't be seen between two runs, so compare both ways within one image again, in turns.
Older baseline: logs/m6-n-1.txt, ro3.img (glbundle4, touchd-ro3, rootfs-ro3.hfsx; the emulator's tests use touchd-ro3test), steady scrolling in Settings, reports from 80 to 110 s [measured]: 20.1, 23.3 and 24.4 pictures per second, 41 to 50 ms each.
Of that backboardd takes 23 to 24 ms, SpringBoard and Preferences 9.5 to 11.5, and 2.5 to 3 are left over. So the processor is the limit. Waiting for the GPU: 5.6 ms on average, 2.5 of them "sending" (the processor), about 3 the GPU.
Do them one at a time, each in its own image with its own measurement, or nobody can tell what helped. Suggested order: 1, 2, 3. Read the source before building.

1. DONE. Late pictures (xnu/display.c), as it was before. About 0.65 of all pictures are completed one tick (16.7 ms) late: "late" in the log's display line, 526 of 830 pictures.
   - Why [source]: vsync() runs from our own 16667 us timer, not from the screen. display_swap_begin copies the picture, show() writes the new address to DMA_P and clears PRIMARY_VSYNC. vsync_gated completes the swap at the next tick only if the
     screen's vsync has come since; otherwise it waits another tick. Until then the swap is PENDING and the next picture isn't taken over.
   - Built (NOTES.md, "Late pictures: reading for step h1" and "... as built"): at most about 6 % more pictures per second, because the processor is the limit.
   - Not known: what this costs in pictures per second. Measure it first: the time from taking a swap over to completing it, and how often another one waits in QUEUE meanwhile.
   - Linux uses the interrupt [source]: MDP_IRQ is GIC_SPI_START + 75, so number 107 (irqs-8064.h:120); enable 0x50, status 0x54, clear 0x58 (mdp.h:675); PRIMARY_VSYNC is bit 7 (mdp4.h:127); handler mdp4_isr (mdp4_util.c:504), and
     mdp4_primary_vsync_dsi_video (mdp4_overlay_dsi_video.c:976). Our interrupts come through shim.c:301, where gpu_irq is the example to follow.
   - Take care: completing needs the driver's command gate, which can't be taken in an interrupt; the timer goes through a thread call. iOS also gets its vsync notice (fb_vbl_notify) from there, so it has to keep coming if the interrupt doesn't.
     Another way is to keep the timer and move it to just after the screen's vsync. Neither has been tried.
2. DONE. Copying each picture, as it was before (display.c, copy_surface): 3.6 ms per picture. iOS draws into its own surface, and we copy it to one of two buffers at 0xA0000000 (FB_FIRST).
   - The GPU's surface already has the screen's format: 768 x 1280, row 3072, BGRA [measured]. DMA_P takes one address and a stride, and iOS's surface is made of scattered pages (copy_surface asks for each piece).
   - Proposed: a page table for the display unit's own memory protection (0x07500000 and 0x07600000, DMA_P reads through context 0 [source]). The other ways and why not: NOTES.md. Don't copy Linux's check of a unit, it switches context 0 on without a table while our screen runs.
   - Copies from before this step: firmware/build/before-h2 (code) and before-h2-docs. Built as proposed.
   - Whatever shows iOS's surface directly must not complete the previous swap before the screen has left it (see 1), and the picture must be out of the processor's cache. Screenshots read the two buffers after the run (tools/screenshot.py), so
     they need another way then.
3. Flushing the whole cache around every job (gpu_client.c, flush_for, called in submit and in wait_for_job): 2.9 ms per picture, exactly 2 per job (7716 for 3858 jobs), about 3.8 jobs per picture [measured].
   - It is always everything, because backboardd has more than 256 pages mapped (FLUSH_PAGES).
   - Ideas, unverified: flush once before the first and once after the last job of a picture; leave out pages that are read-only for the program or that it hasn't touched; write-combined memory for the screen's surfaces, as iOS asks for (the CACHED patch in
     xnu/build.py turns it off, --uncached leaves it on). With write-combined surfaces copy_surface has to call forget(), which made the copy slower (4.9 ms against 3.6), so decide 2 first.
   - A missing flush gives wrong pixels that come and go. The emulator's faults nobefore, unflushed, early, onepage and firstmap have to stay noticed.

The display code has its own test, probe/emulate_display_all.sh firmware/build/NAME (154 runs, about 2 minutes; ONLY=REGEX for some); it knows showing directly and sleep too (--rule=direct and turns, --sleep=1). The light: probe/emulate_light_all.sh firmware/build/NAME firmware/build/btn2. Changes to the kernel part need all emulator tests and faults again.
How to measure: tools/analysis/hot.py LOG CACHE 0 --image=firmware/build/NAME --bundle=firmware/build/BUNDLE says where backboardd's time goes. Per picture: the difference between two reports, divided by the swaps between them
(NOTES.md, "Why the waits got longer, ...", has the table). The gaps between pictures are in "vsyncs between swaps".
A run passes if nothing looks wrong, 0 underruns, 0 lost jobs, 0 faults, no OpenGL error, lock at most 1 ms apart from "GPU on or reset", and the number the change is about has gone down. Ask me to scroll steadily in Settings for 20 s.
What is known:
- How m0xnu and 5420Xnu put Mesa behind Apple's GLEngine, how surfaces get there and what backboardd needs: read, in NOTES.md, "Mesa behind iOS's own OpenGL: reading".
- A full-screen picture (3.75 MB) is too big to flush by page: about 1.9 ms, and flushing everything takes about 0.43 ms. iOS asks for write-combined screen surfaces (0x400), which need no flush per job, but the CACHED patch in
  xnu/build.py turns that off for the software renderer (NOTES.md, "Flushing less, and not under the lock").
- glFinish isn't enough for memory of iOS: a program must call drmAwaitJobs() before it reads its own memory, because only the kernel part's flush makes the GPU's pixels visible (NOTES.md, "Mesa in iOS, as built").
- The GPU's memory outside iOS's RAM (56 MB per program) is mapped write-combined and needs no flush for the program's data.
- The GPU runs at 128 MHz at most so far.

The plan is in docs/PLAN.md, milestone 6, steps a to h. Steps a to f have passed, f on the phone in its second run (logs/m6-k-2.txt, firmware/build/gl1b.img, with touchd-gl1b, mesatest-gl1b, glbundle, rootfs-gl1b.hfsx).
The first run (m6-k-1) failed on an old test: results of jobs were kept for all programs together. Now 64 for each (NOTES.md, "Results kept for each program").
Step g, backboardd through the GPU at 128 MHz, passed on the phone (logs/m6-l-1.txt, gl2.img, glbundle2, touchd-gl2, rootfs-gl2.hfsx; the emulator's tests use touchd-gl2test): 24 to 26 pictures per second while scrolling. NOTES.md, "First run with
backboardd on the GPU". Step g2, sharing read-only surfaces without errors, passed too (m6-n-1). Still open there:
- Done, and works on the phone: the refused surfaces are read-only for backboardd, and are now shared for reading. Errors 502 and 500 are gone on the phone too. In the log look at COPIED, "iOS doesn't hold", "only to read", ERROR and the line after it.
- The real GPU hasn't shown yet that it can't write to read-only pages. gputest's "read-only memory" checks that, in an image with touchd-ro1test.
- The handler that logs crashes hasn't been tested. mediaserverd's sandbox refuses the bundle's file, backboardd's doesn't.
Step h, a faster GPU clock (up to 320 MHz without a voltage change), would probably gain little while the processor is the limit. Each phone run needs its own yes.
Images with backboardd on the GPU need a touchd without --gpu (user/build.py firmware/build/touchd-NAME, nothing else): the GPU tests want to be the only program and block the GPU for 2 seconds. Build a second one with the tests for the emulator.
Copies of the shared files from before step g are in firmware/build/before-gl2, from before the read-only surfaces in firmware/build/before-readonly, from before ro3 in firmware/build/before-queue (nothing in xnu/ changed since ro2). This is a git repo since 2026-12-28; see RULES.
If shared code changes, all earlier emulator tests and faults have to pass again, and the phone run at the end should be judged like m6-l-1, including the longest time the lock is held.

BUILD AND TEST (new names, so that older results stay; copy shared files to a new firmware/build/before-... folder before changing them)
  export IOS_LIBS=$PWD/firmware/build/ios-libs
  python3 -I user/gl/build_program.py bundle firmware/build/BUNDLE && python3 -I tools/analysis/check_bundle.py firmware/n94-13G36/dyld_shared_cache_armv7 firmware/build/BUNDLE
  python3 -I user/gl/build_program.py ios firmware/build/MESATEST user/mesatest.c        (only if it changed; user/gl/build_mesa.sh builds Mesa)
  python3 -I user/build.py firmware/build/touchd-NAME --gpu --mesa=triangle,triangle-ios,many,many-ios,texture,blend,buffers --debug=sysmem,serialc/gmem,serialc/gmem --gl=surface,layers,copied,fixed,contexts,many
  python3 -I tools/patch_rootfs.py firmware/n94-13G36/rootfs.hfsx firmware/n94-13G36/rootfs-NAME.hfsx firmware/build/touchd-NAME firmware/build/MESATEST firmware/build/BUNDLE
  python3 -I xnu/build.py firmware/build/NAME.img --emmc-root firmware/n94-13G36/rootfs-normal.hfsx --overlay firmware/n94-13G36/rootfs-NAME.hfsx --normal-boot --display --fast --gpu --gl --seconds 160
In the emulator (independent, so run them at the same time):
  probe/emulate_kernel_all.sh firmware/build/NAME switch clock protection closed stuck microcode read write stray lost untranslated walk tlb silent noresume gpuline faultline table reset nowait secondlist order nobefore unflushed early onepage firstmap readonly
  probe/emulate_kernel_all.sh firmware/build/NAME --program=firmware/build/touchd-NAME nocache leftover stale guarded half hole swap gap twice spill tint nobefore unflushed early onepage readonly
  probe/emulate_gl_all.sh firmware/build/NAME firmware/build/touchd-NAME firmware/build/BUNDLE        (again with faults: gap gpuline guarded half hole spill stale swap twice unflushed nobefore noflush oldtable refused missing)
  probe/emulate_mesa_all.sh firmware/build/NAME firmware/build/MESATEST        (again with faults: gap gpuline guarded half hole spill stale swap tint twice unflushed)
  uv run --with unicorn probe/emulate_storage.py firmware/build/NAME.img firmware/n94-13G36/rootfs-normal.hfsx firmware/n94-13G36/rootfs-NAME.hfsx
  tools/analysis/mesa_drm_test.sh
  tools/analysis/quartz_shaders.sh firmware/build/NAME firmware/build/touchd-NAME
Every fault has to be noticed except clock, nocache and leftover, which pass as they should; Mesa's faults each by at least one test. In zsh write the names out. The emulator can't show tiles being drawn, a job
that is still running while the program goes on, or real caches and thread switches.
The bare tests without iOS (build.py --gpu-draw-test and others, probe/emulate_all.sh) are in NOTES.md. xnu/gpu_client_test.c runs the kernel part without iOS.
On the phone, only after my yes, in the background, about 3 to 4 minutes:
  tools/run_image.sh firmware/build/NAME.img logs/NAME.txt 260 firmware/build/collect.img && python3 -I tools/screenshot.py logs/NAME
Tell me when it has really started ("Booting OKAY"). The phone is in the rescue image. "adb get-state" shows whether the computer sees it; "adb devices" prints the serial number, so don't use it.

GOOD TO KNOW
- rootfs-normal.hfsx is what the phone has. Changes to iOS's files travel in the image (overlay), not onto the phone. tools/patch_rootfs.py holds every change to iOS's files, xnu/build.py every change to the kernel, both with the original bytes.
- Reading iOS's code: tools/analysis/syms.py lists the kernel's names, flat.py makes a flat kernel for objdump (base 0x80001000), hfs.py gets files out of a volume, app_dis.py shows a program's code with names, dsc_class.py and dsc_dis.py do
  that for Apple's libraries, x86_64-apple-darwin-otool -oV lists a program's methods.
- Our code outside xnu/shim.c can't run early in the boot; drivers_run in shim.c says from when on it can.
- Don't overwrite mdptable.img, h2.img, h1.img, sound.img (1026 MHz), still.img (918 MHz), measure2.img (samples where the time goes; I could unlock and scroll with it), mesa1.img, mesa2.img, flush1.img, gl1.img (with touchd-gl1, mesatest-gl1 and glbundle) gl1b.img (with touchd-gl1b, mesatest-gl1b) gl2.img (with touchd-gl2, touchd-gl2test, glbundle2), ro2.img (with touchd-ro1, touchd-ro1test, glbundle3) and ro3.img (with touchd-ro3, touchd-ro3test, glbundle4). measure.img panics at startup.

ALSO PLANNED (the order is in PLAN.md, "When it is done")
1. 1512 MHz with the L2 at 1134, if still needed. It raises the supplies S3 and L24 from 1050 to 1150 mV: tell me the risk and ask first.
Also open: battery reads 0 %, no sound driver, and the shine over "slide to unlock" is off (CACHE_CHANGES in tools/patch_rootfs.py) until drawing is fast enough.
If the GPU gets stuck for good: faster versions of the three software loops (addresses in NOTES.md), an estimated 21 pictures per second.

RULES
- No sudo; give me the command. Ask before every run on the phone (one yes covers one run), before every flash, erase, format or dd, naming the partition, and before anything that changes a voltage. Never touch the bootloader partitions or the
  calibration and IMEI partitions. iOS writing to its own /private/var during a run is fine.
- backup/ is private (IMEI). Apple, Google and Qualcomm files stay in firmware/.
- Read the source instead of guessing, and mark claims as source, measured, reported or unverified. Read third-party scripts before running them.
- If a test on the phone fails, stop and tell me.
- No commits unless I ask. The repo is PUBLIC (github.com/Moudoux/nexus-4-ios, branch main): nothing private and no Apple files, keys or firmware in it. No push unless I ask. .gitignore keeps firmware/, backup/, logs/ and reference/ out: never add them by force.
- Keep docs/PLAN.md, docs/NOTES.md and docs/HANDOFF.md up to date.
```
