# Notes

**[source]** read in code or a project's own files, **[reported]** a project says it works, not checked by us,
**[unverified]** reasoning or general knowledge, **[measured]** read from our phone. Researched 2026-12-27.

## Reference projects

| Project | Device | State [reported] | Commit read |
|---|---|---|---|
| [square3ang/m0xnu](https://github.com/square3ang/m0xnu) | Galaxy S3 `SHW-M440S`, Exynos 4412, Cortex-A9 | iOS 9.3.5 from eMMC: 4 cores, GPU, touch, sound, Wi-Fi | `e23cae937fe2870fc23cae0d35a34de45a46ad4b` |
| [exynos5420-legacy/5420Xnu](https://github.com/exynos5420-legacy/5420Xnu) | Galaxy Tab S 10.5, Cortex-A15 | Same, but one core only | `ac5ddf6e7d811ed87392d9900fd4074c53b1c412` |
| [MrTech59/ios-jflte](https://github.com/MrTech59/ios-jflte) | Galaxy S4 GT-I9505, APQ8064 family | Builds. **Never run on hardware** | `ad85cc117b779654f7d001cddf1a3893148afa98` |

All three are GPL-3.0. They take the kernel Apple shipped (iPhone 4S or iPad 2, both with the Cortex-A9 based A5 chip), patch
it at build time and link a "shim" with their own drivers into it. [source]

What to use each for:
- **m0xnu:** the overall design, display (`disp.c`), GPU kernel part (`gpu.c`), OpenGL ES bundle (`gpu/ios-gl/`), touch
  daemon, code signing.
- **5420Xnu:** everything about a CPU that isn't a Cortex-A9 and starts non-secure; booting one image through
  `fastboot boot` with a small relocator; `docs/DEVLOG.md` lists the dead ends too.
- **ios-jflte:** APQ8064 drivers. Treat every line as an untested draft. Its `NOTES.md` lists its own assumptions.

Ruled out as a base:
- [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel): 64-bit only (`arch/arm64`). Its porting guide needs a
  UEFI for the phone and 64-bit hardware. [source]
- [darwin-on-arm/xnu](https://github.com/darwin-on-arm/xnu): 32-bit XNU rebuilt from source by winocm, last commit 2016. One core
  only, and its author planned no graphics. Useful to read, since it has readable source for the same kernel family. [source]
- Apple's published XNU still has 32-bit ARM code in the 4570 to 8019 releases checked, not in 8792. Good for looking up how a
  function works. [source]

## The phone

| Part | Value | Basis |
|---|---|---|
| Chip | APQ8064, 4 Krait cores, ARMv7, 2 GB RAM, Adreno 320 | RAM and core count [unverified] |
| Kernel load address | `0x80208000`; boot image base `0x80200000`, page size 2048 | [source] |
| Boot partition | 23,068,672 bytes (22 MiB). The S4 payload is 19.5 MB, so it should fit | [source] |
| Screen | 768x1280, DSI video mode, LG panel. The Android kernel expects the bootloader to leave it on (`cont_splash_enabled = 1`) | [source] |
| Touch | Synaptics at I2C address `0x20` on GSBI3 (SDA GPIO 8, SCL 9), interrupt GPIO 6, reset GPIO 33 | [source] |
| Touch power | PM8921 L15 (3.3 V) and L22 (1.8 V); raw range 1536x2560 | [source] |
| Storage | eMMC on SDCC1, GPT partitions `system`, `userdata`, `cache`, `boot`, `recovery` and others | [source] |
| Volume keys | PM8921 keypad matrix, row 0, columns 0 (down) and 1 (up). No Home button | [source] |
| Serial | GSBI4 UART, 115200 baud, on the headphone jack | UART [source]; jack wiring and voltage [unverified] |

Sources: mainline `arch/arm/boot/dts/qcom/qcom-apq8064-lg-nexus4-mako.dts` and `qcom-apq8064.dtsi` (in
`~/Desktop/surface-rt/sources/libre-tegra_linux`), and
[voron00/android_kernel_lge_mako](https://github.com/voron00/android_kernel_lge_mako) branch `lineage-18.1`,
`arch/arm/mach-msm/lge/mako/`.

### Compared with the Galaxy S4 port

Same: eMMC controller, power chip (PM8921), touch bus, address and rails.
Different, so the S4 code must change: screen size and panel, touch interrupt pin and coordinate range, buttons, bootloader
and partition contents. The S4 loader reads the kernel from the `cache` partition; here it should all go in one boot image,
so that nothing is written.

### Memory

- **The S4 port's kernel range `0x90000000`-`0xB0000000` overlaps an area the Nexus 4 kernel reserves**, which starts at
  `0x9FE00000` (`0xa0000000` minus 2 MB) and may be up to 256 MB (`APQ8064_FIXED_AREA_START`, `board-mako.c`). Whether it is protected
  before Android loads its firmware is unknown, so choose another range or test it. [source for the reservation]
- Also in use: shared memory at `0x80000000`, Wi-Fi firmware at `0x8f000000`. [source: `qcom-apq8064.dtsi`]

- **Candidate range: `0xB0000000`-`0xD0000000`.** The fixed area is at most 256 MB, so it ends by `0xAFE00000`. Needs the 2 GB
  of RAM to be real; check the memory list the bootloader passes. [source for the limit; range unverified]
- Qualcomm's bootloader lists 140 MB from `0x80200000`, so the first bank ends at `0x88E00000`. [source: LK `target/msm8960/atags.c`]

## Measured on our phone (2026-12-27)

Through `rescue.img`, on Linux 3.4, with nothing having opened the display yet. All [measured].

- Bootloader `MAKOZ10o`, hardware `rev_11`, 16 GB, 4 cores, MIDR `0x510f06f2`. The bootloader adds `fastboot=true` to the command line
  with `fastboot boot`.
- **RAM:** `0x80200000`-`0x887fffff` (134 MB), `0x89000000`-`0x8d9fffff`, `0x8f700000`-`0x8fdfffff`, `0x8ff00000`-`0x8fffffff`,
  `0x90100000`-`0x9fdfffff`, `0xa3900000`-`0xfe9fefff`. So the first bank is **134 MB here, not Qualcomm's 140**, and
  `0xB0000000`-`0xD0000000` is ordinary free RAM.
- **RAM log at `0x88700000`**, not `0x88D00000`. It held the stock kernel's log up to "Going down for restart now", without errors, after
  a reset and a trip through the bootloader. So RAM survives a reset.
- **Screen: left on by `fastboot boot`.** Framebuffer `0x88B00000`, 768x1280, 24-bit, stride 2304, through MDP's DMA_P
  (config `0x21BF`). DSI video timing on: horizontal total 993, 4 sync, visible 193-960; vertical total 1304 lines. The RGB1
  layer isn't used, so ios-jflte's display code doesn't fit. The framebuffer is in a gap Linux doesn't use.
- **Partitions differ from stock:** `system` 1500 MiB, `vendor` 250 MiB, `cache` 100 MiB, `userdata` 13025 MiB. `m9kefs3` is empty.
- Pixels are stored blue, green, red (seen on the screen with colour bars).
- USB dropped once without a reboot: the phone's log shows its USB voltage going to 0, so suspect the cable or connector.
- If the phone connects while USBGuard blocks it, a running adb server ignores it even after it's allowed: `adb kill-server`.
- This phone's `dd` returned nothing with a skip of 15.7 GB; read partitions by name instead.

## Measured by our own program (2026-12-27)

`probe/`, log in `logs/probe-1.txt`. All [measured], at the moment the bootloader hands over with `fastboot boot`.

- Loaded at `0x80208000`; `r0` 0, `r1` `0x1e78`, `r2` `0x80200100`. SVC mode, interrupts masked.
- SCTLR `0x00c5487a`: MMU and both caches off, **alignment checking on**, vectors at VBAR.
- **Non-secure:** reading SCR faults. NSACR `0xc00`, so the floating point unit can be used. So Known problem 1 (no FIQs for the timer)
  applies here.
- ID_PFR1 `0x21`: **no ARM generic timer** and no virtualization, so the time has to come from Qualcomm's DGT and GPT.
  DGT runs at 6,750,037 per second against the 32768 Hz GPT.
- CTR `0x8054c004`, CLIDR `0x0a200023`, ID_MMFR0 `0x10211103`, ACTLR reads 0.
- Interrupt controller already on: GICD_CTLR 1, GICC_CTLR 1, priority mask `0xf0`, TYPER `0x468` (288 interrupts, 4 cores, security
  extension), nothing pending.
- RAM from the bootloader: `0x80200000`+134 MB, `0x89000000`+74 MB, `0x8f700000`+7 MB, `0x8ff00000`+1 MB, `0x90100000`+767 MB,
  `0xc0000000`+1024 MB. The last two touch, so `0xB0000000`-`0xD0000000` is whole.
- The power chip was already set to reset on PS_HOLD (`0x01C` = `0xF8`), unlike in Qualcomm's code. We set it anyway.
- Reset through PS_HOLD, and through the watchdog after a deliberate hang (`logs/probe-hang-1.txt`): both return to fastboot by
  the code at `0x2A03F65C`, and the RAM log survives both.

## Measured by the loader (2026-12-27)

`xnu/loader.c`, log in `logs/m2-a-1.txt`. All [measured].

- `fastboot boot` takes a 19.5 MB image. The kernel arrives intact and copies intact to `0xB0001000` (245 ms per checksum, 152 ms
  to copy, caches off).
- The A9 private registers `c15,c0,0`, `c15,c0,1` and `c15,c12,0` are **undefined instructions** on Krait, so the kernel's uses must go.
- L1: 64 sets, 4 ways, 64-byte lines. **L2: 2048 sets, 8 ways, 128-byte lines** (2 MB).
- The DGT interrupt arrives as a normal interrupt with ID 17, visible in `GICC_HPPIR` before it is acknowledged. It is edge-triggered: one
  interrupt per match, no storm if the match stays in the past. 100 of 100 arrived at 10 ms intervals.
- Interrupts 18 (GPT) and 25 stay pending; both must stay disabled or be cleared.

## What the bootloader leaves behind

The Nexus 4's own bootloader is closed. This is from Qualcomm's public LK for the same chip family, which it is probably based
on. The section above says what our phone really does. Read: lk2nd `de1b35f4bf19b2ea47339fa30e2fd54ca4d0cfca` (`reference/lk`) and the Nexus 4 kernel
`5efc0d87b3de60970cff8612b9481b3dd359dbec` (`reference/mako-kernel`, partial checkout).

- **Entry:** caches and MMU off, interrupts masked, `r0` = 0, `r1` = machine type, `r2` = address of the ATAGs (`0x80200100`).
  [source: `app/aboot/aboot.c`, `boot_linux`; `target/msm8960/rules.mk`]
- **Screen, conflicting:** LK turns the display off just before it starts a kernel (`target_display_shutdown`), but the Nexus 4 kernel
  is set up to find it on (`cont_splash_enabled = 1`, `board-mako-display.c:261`). So LG probably changed this, and
  `fastboot boot` may differ from a normal boot. The test program must not depend on the screen. [source for both; rest unverified]
- **Framebuffer:** LK uses `0x89000000` and shows it through MDP's DMA_P. Don't hardcode it: read `0x05190008` (address), `0x05190004`
  (size), `0x0519000C` (stride), `0x05190000` (format), and `0x051E0000` (video on). If MDP's clocks are off, reading
  these may hang, so log before each read and arm the watchdog first. [source for the registers; hang unverified]
- ios-jflte instead assumes the picture comes from the RGB1 layer (`0x05140000`). Dump both.
- **Secure state:** the kernel makes calls to secure firmware (`scm.h`), so it runs non-secure. [source, inferred]

### Reset, watchdog, timer

- **Before a reset, tell the power chip to reset and not switch off:** set bit `0x04` in its register `0x10A` and bits `0xF8` in `0x01C`, through
  `0x00500000` (command) and `0x00500004` (status). LK leaves it on "switch off" at startup, which would lose the RAM log.
  [source: `target/msm8960/init.c:85`, `dev/pmic/pm8921/pm8921.c:292`, `dev/ssbi/ssbi.c:165`]
- Reset: write 0 to `0x00800820` (PS_HOLD). Fallback: watchdog at `0x0208A000`: reset `+0x38`, enable `+0x40`, bark `+0x4C`, bite `+0x5C`,
  32768 Hz. On this chip also write 1 to `0x00903820`, or its expiry does nothing
  (`needs_expired_enable`). [source: `restart.c`, `msm_watchdog.c:484`, `devices-8064.c:128`]
- Where to go next, written to `0x2A03F65C` before the reset: `0x77665500` bootloader, `0x77665502` recovery, `0x77665501` normal.
  [source: `restart.c`] LK clears it when it reads it. [source: `target/msm8960/init.c`]
  The phone's own bootloader has the same codes and address [source: `aboot` from our backup, table at `0x88f24ab8`, `0x88f01118`].
- `adb reboot bootloader` from the rescue image started Android instead, once. Cause unknown; the kernel replaces the code if it
  crashes on the way down. `tools/run_image.sh` resets directly instead. [measured]
- **Don't imitate a crash:** `0x6d63xxxx` there, or `0xE47B337D` at `0x2A03F000`, asks for LG's crash handler or Qualcomm's download mode.
  [source: `restart.c`]
- Timer: 6.75 MHz after writing 3 (divide by 4) to `0x0200A034`; the kernel marks its counters unstable on this chip, so read
  until two reads agree. [source: `timer.c`]

### Log in RAM

The stock kernel keeps its console in RAM and shows the previous one as `/proc/last_kmsg`. If our program writes the same format,
a recovery started afterwards can hand us the log over USB.

- **Address: the last 1 MB of the first bank** (`devices_lge.c:182`), `0x88700000` on our phone [measured]; the console is its first 248 KB.
  Work it out from the ATAGs. Mainline's ramoops address and LK's memory table give `0x88D00000`, which is wrong here.
- Format: `0x43474244`, start, size (32 bits each), then the text. [source: `persistent_ram.c`]
- It uses Reed-Solomon error correction (`ram_console.c:58`): 16 bytes per 128, polynomial `0x11d`. Text with wrong parity is still
  shown but counted as damaged, and could in rare cases be "corrected" wrongly, so write real parity. [source]
- Clean the data cache before the reset if caches were turned on.

### Headphone-jack serial

UART at `0x16340000` (GSBI4), GPIO 10 TX and 11 RX, function 1. The kernel only connects those pins when it senses the debug cable.
[source: `board-mako-earjack-debugger.c`; address `msm_iomap-8064.h`]

## Starting without writing to the phone

`fastboot boot IMAGE` should run an image from RAM. One report says it stopped working after the Android 4.3 update, and that this
helps: `fastboot -c "lge.kcal=0|0|0|x" boot IMAGE`. The kernel parses that option for the screen's colour calibration.
Test with a known-good recovery image first, so that a failure of our own image means something. [reported;
option seen in `devices_lge.c`]

## The iPhone 4S kernel on this phone (2026-12-27)

Files in `firmware/n94-13G36/`, fetched and decrypted with ios-jflte's `tools/fw.py`: kernelcache (sha256 `7de6a1e8...`), device tree
(`84a9568f...`), restore ramdisk (`37cfa671...`). Addresses below are the kernel's virtual ones, from disassembling that kernelcache, so
**[source]** unless marked. Entry `0x800c70c8`, image `0x80001000`-`0x81258000`.

### Memory

- ios-jflte's `0x90000000` + 512 MB can't work: the entry code writes a 1:1 map entry for the 1 MB it runs in, then the RAM map
  (`0x80000000`-`0xa0000000`) overwrites that same entry, so the kernel loses its own code when the MMU turns on.
- `0xB0000000` + 512 MB has no such overlap, and `arm_vm_init` (about `0x800bf0d6`-`0x800bf182`) removes the 1:1 entries again. The kernel
  then sits at `0xB0001000`-`0xB1258000`.
- `0x800be3a4` must use the virtual base instead of the physical one (patch from m0xnu), because the two differ here.

### Cortex-A9 code to replace for Krait

| Where | What it does | Plan |
|---|---|---|
| `0x800c7380`-`0x800c7390` | sets A9 bits in ACTLR | removed. ACTLR reads 0 here [measured]; what a write does is [unverified] |
| `0x800c7398`-`0x800c73b4` | A9 private registers `c15,c0,0` and `c15,c0,1` | removed; they are undefined instructions on Krait [measured] |
| `0x800be318`-`0x800be320` | clears bits in `c15,c0,1` | removed (the boot argument `pld=0` would skip it too) |
| `0x800bd400`-`0x800bd438` | idle: ACTLR SMP bit off, sleep, on | writes removed, and idle kept awake with the boot argument `jtag=1`, which clears the "may sleep" flag |
| `0x800bd12c`, `0x800bd154`, `0x800bd1d4`, `0x800bd1fc`, `0x800c7344` | whole-cache clean/flush for the A9's L1 only | replaced by `xnu/caches.c` (see "Display"): they did not reach RAM on Krait, whose L2 is a normal cache level |
| `0x800d3548`-`0x800d35f8` | counters in `c15,c12` | leave: no caller found |

The other CP15 and debug register use in the core kernel is ordinary ARMv7. Nothing found so far that a small patch can't replace.

### Timer and interrupts

- Interrupt numbers: DGT 17, GPT 18, watchdog bark 20. [source: `irqs-8064.h`, `timer.c`]
- Apple's timer comes in as FIQ, which we never get. 5420Xnu's way: its own handler in the vector table's IRQ slot (`0x803e605c`)
  looks at the pending interrupt (`GICC_HPPIR`) and sends the timer to the kernel's `fleh_decirq` (`0x800c6ae0`). [works there: reported]
- DGT for both the clock and the next event. It wraps after 636 s, so it is extended to 64 bits in software.
- The timer callbacks (table at `0x803f5790`) are called from places without a usable stack, so they must be assembly.

### Device tree and serial

- The kernel does use the serial port's registers (`serial_init`, about `0x803893a0`). ios-jflte points it at an Exynos address. Here `arm-io`
  should point at spare RAM (`0xD0000000`) with a fake port that always says "transmit empty", or the panic printer hangs.
- ios-jflte's `mmu.c` treats a physical address as virtual, so don't use it.

### What the first runs showed

Logs `logs/m2-b-1.txt` to `m2-e-2.txt`. [measured] unless marked.

- The patched kernel runs: Apple's crypto self-tests pass, IOKit starts, and it stops at `Still waiting for root device`, as it should
  without a disk. No undefined instructions; the few hundred data aborts are write faults in one kernel copy/zero routine that it
  recovers from.
- The clock is right: 90 s in the kernel took about 97 s from sending the image, loading included.
- **`Darwin Kernel Version` is never printed in a normal boot** of this release kernel. Only the panic report has it (`0x800ca41e`) [source]. A
  deliberate panic (`build.py --panic`) shows it, and proves that panics reach the log.
- **Don't map much before the kernel's memory map exists.** `ml_io_map` then takes addresses from a small window that the kernel still needs,
  and running out ends in `panic("pmap_map_bd")` [source], before there is a console. Mapping the 2.8 MB framebuffer in the
  timer setup made the kernel hang silently (`m2-d-1.txt`); doing it when the interrupt controller's driver starts works. That this was the
  exact panic is [inferred].
- The shim now logs every call to `panic()` itself, so an early one is visible.
- The log lies in the kernel's own memory (`0xB1280000`), written through to RAM. It survives the reset and the bootloader loading a
  small second image, which copies it into the stock log format.
- Text on the screen works: the user saw the kernel's white text during the milestone 3 runs (2026-12-27).

## User space from the RAM disk (2026-12-27)

Logs `logs/m3-a-1.txt`, `m3-b-1.txt`, `m3-b-2.txt`. [measured] unless marked.

- `fastboot boot` takes 40 MB (2.5 s to send). The ramdisk arrives intact at `0x81800000`, the address in the boot image header, and the
  bootloader reports it in an ATAG. The loader copies it to `0xB12B2000`, behind the kernel and the shim's data.
- The kernel reads `RAMDisk` (physical address, size) from `/chosen/memory-map`, makes the address virtual itself and uses its own memory
  disk (`0x8037b478`-`0x8037b4be`), so no driver patch is needed. [source]
- AMFI skips its boot arguments unless the kernel allows debugging; `0x80764fec` is that branch, now a NOP. [source] The log confirms both
  `signature enforcement disabled` and `cs_enforcement disabled`. Whether Apple's own programs would run without this wasn't tested.
- **`launchd` runs** ("Restore environment starting"), then `syslogd` and `restored_external` with its libraries. About 8,700 system calls
  in the first 10 s, no undefined instructions, and no user page fault that the kernel couldn't resolve.
- `restored_external` then gives up as expected: no display, no battery, no USB, no flash controller. It wants to reboot and waits for
  `IONVRAM`, which nothing provides; 5420Xnu saw the same wait [reported]. So the kernel stays up until the shim ends the run.
- The many prefetch and data aborts in the log's header are ordinary page faults: programs are loaded page by page.
- The shim logs user page faults that fail (`user_fault` in `vectors.S`), and counts system calls and keeps the last 8 (`swi_entry`).
  648 bytes of the 3.8 KB code gap are left. New drivers go into the video encoder's code instead (next section).

## Storage (2026-12-27)

Logs `logs/m4-a-1.txt` (loader), `m4-b-1.txt` (kernel), `m4-b-control.txt`. [measured] unless marked.

### What the bootloader leaves behind

- **The eMMC is ready to use:** card selected (transfer state, address 2), 8 bits wide, high-speed timing, 48 MHz, controller without DMA.
  No setup, no clock or power code needed. LK for this chip does the same and doesn't put the card to sleep before a kernel. [source:
  `mmc.c`, `target/init.c:184`]
- SDCC1 at `0x12400000`, version `0x1a`: POWER 1, CLOCK `0x9500` (8 bit, flow control, feedback clock), interrupt masks 0. Clock registers:
  `0x00902820` = `0x10`, `0x00902828` = `0x000100fd`, `0x0090282c` = `0x00fe0b5b` (48 MHz from PLL8, [source: `clock-8960.c`]).
- Power comes from PM8921 L5 (2.95 V) and S4 (1.8 V) [source: `board-mako-regulator.c`]; nothing of ours touches them.
- eMMC 4.5 (revision 6), 30777344 blocks.

### The driver

- `xnu/emmc.c`: polling, no DMA. It refuses every command except status, stop, read, the card's description, and writes to `/private/var` ("Normal boot").
- In the loader it read the whole 152 MiB: single blocks, odd sizes, 64 KiB at a time, and the last block of the card. 14.5 MB/s, 17 in the kernel.
- 19 of the 22 regions equal the backup. `m9kefs1`, `m9kefs2` and `persist` don't, and Linux on the phone says the same: they changed after the
  backup was made at 01:11, probably when Android started by accident [inferred]. So for those three the **backup is older than the phone**.
- In the kernel it lies in the code of AppleVXE380, the video encoder (`0x81100a48`-`0x81124ef8`, 148 KB, 1.5 used). That driver only starts for
  a device tree entry `vxe,s5l8940x` or `vxe,s5l8945x`, ours has neither, and no other driver uses it. [source: the kernel's prelink information]
- `md_strategy` replaces the memory disk's strategy routine (pointer at `0x80404908`). In the test it reads the eMMC into the same buffer first,
  compares every block with the backup, and then lets the RAM disk answer: 575 reads, 20271 blocks, up to 128 KiB each, none wrong. The control, with
  the checksums one block off, reports 20266 wrong.
- `/dev/rmd0` doesn't go through that routine: `0x800d4828` copies straight from memory [source]. With md0 on the eMMC, `md_read` and `md_write`
  replace it (pointers at `0x80410038` and `0x8041003c`). 5420Xnu uses the kernel's `physio` there, but that hands the driver the program's own
  address [source], so ours reads into a buffer and copies with `uiomove64`. [unverified: no run has shown a raw read yet]
- ios-jflte's driver can't work as written: `jf_sdcc_init_mem` uses `sdcc_va` before setting it, and then sets it to a physical address. [source]

### Root filesystem

- HFSX, 4 KiB blocks, 515971 of them: **2015.51 MiB, 2012.53 used, 3 free**. Read from the first and last pieces of the image in the IPSW, which is
  1475 MiB compressed. Apple's manifest also asks for at least 2015 MiB. [source]
- `system` has 1500 MiB, and `system`, `vendor` and `cache` together 1850. **Only `userdata` fits it** (13025 MiB, first block 4100096), with room for
  `/private/var` behind it. No repartitioning needed.
- `tools/unpack_rootfs.py` makes the bare volume, 2113417216 bytes, sha256 `be8ef7c0`...`0b2dadad`. The image's checksums leave out ranges marked
  unused (kind 2); with that, all of them match [measured].
- Written to `userdata` on 2026-12-27 over adb, about 5 MB/s (6.5 minutes, 2 more to compare). Android's data is gone.
- **First boot from it** (`logs/m4-d-1.txt`, 45 s, `rd=md0`): launchd 3.4.0 loads the system's LaunchDaemons and starts them. 4039 reads, 513254 blocks,
  none failed; 12.8 of 40 s went into reading, at about 20 MB/s. launchd still says "Restore environment starting": that is what `rd=md0` does.
- Failing there: containermanagerd (denied writes under `/private/var`), CommCenter and UserEventAgent (crash on a null address), backupd (abort).
  AppleKeyStore refuses requests (`-536870212`). How much of it is due to the missing `/private/var` is unknown.

### Normal boot (2026-12-27)

Logs `logs/m4-e-1.txt` (write test), `m4-f-1.txt`, `m4-f-2.txt`. [measured] unless marked.

- With `rd=md0` launchd skips its boot tasks, among them mounting what `/etc/fstab` lists; `rootdev=md0` runs them. [source: 5420Xnu; confirmed]
- `tools/patch_rootfs.py` changes both files where they lie, 31 blocks in all. `/private/etc/fstab` is compressed in an attribute, `/sbin/launchd` in its resource
  fork. launchd's changes are 5420Xnu's: the `keybag` boot task points to a program that doesn't exist (keybagd would restart into recovery), and three
  checks for platform programs are off. The file is the same as the iPad 2's (same UUID). It keeps Apple's ad hoc signature with four page hashes
  corrected; the new directory hash goes into AMFI's trust cache.
- **Trust cache:** AMFI's list starts at `0x80780c08`, and the kernel clears it at `0x807650da`. An entry is next pointer, 16 bytes of ID, count, hashes; the lookup
  (`0x8076598c`) goes through them one by one. [source] `build.py` sets the pointer in the image and removes the clearing.
- **md1:** `add_var` in `xnu/storage.c` does what `IOFindBSDRoot` does for md0 (`0x8037b584`), on the first request for md0. Block device only, no `/dev/rmd1`.
- **Where:** `VAR_FIRST` (8294400, 2 GiB into `userdata`) and `VAR_BLOCKS` (2 GiB) in `xnu/layout.h`. The driver refuses writes outside; `build.py` checks the range
  against the partition table.
- **Writing:** the data path starts after the command's answer, then CMD12, then CMD13 until the card is ready (order as in `msm_sdcc.c` [source]). 4 MiB by 128, 7 and 1
  blocks: 753, 1299 and 5096 ms, none wrong, neighbours unchanged, slowest write 14 ms.
- `/private/var` is made by `tools/make_var.py` without root: `mkfs.hfsplus` (hfsprogs), then our own catalog. **A volume with a journal has two files for it in
  the catalog** (`.journal`, `.journal_info_block`), which have to stay. `fsck.hfsplus` reports "Volume header needs minor repair" for every volume with a journal,
  a fresh one and Apple's included, so that line means nothing.
- **The rescue image's `dd` can't go past 2 GiB** (busybox, 32-bit offsets): reading, it goes through everything before the place; writing, it fails.
  `tools/blockio.c` does it, from the phone's RAM.
- **Result:** both volumes mounted, 101 writes in 60 s, none failed. lockdownd, mDNSResponder, syslogd, locationd, containermanagerd, CommCenter, timed and SpringBoard left files in
  `/private/var`. The second boot, after the first was cut off, mounted it again. fsck finds nothing in the copy read back.
- **Still wrong:** some process crashes about every 10 s on a null address (pc `0x2b9d0396`; which one isn't known). AppleKeyStore refuses requests (`-536870212`).
  launchd's own messages no longer reach the kernel log; `log/asl` in `/private/var` had no new files [the reason is unknown].
- `/private/var` now has a live journal: replace it with `tools/write_userdata.py var`, don't edit it from Linux.

## Display (2026-12-27)

Logs `logs/m5-a-1.txt` (120 s, before the cache fix), `m5-b-1.txt` (60 s, after), with screenshots next to them. [measured] unless marked.

- **iOS draws its boot screen, in software, without a GPU driver.** First frame after about 30 s.
- How: AppleMobileCLCD gets its base class's methods back wherever its own touch the iPhone's hardware, and nine of ours (`CLCD_OURS` in `build.py`).
  From m0xnu, whose addresses all fit our kernel (each is checked against its original bytes). [source]
- **MDP's DMA_P also reads 32-bit pixels**: bit 26 of its config [source: `mdp.h:629`], `0x21BF` becomes `0x040021BF`, same byte order. The address and the config can be
  written while it runs. No underruns. A new address is used from the next vertical sync, bit 7 of `0x05100054` [source: `mdp4.h:127`, `mdp.h:676`].
- Frames are copied to two buffers at `0xA0000000`, 6.5 ms each. Reported size 768x1280, so the screen is 384x640 points at scale 2.
- **Screenshots:** `tools/screenshot.py` after a run. The buffers survive the reset and both small images.
- **The kernel's whole-cache flush has to cover the L2.** `0x800bd12c`, `0x800bd154`, `0x800bd1d4` and `0x800bd1fc` only do the A9's L1. Pages that the kernel cleared and then handed out
  uncached kept zeros in the L2, which landed on top of the picture: black dashes 32 pixels (128 bytes, one L2 line) wide. `xnu/caches.c` replaces all four, for every image, not
  only with `--display`; at most 1.5 ms, 8 times in 60 s. This probably mattered for more than pictures [inferred].
- The key store (`xnu/keystore.c`) is a stand-in from m0xnu: no passcode, keys only obscured. **Nothing iOS stores on this phone is protected.**
- **The process that crashed every 10 s is CommCenter** (telephony, no modem), and mediaserverd crashed once: from iOS's own crash reports, fetched with
  `tools/read_var.py`.
- **The boot screen that never ended:** a program asked the key store about 11 times a second to hold its "don't lock" assertion (AppleKeyStore selector 26,
  27 releases it; dispatcher at `0x80fa20bc`, handler at `0x80fa1d90`), and got "not found" (`0xE00002F0`) from `0x80fa00a0`, because there is no key bag
  [source: disassembly]. `xnu/build.py` now lets both succeed. After that the progress bar moved for the first time: data migration ran for about 290 s of a
  400 s run (`logs/m5-d-1.txt`) and finished [measured].
- **Then iOS starts the setup assistant**, although our settings say it is done: SpringBoard's `_maybeLaunchBuddyForcingCheckIfNotBricked:` (`0x461314`) clears
  "setup done" when `brickedDevice` (`0xe1a08`) is yes, meaning not activated with Apple [source: disassembly]. The assistant hung for 20 s waiting for the
  accounts service while the processor was fully busy, and iOS killed it, three times [measured: `stacks+Setup-*.ips`]. `tools/patch_rootfs.py` with a third
  argument makes `brickedDevice` answer no.
- Who uses the processor: `xnu/processes.c` samples the current process at every timer interrupt (thread + `0x260` task, + `0x200` process, + 8 pid, + `0x190`
  name) [source: `current_proc` at `0x80303fcc`, `proc_selfname`].

## Touch

- Kernel side `xnu/touch.c`, user side `user/touchd.c` (a virtual HID touch screen, needs no other service), protocol in `xnu/touch.h`: sysctls `kern.n4touch` and
  `kern.n4log`.
- PM8921 supplies: control register L15 `0x0CA`, L22 `0x0D8`, test register one higher [source: `pm8921-core.c:398,403`]. 3.3 V is program 15 with the fine step in
  the high range, 1.8 V is program 6 [source: `pm8xxx-regulator.c`, `pm8xxx_pldo_set_voltage`].
- GSBI3 clocks: bus `0x00902A00` bit 4; QUP `0x00902A08`/`0x00902A0C`, 24 MHz from PLL8 [source: `clock-8960.c`]. I2C at 384 kHz: clock register `0x31C` [source:
  `i2c-qup.c`, `board-mako.c`].
- The chip has RMI4 function 11: 3 bytes of finger states (2 bits each), then 5 bytes per finger; raw range 1536x2560 [source: `touch_synaptics.c`].
- `launchd` starts touchd as its keybag boot task (`--init`), in the place of `/usr/libexec/ptpd`.
- The driver works on the phone: both supplies take the setting, functions 34, 01 and 11 answer, range 1535x2559, 0 failed reads, and iOS takes the reports
  [measured, m5-e-1]. The virtual screen gets `IOHIDEventDriver`: the personality "HID Pointing/Consumer/System Control Driver" takes all of usage page 0x0D
  [source: the kernel's prelink information, `IOHIDFamily`'s `CompareDeviceUsage`].
- `backboardd` waits up to 10 s at its start for the phone's touch screen: a HID service with usage page 0x0D and usage **0x0C** (multi-point digitizer), `Built-In` and
  `DisplayIntegrated` [source: its code, 0x261a2, 0x261de, 0x262e4]. Ours first declared only usage 0x04 (touch screen), and iOS ignored the finger [measured, m5-e-1, m5-f-1].
  `user/touchd.c` now declares both, as 5420Xnu does, and touch works on the Home screen and in Settings [seen by the user, m5-g-1].
- With the shine moving over "slide to unlock", the lock screen ignored the finger although iOS took the reports (m5-h-1). `backboardd` drew it all the time and used about 90 % of the
  processor, with no idle time left; SpringBoard got about 4 % [measured]. With `-[_UIGlintyStringView addGlintyAnimations]` (UIKit, 0x253a160c) doing nothing, the user could unlock
  [seen by the user, m5-i-1]. Too little processor time was thought to be the cause; the next section contradicts that.

### The lock screen ignored the finger: the sound service crashed (fixed)

[measured] Of the three runs that showed the lock screen, touch opened it in one. `mediaserverd` (sound) crashes and restarts in all of them:

| Run | Processor | mediaserverd processes | Lock screen |
|---|---|---|---|
| m5-h-1 (with the shine) | 918 MHz, no idle time | 8, none seen after 80 s | ignored every swipe |
| m5-i-1 | 918 MHz | 6, none seen after 70 s | second swipe opened it, at about 97 s |
| m7-c-1 | 1026 MHz | 22, until about 160 s | ignored 20 swipes; the clock kept changing |

- In m7-c-1 SpringBoard is missing from the processor samples in four of the 10 s reports between 100 and 150 s (idle it has about 145, less than 1 % isn't listed). In between it is busy. 19 of the 20
  swipes were made between 80 and 140 s. The last one came right before the end of the run at 300 s, so it says nothing. [measured]
- Why it crashes: all five reports that were read have the same stack. `mediaserverd` prepares OpenGL at its start (Celestial, 0x25fd439c, "ShaderPreloader"). If a camera in
  `MediaToolbox.framework/N94/AVCaptureSession.plist` has `hdrSupported`, it also loads `HDR.videoprocessor`, which makes an `EAGLContext` and throws when it gets none
  (0x338b9894 to 0x338b9930). We have no GPU driver, so it gets none; nothing catches the exception and the service aborts. [source: Apple's code; measured: the reports]
- When the service dies, SpringBoard registers with it again and asks it for values (0x14ecc, 0x83b54, 0x1209f0, 0x13253c) [source]. That this blocks its main thread, and with it the
  touches, is a guess from the two points above; the request wasn't followed down to the message.
- It doesn't explain m5-h-1 fully: there SpringBoard stays below 1 % from 120 to 170 s with no mediaserverd listed. `backboardd` used most of the processor then.
- The change: `tools/patch_rootfs.py` sets `hdrSupported` to false (`rootfs-touch7.hfsx`, image `sound.img`). **It works** (m7-d-1, same speed and length as m7-c-1): one mediaserverd
  process in 300 s instead of 22, no ReportCrash at all, and the user unlocked it in the first group of swipes, at about 90 to 100 s [measured; unlocking seen by the user]. Whether sound itself
  works is untested: we have no sound driver.
- `firmware/build/var-m7-c-1.hfsx` is `/private/var` after m7-c-1.

### Buttons: reading (2026-12-28, nothing built)

Sources: `reference/mako-kernel` (`5efc0d8`); a file that isn't checked out comes with `git -C reference/mako-kernel show HEAD:PATH`. Short names: *keypad* `drivers/input/keyboard/pmic8xxx-keypad.c`,
*pwrkey* `drivers/input/misc/pmic8xxx-pwrkey.c`, *irq* `drivers/mfd/pm8xxx-irq.c`, *core* `drivers/mfd/pm8921-core.c`, *pm8921.h* `include/linux/mfd/pm8xxx/pm8921.h`, *gpio* `drivers/gpio/pm8xxx-gpio.c`,
*misc* `drivers/mfd/pm8xxx-misc.c`, *board* `arch/arm/mach-msm/lge/mako/board-mako-pmic.c`. Values marked "computed" follow from the source, nobody has read them back from the phone.

**Asking for the present state needs no interrupt.** The chip's interrupt registers start at `0x1BB` (core:33). Write the block number to `0x1C0` (irq:33), read `0x1C3`, the present state of its 8 lines (irq:36, :349) [source].
LK reads keys the same way (`reference/lk/dev/pmic/pm8921/pm8921.c:177`, `pm8921_hw.h:113`).

| Button | How to ask | Basis |
|---|---|---|
| Power | block 6, bit 3: 1 while pressed (release has its own line, bit 2) | pm8921.h:60, :61; pwrkey:185; LK `pm8921.c:212`, `include/dev/pm8921.h:133` [source] |
| Volume | the keypad controller, below | [source] |

**Keypad controller**, all [source]:

| Register | Meaning | Value for us (computed) |
|---|---|---|
| `0x148` control | bits 0-1 waiting events (gray code: 1 one, 3 two, 2 some lost), 2-4 rows, 5-6 columns, 7 on (keypad:45-58, :336) | `0x00`, then `0x80` |
| `0x149` scan | bit 0 read mode, 1-2 debounce (ms / 5 - 1), 3-5 pause (log2 of ms), 6-7 row hold (32 kHz cycles) (keypad:60-65, :440-450) | `0xAC` for 15 ms, 32 ms, 91500 ns |
| `0x14B`, `0x14C` | newest and older state, one row per read, 0 = pressed (keypad:77-82) | row 0: bit 0 down, bit 1 up |

- Order when starting, "otherwise it might get into FSM stuck state" (keypad:522): control without bit 7, scan, column pins, row pin, then control with bit 7.
- Reading (keypad:160-261): set bit 0 of `0x149`, wait 63 us, read 5 rows of `0x14C` if there were two events, read 5 rows of `0x14B`, wait 125 us, clear bit 0. Always 5 rows, although we have one (:221).
  Several rows come from the same address read again and again (`msm_ssbi_pa_read_bytes`, the SSBI driver).
- Pins: GPIO n has register `0x150 + n - 1`, six banks, written one after another with bit 7 and the bank number in bits 4-6 (gpio:28, :377-418).
  Columns, GPIO 1 to 5 (keypad:551): `85 90 A4 B0 C0 D0`. Row, GPIO 9 (keypad:540): `85 9A AA BC C4 D0` (computed). Mako's board files give GPIO 1 to 5 and 9 no other job.
  "Supply S4" in there only chooses which existing 1.8 V rail the pin compares with; no supply changes.
- Our board is `rev_11`, `HW_REV_1_1` (`board_lge.h:34`, `devices_lge.c:57`), after `HW_REV_C`, so it isn't swapped (board:629): **column 0 is down, column 1 up** [source]. One row, so both at once can't give a false key.

**Power key settings**, `0x01C` [source]: bits 0-2 delay, 1/64 s doubled per step, so 0 is 15.6 ms and 7 is 2 s (pwrkey:28, :150); bit 7 pull-up. The same register's bits 3-7 are what `reset_not_off` sets
(`probe/board.c`, misc:27-34). Without them a reset becomes a switch-off, so change bits 0-2 only, by read and write back.

**Long press on power, in hardware.** The chip can reset by itself, without the processor: `0x01F` bit 3 switches that on, `0x01E` bit 0 chooses restart (1) or off (0) (misc:40-51, :856) [source].
- Nothing in the kernel for mako calls `pm8xxx_hard_reset_config`; only `drivers/mfd/pmic8058.c:733` does, for another chip. LK's PM8921 code doesn't touch `0x01E` or `0x01F` either. So the chip's default or LG's own bootloader decides [source for the absence; what our phone has is unread].
- No source we have says how long the press must be. The phone's manual says to hold it for at least 10 s when it hangs; web pages say 8 to 20 s [reported].
- So: read `0x01C`, `0x01E`, `0x01F` in the first run, write none of the last two, and press for less than 1 s. It is a useful emergency exit, so leave it as it is. After such a reset the RAM log may be lost and the phone may start what is on its eMMC [unverified].
- iOS itself shows "slide to power off" after about 3 s. Its power-off ends in `halt_restart` (shim.c), which resets [source for ours].

**Both volume buttons during a reset:** Qualcomm's LK goes into download mode when it finds both pressed, into recovery with up and fastboot with down (`reference/lk/app/aboot/aboot.c:5584`) [source for LK, unverified for LG's]. So press nothing while a run ends.

**Who uses the power chip's registers** (`0x00500000`), all without a lock [source]:

| Who | When |
|---|---|
| loader, `reset_not_off` (`probe/board.c`) | before iOS |
| `speed_report`, `speed_up` (speed.c), then `gpu_prepare` (gpu_client.c:654) | one after another in `display_start` (display.c:517) |
| touch thread, `supply()` (touch.c) | started after those, twice at its start, never again |
| `speed_test_start` | only in `--speed-test` images, which have no display |

`speed_tick` and `speed_state`, in the timer interrupt, read the clock block's temperature sensors, not the power chip. The GPU keeps the value read earlier (`gpu_supply`). So a button thread that the touch thread starts
after its two `supply()` calls is the only user from then on and needs no lock. 5420Xnu had exactly this bug: two users without a lock, and touch died (its DEVLOG.md:653) [reported].
`pmic()` in touch.c doesn't look at the "denied" bit that Linux checks; a denied transfer ends as -1 after 1 ms, which has to count as "unknown", not as a press.

**How the others send buttons** [source]: a second collection in the HID descriptor, consumer page, report 2, one byte: bit 0 Home (`0x40`), 1 power (`0x30`), 2 volume up (`0xE9`), 3 volume down (`0xEA`)
(`m0xnu/tools/iosbin/touchd.c:128`, `5420Xnu/iosbin/exytouchd.c:90`, sent at :505). Both also know a second way, keyboard events through `IOHIDEventSystemClient`, which needs a connection to a service that our touchd doesn't have
(it starts as a boot task); with only the HID device they use report 2. Both only pass on the present state, so a press shorter than one poll is lost.

### Buttons in the log, as built (`btn1.img`, 2026-12-28; phone run below)

- `xnu/buttons.c`: a thread that asks for the power key and the keypad every 8 ms and writes each press and release to the log ("button:"), with totals in the 10 s report ("buttons, down and up").
  iOS doesn't get them yet. `touch.c` starts it after its last use of the power chip. Its first line shows `0x01C`, `0x01F`, `0x01E`, `0x10A` and the keypad as the bootloader left them.
- It writes only: `0x01C` bits 0-2 (to 0, and only if bits 3-7 are as the loader set them), `0x148`, `0x149`, the pins `0x150` to `0x154` and `0x158`, and the line selector `0x1C0`.
- `touch.c`, `trace_edge`: for touches that start in the lowest 160 pixels, the first 10 positions with their times ("from the bottom edge"), to choose the strip for the Home swipe.
- Test: `probe/emulate_buttons_all.sh firmware/build/btn1`, the image's code on a model of the chip. Any other write fails it, and so does another order of the setup. A first version went on reading when
  the chip hadn't answered the request for read mode; now it takes nothing over and asks again. Guess in the model: the event counter goes back to 0 when read mode ends (Linux seems to rely on it). If it doesn't, "keypad read" in the
  report rises by 125 a second.
- Older emulator tests on `btn1`: display 115 of 115 as they should; kernel part, programs, OpenGL, Mesa and storage give the same results as h2, test by test. Not repeated, because nothing they check has changed: `mesa_drm_test.sh`, `quartz_shaders.sh`.
- Built with touchd-ro3, glbundle4 and rootfs-ro3.hfsx, like h2. Copies from before: `firmware/build/before-btn1`.

### Phone run with the buttons in the log (`logs/m5-j-1.txt`, `btn1.img`, 2026-12-28): NOT fully passed

- **Volume: right.** Five presses each and once both together, every one in the log once, down and up; no transfer without an answer; the keypad was read 24 times for 24 changes, so its event counter does go back to 0 [measured].
- **Power: one too many.** Six in the log for five asked for. The second lasted 9 ms and came 18 ms after the first ended (84180, 84198, 84207 ms), so the contact bounced; the chip's own 1/64 s delay didn't stop it
  [measured; that it was a bounce is inferred]. The power key needs a debounce of our own: take a change over only after it has held for about 40 ms.
- **Long press:** `0x01F` is `0xFF`, so the chip's own hard reset is **on**, and `0x01E` is `0xEB`, bit 0 set: it **restarts**, not off [measured; meaning from misc:40-51]. After how long is still unknown (manual: at least 10 s [reported]). Keep presses short.
- Everything else as h2: 811 pictures, 0 underruns, 3423 GPU jobs, 0 lost, 0 faults. Touch works.
- **Swipes from the edges do nothing in iOS** (seen by the user: neither Control Center nor Notification Center). All six swipes from the bottom begin at y = 2559, the very last row, and the ones from the top at 6 to 22 [measured], so the touch screen isn't the cause.

### Why swipes from the edges do nothing [source: Apple's code, shared cache of 13G36]

A real iPhone's touch controller marks a touch that came over the edge (`kIOHIDDigitizerEventFromEdgeFlat`, bit 10, and `...FromEdgeTip`, bit 11, `reference/IOHIDFamily/IOHIDFamily/IOHIDEventTypes.h:787`). Our HID report can't say that.
- UIKit makes 2, 1 or 3 of the mark (0x24eb76c8), kept as the touch's `_edgeType`.
- `UIScreenEdgePanGestureRecognizer` always asks for these marks (`_shouldUseGrapeFlags`, 0x257dc54c, returns 1; SpringBoard's own class calls the same one). `-[_UIScreenEdgePanRecognizer setShouldUseGrapeFlags:]` (0x2537d810)
  keeps that if the switch at 0x36727e14 is set, and it is 1.
- `_incorporateInitialTouchAtLocation:...` (0x2537d914): with that setting and a touch without mark 1 or 2 (0x2537db34) it goes to 0x2537de96, sets state 2 (0x2537e5b8), and the recognizer fails (0x257dc66c).
  Without the setting only the position counts: within 13 points of the edge (0x24f1a0cc).
- Way out, not tried: `setShouldUseGrapeFlags:` always keeps 0, by turning the `beq` at 0x2537d814 into a `b` (`09d0` to `09e0`) in `CACHE_CHANGES` of `tools/patch_rootfs.py`. Two bytes, and all edge swipes go by position (also "back" in apps).
  m0xnu sets the mark itself, through a connection that our touchd doesn't have.
- Not known: whether anything after this stops the gesture too. Only a phone run shows that.

### Home by a swipe, volume into iOS, edge swipes by position, as built (`btn2.img`, 2026-12-28; works on the phone, below)

- **Home:** `user/edge.h`, called by touchd for every state of the touch screen. A single finger that comes down in the last 40 of 2560 rows and the left two thirds is held back. Up 160 rows, more than sideways: Home is pressed for 60 ms, and iOS never sees the finger.
  Anything else goes to iOS from where it began: a tap (then 40 ms long), a second finger, 60 columns sideways, or 300 ms without a decision. The right third and everything higher up goes through at once.
- **Buttons to iOS:** HID report 2 (Home, power, volume up, volume down), as m0xnu and 5420Xnu. The kernel keeps the last 16 changes in `kern.n4touch` and touchd sends one per round, so short presses aren't lost while iOS is busy. Power is in the log only; touchd leaves its bit out.
  `struct touch_state` has grown, so kernel and touchd have to be of the same version.
- **Power key:** a change counts at once, then none for 40 ms. `btn1.img` fails the test with the bounce of run m5-j-1 in it, `btn2.img` passes.
- **Edge swipes:** the two bytes at 0x2537d814, in `CACHE_CHANGES` of `tools/patch_rootfs.py`. For all programs, also "back" from the left edge.
- **Tests:** `user/touchd_test.c` runs touchd.c on the computer with the user's six swipes, taps, two fingers and button bursts (command in its head); seven deliberate mistakes in the code were all noticed. `probe/emulate_buttons_all.sh`.
  No emulator can show whether iOS really opens the Control Center or goes Home.
- Built with touchd-btn2, mesatest-gl1b, glbundle4, rootfs-btn2.hfsx. Copies from before: `firmware/build/before-btn2`.

### Phone run with Home and volume (`logs/m5-k-1.txt`, `btn2.img`, 2026-12-28): works, but the five repetitions weren't done

- Seen by the user: everything seems to work, except sleeping and waking, which `btn2` doesn't have (power is only in the log). The user tried things freely, not by the list, so it isn't recorded which of the edge gestures were tried.
- Measured: 4 swipes in the left two thirds, each one Home press; 1 in the right third, left to iOS. Volume up 3 times, down 4 times, each in the log and handed to iOS once, down and up. Power 2 presses, no bounce counted.
  819 pictures, 0 underruns, 6149 GPU jobs, 0 lost, 0 faults, no panic.
- Still to do from the pass condition: five times from Settings to Home and back, and the scrolling speed against m6-q-1. Both fit into the run of `btn3`.

### Power button, light and display sleep: reading for `btn3` (2026-12-28)

**The light** [source: `lm3530_bl.c` and `board-mako-display.c` in `reference/mako-kernel`; TI's datasheet SNVS606L, sections 8.3.18, 8.4.1, 8.5]
- LM3530, I2C address 0x38 on GSBI1. Register `0x10` is the setup, `0xA0` the brightness (Linux: 0x02 to 0x72). Linux switches off by writing 0 to `0x10`, then pulls GPIO 24 of the power chip low; on: GPIO high, 1 ms, `0xA0`, `0x10` = 0x17.
- Bit 0 of `0x10` at 0 alone is "shutdown": converter and current sink off, about 1 uA. The low GPIO also resets the registers. **So GPIO 24 and the power chip aren't needed.** The registers can be read, so the bootloader's own values can be put back.
- GSBI1: control `0x12440000`, QUP `0x12460000` (`devices-8064.c:52`, `:68`); bus clock `0x009029C0` bit 4, QUP clock `0x009029C8` and `0x009029CC` (`clock-8960.c:66-68`), set as for GSBI3; data GPIO 20, clock GPIO 21, function 1, 8 mA, no pull
  (`board-mako-gpiomux.c:77`, `:211`). Its other users on Linux (sound amplifier, SlimPort, NFC) aren't used by us.
- **The panel can stay awake.** Linux's way to sleep it (`mipi_lgit.c:133`) is DSI commands, GPIO 57 and three supplies, and waking needs the whole setup again. A dark light is enough to look dark; it costs power, which nobody has measured.

**What iOS does** [source: Apple's code; QuartzCore in the shared cache, SpringBoard, the kernel's IOMobileFramebuffer]
- SpringBoard fades the light, then `BKSDisplayServicesSetScreenBlanked(1)`. For waking it calls `...WillUnblank`, waits until its layers are committed, then `SetScreenBlanked(0)` (0x869d4).
- QuartzCore, off (0x22fff660): an empty swap (0x22fff2ac: three layers without a surface), `SwapWait` for it, then `RequestPowerChange(0)`. The result isn't looked at.
- QuartzCore, on: `RequestPowerChange(1)`, then before drawing `SwapWait` with mode 3, "is the power on" (0x22fff7e8), until the answer isn't "busy" (`0xE00002D5`); then ordinary swaps.
- Kernel: `RequestPowerChange` (0x80d34cc4) returns "unsupported" (`0xE00002C7`) while byte `+0xa1b` is 0, which it is with us, m0xnu and 5420Xnu. Mode 3 (0x80d37dac) looks at `+0x9bc`, which is always 1 with us, so the answer is "on" at once.
  With `+0xa1b` set, `+0x9bc` would change and method 277 be called, which the iPhone's driver uses for its hardware (0x80d4f0f0). While `+0x9c0` is 0 waiting for swaps would then fail.
- **So our driver has to answer nothing new.** It must complete the empty swap, which it does. An empty swap means "dark", the next picture on the screen means "light". Runs without sleep have 0 empty swaps, m5-e-1 has 2 [measured].

**Why 5420Xnu stopped after waking: not known for certain.** Reported: the lock screen came, then no more swaps, GPU jobs or vsync messages to programs, while its own vsync went on (DEVLOG:660), and with real buttons and a finger it worked (:695), so its author
blamed the fake input. No code was changed for it that the log mentions. Its fake keys take the same way as real ones (its `touch.c:500`), so that isn't an explanation by itself. What fits [inferred]: QuartzCore turns vsync messages off
after three without anything to draw (0x23004424 to 0x23004456), so a lock screen that stands still looks exactly like this. Our shine is off, so ours will stand still too: **no swaps after waking is no failure; not reacting to a finger is.**

**System sleep.** With the light off SpringBoard gives up its "NoIdleSleepAssertion" after 1 s (0x4177a2, `allowIdleSleep` 0x418870). The kernel may then put the whole phone to sleep, for which we have no code. In m5-e-1 it didn't in 125 s, with USB plugged in [measured]. Without USB: unknown.

### Power button, light and sleep, as built (`btn3.img`, 2026-12-28; works on the phone, below)
- **Light** (`xnu/light.c`): a thread of its own on GSBI1. It reads `0x10` and `0xA0` at the start; if that fails, bit 0 is off or the brightness is 0, it leaves the light alone ("WON'T GO DARK" in the log). Dark is 0 in `0x10`, light the value from the start; each is read back
  and tried again until it is right. The brightness, GPIO 24, the power chip and voltages aren't touched. The I2C code moved from `touch.c` to `xnu/i2c.c`, for both buses; in the emulator the touch thread makes the same 12205 accesses as in `btn2.img`.
- **When** (`xnu/display.c`): an empty swap means dark. Light comes at the second vsync after the next picture's address was written, when the screen has shown all its lines, so the old picture doesn't flash.
- While dark iOS gets no fingers. 2 s before a run ends the light comes on and stays on. After a panic it may stay dark until the bootloader [unverified].
- `touchd` passes power on. SpringBoard's `allowIdleSleep` (0x418870) does nothing, so its assertion against system sleep stays. iOS still doesn't dim or lock by itself; only the button does.
- **Tests:** `probe/emulate_light_all.sh FOLDER [OLDER FOLDER]` (new, 13 runs and the comparison of the touch thread), `--sleep=1` in `emulate_display.py` (41 more or changed runs), power in `user/touchd_test.c`. All pass, and all earlier suites give the same as for `btn2.img`.
  Not shown by them: whether the real LM3530 answers as in the data sheet, what values the bootloader leaves, and what iOS does after waking.
- Built with touchd-btn3, mesatest-gl1b, glbundle4, rootfs-btn3.hfsx, `--direct --seconds 280` (the first touch in m5-k-1 came at about 95 s, so 160 s would be too short). Copies from before: `firmware/build/before-btn3`.

### Phone run with power (`logs/m5-l-1.txt`, `btn3.img`, 280 s, 2026-12-28): works, with fewer repetitions than planned
- Seen by the user: "it all works". The user calls the buttons done.
- Measured: power pressed twice, each in the log and handed to iOS once. Two empty swaps, then the light off 4 ms after the first; the next press brought it back on 7 ms after it was asked for, about 0.3 s after the press. Three touches and a Home swipe worked after waking.
  The bootloader leaves `0x10` = 0x17 (Linux's value) and `0xA0` = 0x91. 0 light problems, 3820 swaps, 0 underruns, 7398 GPU jobs, 0 lost, 0 faults, no panic.
- **Not measured:** five times in a row (it was one sleep of 7 s), Settings and Home five times (one Home swipe), and steady scrolling against m6-q-1. The 50 ms per picture in this log isn't scrolling: about 20 pictures per second came
  without a touch until the end, on the Home screen, where the Clock icon's second hand moves [inferred from the last picture].

### Battery level: reading (2026-12-28; built as `bat1`, below; its way to get the level is replaced, see the phone run)

Sources: `reference/mako-kernel` (`5efc0d8`): *bms* `drivers/power/pm8921-bms.c`, *ccadc* `drivers/power/pm8xxx-ccadc.c`, *charger* `drivers/power/pm8921-charger.c`, *adc* `drivers/hwmon/pm8xxx-adc.c`, *board* `board-mako-pmic.c`, *pm8921.h*. All [source] unless marked.

**Reading only isn't enough for the voltage:** a measurement has to be started, which means writing the converter's own registers. None of them belongs to the charger or to a supply.

| What | How | Basis |
|---|---|---|
| Battery voltage | converter for the processor, `0x197` to `0x19D`: channel in `0x198` (battery `0x10`, 0.625 V `0xC0`, 1.25 V `0xD0`), `0x19B` = old bits 0-3 with `0x90`, `0x19A` and `0x199` = `0xA0`, then `0x197` = 1, 1, `0x81`; ready at `0x41`; result `0x19D` low, `0x19C` high; then `0x197` = 0 twice | adc:33-79, configure, arb_cntrl; board, channel table |
| Scale | 625000 uV * (code - code of 0.625 V) / (code of 1.25 V - code of 0.625 V) + 625000 uV, times 3 | adc-scale, `pm8xxx_adc_scale_default` |
| Current | second converter over the 10 mOhm resistor, `0x190`, `0x192` to `0x196`; 5.42535 uV per step; the same way gives its zero and its 25 mV reference. Here positive is into the battery, in *bms* it is the other way round | ccadc:497, `ccadc.h` |
| Cable, charging | present state of the lines, as for the power key (`0x1C0`, `0x1C3`): block 1 bit 7 USB valid, bit 5 battery there; block 2 bit 1 fast, bit 0 trickle charging; block 5 bit 2 other supply | pm8921.h; charger, `get_prop_charge_type` |
| Table | 2100 mAh, 29 voltages for 5 temperatures; 182 mOhm plus 37 for the connection | board, `lge_2100_mako_data`, `rconn_mohm` |

- **Not used:** the charger's state machine (`0x206`) can only be read by writing to a charger register (charger, `pm_chg_get_fsm_state`). Linux's calibration writes the converter's trim (`0x34A` to `0x34D`); we only calculate with zero and reference.
- **The chip's battery monitor** (`0x224`, `0x230`) counts the charge, but Linux switches it on itself (bms, `pm8921_bms_hw_init`), choosing a value writes `0x224`, and its count needs a good voltage at rest as a start. Whether it runs after the bootloader is not known: read `0x224` in the first run.
- **Voltage alone isn't good enough** [computed from the table at 25 degrees, 219 mOhm]: 500 mA out of the battery lower it by 110 mV, so 42 % looks like 15 %. The table is flat between 20 and 50 % (3725 to 3831 mV). So the voltage is corrected by the current. What our phone draws isn't measured.

**iOS** [source: Apple's code]
- `powerd` waits for a service of the class `IOPMPowerSource` (0x8b2c) and reads its properties (0xf1a0): `CurrentCapacity`, `MaxCapacity`, `ExternalConnected`, `ExternalChargeCapable`, `BatteryInstalled`, `IsCharging`, `Voltage`, `Amperage`, `TimeRemaining`, `AtCriticalLevel` and more. SpringBoard asks for the same class (0x26860)
  and calculates current / maximum capacity (0x29a7a). Without such a service there is nothing to show, which fits the empty battery [inferred].
- `AppleARMPMUCharger` (name `charger`) and `AppleHDQGasGauge` (`gas-gauge,hdq`) are drivers for the iPhone's own chips. They aren't needed, and `charger` stays off (`TOP_OFF`).
- **`AtCriticalLevel` = true makes SpringBoard switch the phone off or restart it at once** (0x29f96 to 0x2a080, "Shutting down immediately due to kIOPMPSAtCriticalLevelKey"). The percentage alone only gives the low battery warning, at `lowBatteryLevel` and half of it (0xd8be0). So we never set it.
- The kernel's functions have names, and 5420Xnu's addresses are right for our kernel: `powerSource` 0x8034aa8c, `updateStatus` 0x8034ad6c, setters 0x8034ae60 to 0x8034b290, `attach` 0x803326dc, `registerService` 0x80333000.
  `updateStatus` does something only after a change, then tells every program that listens (0x8034adf0). That may wait, so it must not run in the button thread.

**The others:** 5420Xnu (`xnushim5420/battery.c`) and m0xnu (`tools/xnushim/drivers.c:523`) make an `IOPMPowerSource`, attach it to their GPU driver, register it and set the properties, every 5 s in 5420Xnu. Both report percentage and charging as working. Both have a chip that calculates the percentage, and both set
`AtCriticalLevel` (3 % and 2 %) and change charger settings. We do neither.

### Battery level, as built (`bat1.img`, 2026-12-28; passed in the emulator, wrong level on the phone)

- **Measuring** (`xnu/battery.c`, called by the button thread as the last thing in each 8 ms round): once a second both references, the battery, the current's zero, its 25 mV reference and the current, then the lines. One step per round, no waiting; a lost transfer repeats the step, five in one
  measurement give it up. It writes `0x190`, `0x192` to `0x194`, `0x197` to `0x19B` and the line selector `0x1C0`, nothing else. The first line in the log shows `0x224` and these registers as the bootloader left them.
- **Level:** voltage minus current times 219 mOhm, averaged over 32 measurements, then LG's table at 25 degrees. The number moves when the level is more than 0.8 % away from it. The temperature isn't measured.
- **Charging:** plugged in (USB or wireless), and either the chip says fast or trickle charging or more than 50 mA flow into the battery (4 measurements; it ends below 20).
- **iOS:** a thread of its own makes the `IOPMPowerSource` after the first 4 measurements, attached to the GPU's service as in 5420Xnu, and tells it changes at most once a second, otherwise once a minute. Without `--gpu` there is nothing to attach it to, so iOS shows no level then.
- **`TimeRemaining` is always 0** (unknown): with 1 to 19 minutes `powerd` sends a low battery warning (0xabcc to 0xade4) [source]. `AtCriticalLevel` and `AtWarnLevel` are never set. So iOS won't switch off by itself when the battery is empty.
- **Test:** `probe/emulate_buttons_all.sh firmware/build/bat1`, 25 runs. The buttons and the battery run together, iOS's thread in turns with them; 200 s with a battery that is used, charged, unplugged and nearly empty. The level is compared with the table in the kernel's source. All pass, and the four mistakes in the model
  are noticed. It found one mistake: a chip that lost one answer at the start, or one in each measurement, gave no level at all.
- **Not shown by it:** how the real converters behave (their times are guesses), the sign and size of the real current, whether the lines say charging without Linux's setup, and what iOS does with the service.
- Earlier suites on `bat1`: kernel part 29, programs 17, OpenGL, Mesa, display 154, light 14, storage and `touchd_test`: the same results as `btn3`. Not repeated, because nothing they check has changed: `mesa_drm_test.sh`, `quartz_shaders.sh`.
- Built with touchd-btn3, mesatest-gl1b, glbundle4, rootfs-btn3.hfsx, `--direct --seconds 280`. Copies from before: `firmware/build/before-bat1`.

#### Phone run m5-m-1 (`bat1.img`, 2026-12-28): the level is wrong, the measuring is right

- **Not passed.** iOS showed 59 % at 8 s and 24 % at 280 s. Linux: 68 % about an hour before, 67 % two minutes after. The pass condition was within 10 points [measured].
- **What works:** iOS shows the battery and the bolt; pulling and plugging in the cable shows within seconds [seen by the user; log]. 279 of 280 measurements good, one not finished at a report, none dropped. 0 lost jobs, 0 faults, 0 underruns.
- **The voltage and current are right** [measured]: last values 3664 mV with 345 mA out of the battery. Linux's own first reading right after (its boot log): 3657 mV with 326 mA out.
- **Why the level is wrong:** the battery's voltage falls much more under load than 219 mOhm explains, and goes on falling for minutes. From Linux's log: 3657 mV at 326 mA out, 4119 mV at 228 mA in, so about 0.8 Ohm over two minutes. No fixed resistance fits both the start and the end of the run.
  Averaging over 32 s doesn't help. The table at rest is fine.
- **How Linux gets it right** [source: `pm8921-bms.c`, `read_soc_params_raw`, `calculate_cc_uah`]: the chip keeps the last voltage measured at rest (output 5) and counts the charge since then (outputs 3 and 4), read through `0x230`/`0x231` after choosing the output in `0x224`
  (bits 2 to 4; one more bit holds the values meanwhile). Level = table(rest voltage) minus counted charge / 2100 mAh. With this run's values from Linux's log: 3892 mV is 59.6 %, counter `0xfd4d881c` is 186 mAh into the battery, together 68.5 %; Linux says 65 % after taking off
  the charge it calls unusable. The counter went on through the restarts, so it can be read under iOS [measured, for this one run].
- **The battery isn't charged under iOS** [measured]: 326 to 422 mA flowed out for the whole run, with the cable in and without it, and the chip's charging lines were 0. iOS still draws the bolt, because it is told that the cable is in.
- **The switch "Battery Percentage" does nothing** [source]: `-[SBStatusBarStateAggregator _updateBatteryItems:]` (0x3f7ee8) shows the number if `showBatteryLevel` is set, or if `hasGasGauge` and `showBatteryPercentage` are both true. `hasGasGauge` is MobileGestalt's `gas-gauge-battery`
  (function 0x20bb4f14), which looks for a service of the class `AppleHDQGasGaugeControl`, the driver of the iPhone's own chip. We have none. `showBatteryLevel` has the setting `SBShowBatteryLevel` (0x167ea) and needs no such service [not tried].
- **Longest battery step 84.8 ms**, longest button round 119 ms, both in the first 10 s; later rounds 10 to 40 ms. The time includes other threads running in between, so this is probably the busy start, not the chip [unverified]. The emulator had 30 us.
- **btn3's open checks weren't done:** no button was pressed (all counts 0), and there was only one short stretch of scrolling, too little to compare with m6-q-1.

### iOS sends the screen to sleep

In run m5-e-1 the "Hello" screen froze at about 115 s: two swaps without a picture (iOS turning the screen off), then none, while the kernel and vsync went on
[measured]. Our driver keeps the last picture, so it looks like a hang, and no button wakes it. 5420Xnu met the same [reported].
SpringBoard (`SBBacklightController`) [source: its code]: `_nextIdleTimeDuration` (0x415918) and `_nextLockTimeDuration` (0x415b38) respect `SBAutoDimTime` and `SBAutoLockTime`
below 0, but the lock screen's own delay (0x4168d8, 0x4169d0) uses `defaultLockScreenDimInterval`, with no check of those settings seen. iOS's data migration also
removed `SBAutoLockTime` from our settings. Both ways go through `_userEventsDidIdle` (0x418518), which `tools/patch_rootfs.py` now makes return at once.
With that the "Hello" screen stays animated and goes through its languages [seen by the user, m5-f-1].

### Skipping the setup assistant

`SetupDone` in the settings isn't enough. `-[SBSetupManager updateInSetupMode]` (0x16b100) also asks `BYSetupAssistantNeedsToRun` and `brickedDevice` [source: its code]. With only
the second one answered "no", setup still started (m5-f-1). `tools/patch_rootfs.py` now makes it take the way for a system without `Setup.app`, and iOS goes to the Home screen [seen by the user, m5-g-1].
It skipped the lock screen because of our own setting `SBDontLockAfterCrash`: SpringBoard's start (0x12f1c) unlocks when it is set [source]. With that ignored the lock screen shows
[seen by the user, m5-h-1].

### Speed without a GPU driver

[measured, 10 s intervals; processor time from samples at each tick]

(The shares in this table count thread switches rather than time, see "Why it is slow".)

| | Pictures per second | `backboardd`'s share | touchd asks per second |
|---|---|---|---|
| Home screen, idle (m5-g-1) | 0 | 0 % | 105 |
| Scrolling in Settings (m5-g-1) | 15 | 76 % | 22 |
| Lock screen, only its moving text (m5-h-1) | 15 | about 90 % | 11, in spite of nice -20 |
| Home screen after unlocking, something moving, no shine (m5-i-1, 110 to 160 s) | 20 | 24 % | 91 |
| Settings, "About", idle (m5-i-1, 230 to 300 s) | 0 | 0 % | 110 |
| Lock screen being unlocked, 1026 MHz (m7-d-1, 90 to 100 s) | 4 (36 in 10 s, not all of it moving) | 75 % | 59 |
| Home screen, something moving, 1026 MHz (m7-d-1, 100 to 120 s) | 18 | 25 % | 94 |
| Scrolling in Settings without a pause, 1026 MHz (m7-d-1, 130 to 150 s) | 14.5 | 88 % | 19 |
| The same, timed properly (m7-f-2, 160 to 190 s) | 14.1 | 81.5 % | |

Copying a picture to the screen's buffer takes 6.4 ms of that. In m5-i-1 the unlocking itself (90 to 100 s) took 46 % for `backboardd`. What moved on the Home screen from 110 to 160 s
isn't known; it stopped when Settings opened. Without the shine there is time left: 63 % for the kernel, mostly idle.

#### Why it is slow: it computes, half of it in three loops written for correctness, not speed

**1. Surfaces that aren't cached: true, but not the cause.** Addresses unshifted [source: disassembly of QuartzCore 0x22f01000 and IOSurface 0x80611000]:

- `backboardd` draws with QuartzCore's software renderer (`CA::OGL::SW`, 0x22fd5740 to 0x22fe2f00). It reads the programs' surfaces at their mapped address (`prepare_texture`, 0x22fd6300)
  and blends straight into the screen's surface (`make_buffer_current`, 0x22fdbc4c).
- The screen's surfaces: `IOMFBDisplay::create_surface` (0x23002e34) asks for cache mode 0x100, not cached, or 0x400 if a flag is set. The programs' surfaces: `create_surface_options`
  (0x22f9e6c0) asks for 0x400, write-combined. IOSurface keeps the mode at +0x88 (stored at 0x80612d24) and uses it for the memory (0x80613d72) and the programs' mapping (0x806154ca).
- `CACHED` in `xnu/build.py` makes the mode always 0; `--uncached` leaves it as Apple has it.
- Run m7-e-1 (`cached.img`) [measured]: mode 0 on the logged swaps, no wrong pixels seen, the copy to the screen 3.4 to 3.7 ms instead of 4.8 to 5.0. But scrolling gave 11.9 to 14.2 pictures
  per second against 14.2 to 14.8 in m7-d-1, and it didn't feel smoother.

**2. Drawing split over two threads on one core: doesn't happen** [source]. `scan_convert` (0x22fda458) splits a shape by `hw.ncpu`. That is `machine_info.max_cpus` (0x80459da0), written by
`ml_init_max_cpus` (0x80367670) with the count from `AppleARMCPU::start`, which caps the device tree's count with the boot argument `cpus` (0x8054c396 to 0x8054c3a8). With `cpus=1` it is 1.

**The samples up to m7-e-1 can't be used as time.** They were taken by the kernel's own timer. While scrolling it fires about 1,700 times a second (180 idle), and 87 % of `backboardd`'s samples are at the
one instruction where a thread switch allows interrupts again (0x800c8bb4, from `thread_continue`, 0x8002d7ee) [measured]. So they count thread switches, and the shares per program given for earlier
runs, such as 88 % for `backboardd`, are biased the same way. Why the timer is due at each switch isn't known. Of the samples in its own code most are in `image_sampler`, `scanline` and `memset_pattern4`.

**Run m7-f-1 (`measure.img`) panicked at startup, a mistake of ours** [measured]: a prefetch abort at 0x8110229c, status 0xf (no permission to run). Everything of ours outside `shim.c` is in the place
of the video encoder's driver (`DRIVER_AREA`), and that isn't executable yet when the first threads run. The new 1 ms timer fired in that time. Earlier images were only lucky that the kernel's first
tick came later. Since then `shim.c` calls nothing there until the kernel itself has run our storage driver, which is in the same area (`drivers_run`). Don't use `measure.img`.

**Run m7-f-2 (`measure2.img`) gives the answer** [measured]. It samples 993 times a second with the second timer (GPT, irq 18, TMR0+0x04), which has nothing to do with thread switches. While scrolling in
Settings without a pause (160 to 190 s, 1026 MHz, surfaces cached, 14.1 pictures per second):

- **The processor is never idle** (under 1 %). `backboardd` has 81.5 % of the time, Preferences 5 %, SpringBoard 3.5 %. The vsyncs between pictures vary from 1 to 8, so nothing waits for a fixed time.
- Of `backboardd`'s time (24,830 samples, 160 to 200 s): 37.6 % in two versions of `image_sampler<ARGB8_Host>`, 12.5 % in `scanline`, 7.1 % `memset_pattern4`, 3.4 % `scan_convert_thread`,
  16 % in the kernel. **So three loops are about 41 % of all processor time.**
- `hw.ncpu` is 1, as read from the source.
- The kernel's timer still fires about 1,500 times a second soon after a thread switch: it is set 32 to 63 counts (5 to 9 us) ahead. Who asks for that isn't known (only waits up to 16 counts were traced).
  The instruction where interrupts are allowed again (0x800c8bb0) has 7.9 % of `backboardd`'s time; how much of that this causes is [unverified].

**The three loops** in QuartzCore, addresses unshifted [source]:

| Loop | What it does for each pixel |
|---|---|
| `image_sampler<ARGB8_Host, unsigned, true, true, false, false>`, 0x22fdc32c to 0x22fdc392, loop from 0x22fdc352 | Copies one pixel. Limits x and y to the picture, multiplies for the row and loads one word, although the row stays the same if the step in y (+0x2c) is 0 |
| The same with `false, true`, 0x22fdc4cc to 0x22fdc5e2, loop from 0x22fdc500 | Blends four neighbours. Limits all four coordinates and does two multiplications for the row |
| In `scanline`, 0x22fd90fe to 0x22fd91cc | Divides the colour by its opacity, with a `vdiv` and three conversions there and back, also when the opacity is 255. That loop first computes 254.99998 / opacity (constants at 0x22fd94cc) |

`SamplerData`: +0 texture (+0 pixels, +8 bytes per row, +0x14 and +0x18 the largest x and y), +0x20 x, +0x24 its step, +0x28 y, +0x2c its step, all in 1/65536 pixel; r1 the number of pixels, r2 the target.

Rough estimate [calculated, not measured]: five times faster loops give about 21 pictures per second instead of 14, and 24 is the most if they cost nothing. 1512 MHz alone gives at most 21 (1.47 times), both
together about 31 at most. The rest needs the GPU. Not known yet: how often a row is copied 1:1 (step 65536), which is what makes the first loop a plain copy.

`tools/analysis/hot.py LOG firmware/n94-13G36/dyld_shared_cache_armv7` names the addresses of such a log. It finds the libraries' shift from the return addresses, each different one counted once.

### Processor speed

Probe: `speed_report` in `xnu/speed.c` (only reads; `logs/m7-a-1.txt`). Control: `tools/speedtest.c`, the same loop under Linux on the rescue image at speeds set through cpufreq.

- **Core 0 runs at 918 MHz** [measured]: 499 million additions per second in iOS, and Linux gets 499 at 918 MHz (208 at 384, 559 at 1026, 616 at 1134, 822 at 1512).
- **This chip: speed bin 0, voltage grade 4 ("faster")** [measured: fuse `0x007000C0` = `0x00011000`, and the rescue kernel's own log]. So table `tbl_faster`, plus 25 mV that Linux
  always adds (`boost_uv`): 1000 mV at 918 MHz, 1025 at 1026, 1075 at 1134, 1150 at 1512 [source: `acpuclock-8064.c`]. The rescue kernel uses exactly these [measured].
- **The core supply (PM8921 S5) is already at 1150 mV** when iOS runs [measured, in two places: core 0's voltage controller `0x02089010` and the power chip's register `0x025`, both `0xA4`;
  700 mV + 12.5 a step, source: `saw-regulator.c`]. That is what Linux uses for 1512 MHz on this chip, so the core voltage needn't change.
- Other supplies [measured]: "dig" S3 1050 mV, "mem" L24 1050 mV, the PLLs' switch LVS7 on. Linux wants 1050 mV on both for a processor PLL up to multiplier 42 (1134 MHz) and an L2 up
  to 648 MHz, and 1150 mV on both above that, "mem" raised first (`get_src_dig`, `l2_freq_tbl`, `increase_vdd`). Those two go through a request to the power processor (`rpm.c`);
  its status words for them read 0, also under Linux, so read the power chip instead (`0x1E0`, `0x0DC`).
- L2: choice 0 on both of its switches, not the 384 MHz source that Linux selects (`sec_clk_sel` 2). Which clock that is, and its speed, are unknown. Linux moves the L2 to 384 MHz before
  it sets any voltage (`hw_init`) [source]. A read from the L2 takes 85 ns at 384 MHz, 43 at 648, 23 to 28 at 1134 [measured under Linux]; in iOS see the test below.
- **Nothing protects against heat** in the normal image. Only sensor 0 is on, without limits, and sensor 7 reads 0 [measured]. Linux lowers the speed from 60 degrees on sensor 7, looking four times a second
  (`board-mako.c:1368`, `msm_thermal.c`) [source]. Our idle doesn't sleep, so the core is always busy. Sensor 7 was at 43 degrees in the rescue system [measured].

#### First faster run: 1026 MHz, L2 at 648 MHz

`build.py --ramdisk FILE --speed-test`, `logs/m7-b-1.txt`, without the phone's storage and without any voltage change. [measured]

| | Million additions per second | One read from the L2 |
|---|---|---|
| As the bootloader leaves it | 499 | 60.7 ns |
| L2 at 648 MHz | 499 | 43.9 ns |
| Core also at 1026 MHz | 553 (Linux: 559) | 42.1 ns |

- 1240 checksums over 4 MiB, none wrong, 1228 of them with both faster, over 25 s under load. The hottest sensor went from 48 to 50 degrees.
- `set_clock` does what Linux's `init_clock_sources` does, in the same order. It runs with interrupts off, about 0.1 ms.
- The temperature limit works: `speed_tick` looks at all 11 sensors four times a second and goes back to 918 MHz at 60 degrees. With the limit set to 1 degree it did.

**iOS itself at this speed** (`build.py --fast`, `logs/m7-c-1.txt`, 300 s) [measured]: 553 million additions per second, no failed read or write, 48 degrees at most times and 53 at the
highest, so the limit never acted. Copying a picture takes 5.2 ms instead of 6.5. Scrolling in Settings (m7-d-1) stays at
14.5 pictures per second, against 15 at 918 MHz [measured; the scrolling itself wasn't the same]. `backboardd` needs about 60 ms for each picture, the copy 5 ms. So 12 % more clock gave
nothing visible. Memory may be the limit rather than the core [unverified]; 1512 MHz would then help little too.

## GPU (2026-12-27)

### How the two other projects do it [source]

1. **Kernel:** they keep Apple's PowerVR driver objects (`SGXDriver543`, its shared user client) and replace seven methods in their tables: start, stop, new client,
   client start and stop, external method, client memory (m0xnu `tools/mkxnu.py`, `if gpu:`). The driver name `IMGSGX543GLDriver` becomes `Mali400GLDriverEX`, same length.
   **All seven original values, and the name, match our kernel** [measured on our file]. 5420Xnu also replaces the client's close (slot 212), or a crashed program keeps its memory.
2. **Between the two:** 5420Xnu's kernel part has five calls: info, run a job and wait for it, log, map a program's memory for the GPU, unmap it. Each client gets a fixed 96 MiB piece of RAM.
3. **Program side:** a bundle in `/System/Library/Extensions`. `mali_gld.c` is what Apple's libGFXShared loads, `gles_mesa.c` connects GLEngine with Mesa, and a stand-in for libdrm
   turns Mesa's Linux calls into those five.
4. **Mesa** is built as static libraries with clang, Apple's linker and the Darwin headers that come with Zig.

**Use 5420Xnu's version as the base**, not m0xnu's: its Mali-400 shortcuts are switched off (`exy_lima_compat.h`) and it imports surfaces through Mesa's general interface. For us the stand-in for
libdrm has to be written anew, for `msm_drm.h` instead of `panfrost_drm.h`, and the kernel part too.

- Speed [reported]: 24 to 29 pictures per second while swiping, at 2560x1600, four times our pixels, with its display copy limited to one per 33 ms.
- Its mistakes to avoid: a missing symbol makes iOS fall back to software drawing silently; copying each picture back is slow, so surfaces must be shared from the start; black dashes 32 pixels wide are still
  open there, and look like the L2 problem we fixed in `xnu/caches.c` [guess].
- The root filesystem has 3 MiB free, so the bundle needs room made in the overlay. Its size isn't known yet.

### What ours needs so far [source: `reference/mako-kernel`]

| What | Value | Where |
|---|---|---|
| GPU registers | `0x04300000`, 128 KB; interrupt 112 | `board-mako-gpu.c:182`, `irqs-8064.h:125` |
| Power switch | `0x04000188`: bit 8 on, bit 5 clamp | `footswitch-8x60.c:44` |
| Order | bus ports open, bus clocks held up, switch on, 1 us, clocks on (core at 1.8 MHz), resets on, 10 us, clamp off, resets off, 30 us | `footswitch-8x60.c:472` |
| Core clock | `0x04000080` to `0x0400008C`, from PLL8 or PLL2 | `clock-8960.c:218`, `:3514`, `:3628` |
| Bus clocks | `gfx3d_p`, `gfx3d_axi`, and `gmem_axi`, which the core clock depends on | `clock-8960.c:607`, `:829`, `:1002` |
| Supply | S3 ("dig"): 128 MHz at 945 mV, **325 MHz at 1050**, 400 at 1150 | `clock-8960.c:383`, `:3586` |
| Memory protection | two units, `0x07C00000` and `0x07D00000`, 3 contexts each | `devices-iommu.c:210`, `:231` |
| Microcode | `a300_pm4.fw`, `a300_pfp.fw` | Linux 7.0.1 `a3xx_catalog.c` |

- **S3 is at 1050 mV on our phone [measured, "Processor speed"], so up to 320 MHz needs no voltage change.** 400 MHz would.
- Linux asks the power processor (RPM) for two things around the power switch: to open the GPU's two bus ports (`msm_bus_rpm.c:929`) and to hold the bus clocks up (`RPM_CTL` bit 6, `footswitch-8x60.c:448`).
  We can't talk to it, and needn't for the switch: the bootloader leaves it on [measured, below], and Linux skips all of that then too (`footswitch-8x60.c:485`).
- **There is no working chip number register on this GPU**: "Leave this function here to support any future GPUs that have working chip ID registers" (kgsl `adreno.c:1092`). The Nexus 4 kernel sets 3.2.0.0, .1 or .2
  from the version of the whole chip (`board-mako-gpu.c:280`).
- kgsl's order at a start (`adreno.c:1699`): power switch, core clock and `gfx3d_p`, bus speed, memory protection, soft reset if the power was already on, then the registers in `a3xx_start`
  (the same values as mainline's `a3xx_hw_init`), then the microcode.
- Bus speed per GPU speed (`board-mako-gpu.c`): 1000 MB/s at 128 MHz, 2000 at 200, 2656 at 320, 4264 at 400, also asked from the RPM. What the bootloader leaves is unknown.
- **Memory protection:** each unit needs `smmu_p` (AHB_EN bit 15) and `gfx3d_axi`. Linux resets both units, which leaves them off (SCTLR 0), then sends the GPU's 32 streams to contexts 0 (user, 0 to 15) and 1
  (privileged, 16 to 31), and gives each a page table in the processor's own short format, TTBR0 (`msm_iommu_dev.c`, `msm_iommu.c`). Fault interrupts 102 and 243.

### First test: is it on? (`build.py --gpu-test`, `xnu/gpu_test.c`)

Without iOS, without the phone's storage, without a voltage change. It shows the power switch and the clocks as found, and stops if S3 isn't at 1050 mV, PLL8 is off, or the power switch is off. Then it switches the bus
clocks on and the core at 27 MHz, resets the GPU, and checks that eight scratch registers keep 512 values and that the GPU's own counter (`CP_ALWAYS_COUNT`) runs at 27 MHz within 2 %. The same again at 128 MHz. At
the end it only reads the memory protection's registers.
In the emulator (`probe/emulate.py`, with a model of the clocks that works out the speed from the registers) it passes, and it fails with the switch off, the clock at half speed, or a dead scratch register (`--fault=`).
The model is ours, from the same sources, so it finds slips but not a wrong understanding of the hardware.

- Linux 7.0.1 in `~/Desktop/surface-rt/sources/libre-tegra_linux` already has freedreno's kernel part (`drivers/gpu/drm/msm`), its register lists, the clocks (`mmcc-msm8960.c`) and the memory protection (`msm_iommu.c`).

**Passed on the phone** (`logs/m6-a-1.txt`, one run, 5 s) [measured]:

- **The bootloader leaves the GPU's power switch on** (`0x300`: on, not clamped, and the retention bit 9), so the power processor isn't needed for it.
- Scratch registers: 2 x 512 values, none wrong. The GPU's counter: 27000 kHz at 27 MHz, 128001 at 128. So power, clocks, reset and register access work as in Linux's source.
- HW_VERSION reads 0, as expected from kgsl. HW_RELEASE `0x2ec00000`, HW_CONFIGURATION `0x00012494`, idle status 1.
- PLL2 (`0x07`: on, not in reset, not bypassed) already runs, so the source for 200 and 320 MHz is there.
- **The memory protection is not understood yet:** all registers read of both units are 0, also IDR, which has a field for the number of contexts (NCB) that can't be 0 on a working unit. No access faulted. So the reads
  probably don't reach the units, and SCTLR 0 doesn't prove that they are off. Their clocks were on as far as we know (AHB_EN bit 15 was set by the bootloader, `gfx3d_axi` by us). Linux checks each unit by writing: it lets it
  translate an address and wants PAR to become nonzero (`msm_iommu_dev.c:207`). That is the next check.
- Not tested: the GPU reading or writing memory.
- Zeros in IDR and REV may be normal: no Linux code here reads them, the number of contexts comes from the board files (`devices-iommu.c:365`) [source].

### Second test: microcode and memory (`build.py --gpu-memory-test`, `xnu/gpu_memory_test.c`)

**Passed on the second run, m6-b-2** (below); the first stopped at step 2 because of a wrong check. Same conditions as the first test: no iOS, no storage, no voltage change, 128 MHz. The switch-on code from the first test is now in `xnu/gpu.c`. It stops at the first failure:

1. Shows the power processor's version, bus speeds and bus halts (only reads its status page, `0x00108000`).
2. Protection units: Linux's reset and its own check (translate address 0, PAR must not be 0). In contexts 0 and 1, TTBR0 and ACTLR have to keep a value, and SCTLR has to read 1 while on and 0 while off. Both units then stay off, so the GPU uses physical addresses.
   If a unit doesn't answer, the GPU gets no memory, because nobody would know where its writes go.
3. GPU registers as in mainline's `a3xx_hw_init` (a script compared all 41 values with the source), microcode loaded and read back, `CP_ME_INIT`.
4. A command that writes a GPU register (proves that it reads memory), one that writes a number to memory, and the flush with a number and an interrupt that every real job ends with.
5. 4096 numbers, one command each, so the 32 KB ring wraps. The 12287 words around them must stay as they were.

The ring is at `0xB0000000`, the numbers at `0xB0100000`. In the emulator it passes, and it catches dead protection registers, a unit that can't be switched off, a wrong microcode word, commands that aren't read, numbers that don't arrive, one lost and one
in the wrong place (`--fault=protection|closed|stuck|microcode|read|write|lost|stray`). As before, the model is ours. If the protection answers but ME_INIT doesn't finish, a closed bus port is the first suspect.

**Run m6-b-1 stopped at step 2, so the GPU got no memory and no microcode** (`logs/m6-b-1.txt`) [measured]:

- Linux's own check passes on both units: PAR `0x11`, "fault" and "TLB miss" (`iommu_hw-8xxx.h:1748`), which is right for a translation without tables. So the units are there and clocked, and take commands in context 0.
- My extra check failed on both: TTBR0 of context 2 (written `0x12344000`) and CR (written `0x40`) read back 0.
- That check was badly chosen: Linux never uses context 2 of these units (`devices-iommu.c:650-674`) and nothing in it depends on reading CR. Each context has access control fields (CBACR: RWVMID, RWE, RWGE), which Linux
  sets to 0 for contexts 0 and 1 (`msm_iommu_ctx_probe`); I read before that. So context 2 and CR may simply be closed to us [unverified].
- What Linux does need to read back: SCTLR, ACTLR and TTBR0 of contexts 0 and 1 (`__program_context`, `kgsl_iommu_get_current_ptbase`) and M2VCBR (field by field in `msm_iommu_ctx_probe`). TTBR0, ACTLR and SCTLR work (m6-b-2, below).
- "is off: OK" in that log proves nothing, because it isn't shown that SCTLR can read anything but 0. The version of m6-b-2 sees it read 1 while the unit is on.
- The power processor's status page shows version 3, but 0 for the bus clocks, halts and shares, though memory clearly runs. So it doesn't tell whether a bus port is closed.

**Run m6-b-2 passed: the GPU runs its microcode and reads and writes memory** (`logs/m6-b-2.txt`, one run, 128 MHz) [measured]:

- Both protection units: TTBR0, ACTLR and SCTLR of contexts 0 and 1 keep their values, and both contexts go on and off. With them off, the GPU's addresses are physical.
- Microcode: 2304 + 288 words, none wrong when read back. `CP_ME_INIT` finished without an error.
- The GPU fetched commands from the ring, wrote a register, wrote one number, and did the flush with a number and an interrupt (seen in INT_STATUS; the interrupt itself, 112, wasn't taken).
- 4096 numbers, none wrong, nothing changed around them, 7.2 ms including the time the processor needs to write the commands to uncached memory. The ring wrapped. So the bus port is open without asking the power processor.
- **All global registers of the protection units read 0 to us, also M2VCBR and CBACR right after writing them.** So it isn't known whether our mapping of streams to contexts takes effect. It didn't matter here, with both contexts off.
  It will once addresses are translated: give both contexts the same table at first, so that it can't matter.
- AHB_ERROR read `0x9c` without an error interrupt. That is that register's own address in bytes (0x27 x 4), so probably just the last access [inferred].
- Not tested: address translation, drawing, the graphics memory (GMEM), interrupts, more than 128 MHz, the bus under load.

### Third test: page table (`build.py --gpu-table-test`, `xnu/gpu_table_test.c`)

**Passed on the phone, run m6-c-1** (below). Same conditions as before (128 MHz, no iOS, no storage, no voltage change). The code that runs commands is now in `xnu/gpu_run.c`, shared with the second test.

- Table and settings as Linux's `msm_iommu.c` (`__program_context`, `sl_4k`): the processor's short format, entries `page | 0xC36`, ACTLR `0x37072`, SCTLR 3, PRRR `0xff0a81a8`, NMRR `0x40e040e0`, table walks uncached. Both units
  and both contexts get the same table and address space number 0, because we don't know which context the GPU's accesses use.
- Steps: ask both units where all 72 pages are (V2PPR) before the GPU starts; ring, commands and numbers in scattered pages, commands through `CP_INDIRECT_BUFFER_PFD` across a page border; move three pages and flush with
  CTX_TLBIALL while the GPU is idle; then a write to an address without a page, which has to show up in FSR and FAR and land nowhere. That also shows which context the GPU uses.
- Whether the GPU goes on after the fault (FSR cleared, RESUME 1, as Linux does) is only noted.
- **Every GPU address is also free RAM**, and what lies there is a "do nothing" command (type 2). So a unit that ignored the table couldn't send the GPU to a controller. The emulator found that my first fill pattern
  broke this: read as commands, it wrote to random addresses.
- Emulator: passes, and catches a GPU that ignores the table, a page translated wrongly, a flush that does nothing, a fault that isn't reported, and the faults of the second test
  (`--fault=untranslated|walk|tlb|silent|...`). The model is ours.

**Run m6-c-1 passed: the GPU works through a page table with scattered pages** (`logs/m6-c-1.txt`, one run, 128 MHz) [measured]:

- All 288 answers of the units right (72 pages, two units, two contexts), before and after moving three pages.
- Ring, a list of 1464 command words and 2 x 488 numbers through scattered pages: every word right, nothing changed elsewhere, nothing at the untranslated addresses. CTX_TLBIALL while idle is enough after a change.
- The write to an address without a page landed nowhere. Unit 0, context 0 reported it: FSR `0x4001000a` (translation fault, permission fault, second level, stalled; `iommu_hw-8xxx.h:1748`), FSYNR `0x0f000003 0x00040542`.
- FAR said `0xb2140120` for a write to `0xb2140124`, so it gives the start of the bus access, not the exact word.
- Clearing FSR and writing RESUME 1 is enough: the GPU went on and wrote 488 more numbers correctly, without a reset.
- One write of the command processor went to context 0 of unit 0. That says nothing about the shaders, the texture reader or the other unit, so keep the same table in both contexts.
- Not tested: read faults, the fault interrupts (102 and 243), changing tables while the GPU works, cached pages.

### Into iOS: what the reading showed (2026-12-27, nothing built yet)

- **The kernel still has 4332 names** (`tools/analysis/syms.py`), so functions no longer have to be found by hand. For waiting: `assert_wait_timeout` `0x8002bbbc`, `thread_block` `0x8002c8d8`,
  `thread_wakeup_prim` `0x8002ca10`. For a program's memory: `IOMemoryDescriptor::withAddressRange` `0x8035a048`, `prepare` `0x8035d1e4`, `complete` `0x8035d26c`. [source]
- How a program reaches 5420Xnu's kernel part: the device tree's `sgx` node starts `SGXDriver543`; `IOServiceOpen` makes an `IMGSGXSharedUserClient` (from the property `IOUserClientClass`); its method 208
  gets the calls, 218 hands out memory, 212 cleans up, also when the program dies (`clientDied`, `0x8036e124`, calls it). [source]
- **Both projects leave two of Apple's methods in the driver that use fields only Apple's `start` fills:** `setProperties` (slot 43, `0x80df2f99`) and `copyProperty` (slot 40, `0x80df29ad`, for `GetGPUUtilization`,
  `SGXParamBufferSize` and five more names). A program that calls them could crash the kernel. Ours gets `IORegistryEntry`'s back: `0x8032dab5` and `0x8032dba9`. [source for the code, the crash is inferred]
- 5420Xnu puts a program's pages into the GPU's table with `pmap_find_phys` and doesn't hold them in place; it relies on IOSurface doing that. `prepare` does it properly. [source]
- 5420Xnu polls for the end of a job, m0xnu has a thread; neither uses the GPU's interrupt in the calls read. [source]
- Interrupts: 112 is active high (`kgsl.c:4128`). 102 and 243 are the non-secure fault interrupts of the two units (`devices-iommu.c`); 101 and 242 are the secure ones. All three go through `iack` in `xnu/shim.c`, which switches off any
  interrupt it doesn't know. The shim sets priorities but **no target processor**, so that has to be set for these three. [source]
- **iOS finds its GL driver by the class `IOAcceleratorES`**, of which `SGXDriver543` is a kind [reported by both projects], and loads `/System/Library/Extensions/NAME.bundle/NAME` with NAME from `IOGLESBundleName`
  (OpenGLES `0x2268b98e`, libGFXShared `0x22635752`). Apple's own PowerVR driver is still in the dyld cache at `0x2fef0000`, so with the name unchanged iOS would run it against our kernel part. [source]
- Linux too switches the page table and flushes only while this GPU is idle (`kgsl_iommu_default_setstate`). [source]
- Room: 12.6 of 148 KB of driver code used; the test program has the file of ptpd, 163696 bytes, 51081 used. RAM that neither iOS nor our code uses: `0xE0010000` to `0xFE9FEFFF`. [measured]

### Fourth test: interrupts, two tables, a stuck GPU (`build.py --gpu-queue-test`, `xnu/gpu_queue_test.c`)

**Passed on the phone on 2026-12-27, first run (`logs/m6-d-1.txt`).** Same conditions as the third test (128 MHz, no iOS, no storage, no voltage change). `xnu/gpu_queue.c` has what the kernel part will share: a page
table per program, the interrupts and the halt before a reset. The memory is at its final place (`GPU_...` in `xnu/layout.h`): ring `0xE1000000`, tables `0xE1100000`, eight pieces of 56 MB from `0xE2000000` to `0xFE000000`.

- Two programs, the first and the last piece, have different pages at the same GPU addresses (`0x91000000`, which is free RAM too). Their 1000 jobs take turns; each has to end with interrupt 112.
- Faults by hand first: writing FSRRESTORE should raise 102 and 243. Linux only writes 0 there, so it is a guess that this works, and only noted if nothing happens. It may be the only way to see 243, because the one fault so far came
  from unit 0. The secure lines 101 and 242 are watched too, because our writes to the routing register (CBACR) read back 0.
- Then 16 wrong writes at different addresses, which also shows whether the unit depends on the address.
- Getting stuck: `CP_WAIT_REG_MEM` for a number that never comes, in the form Android uses on this GPU (`adreno.h:707`) [source]. Then halt (`dispatcher_do_fault`), soft reset, microcode, and 1000 more jobs.
- Last a wrong read, the same command with mask 0, so any value ends it.
- The emulator now delivers interrupts, at the entry of `count()`, which every waiting loop calls. `probe/emulate_all.sh` runs all faults at once. 23 of the 25 faults stop the test; `nobyhand` is only noted, and `clock` is the first test's job.
  The second and third test, whose shared code moved to `gpu_run.c`, still pass and still catch their faults. The model is ours, so it can't show whether the hardware really does this.

What the run showed [measured]:

- **Interrupts arrive:** 2219 of line 112 for 2219 jobs, none empty, none before its number was in memory. Line 102 came 18 times (1 by hand, 16 wrong writes, 1 wrong read), 243 once, by hand. The secure lines stayed silent.
- **Writing FSRRESTORE does raise a fault** (FSR 2) on both units, so 243 is connected. But every real fault so far came from unit 0, context 0, whatever the address, so a real fault from unit 1 has still not been seen.
- **Two page tables:** no wrong answers, all 16 holes reported, and 2200 jobs taking turns between the two programs without a wrong word. Memory works at both ends, right up to `0xFE000000`.
- **A wrong write or read** gives one fault with the right address, lands nowhere, ends, and the GPU goes on.
- **A stuck GPU comes back** after halt, soft reset and microcode. Both units kept their tables, the old job didn't return, and 1000 more jobs were right.
- Writing two tables of 56 MB each takes 17 ms.
- Time per job: the log's 331 and 1028 us are both too high, because the test counted its last memory comparison (about 77 ms). Worked out from the runs of 1000 and 100 jobs, it is about 255 us, including the processor
  writing the list to uncached memory, so it says little about the GPU's own speed. Corrected in the source afterwards; `gpuqueue2.img` has the correction, `gpuqueue.img` is what ran.

### Design of the kernel part (step b, shown to the user on 2026-12-27; built, passed on the phone)

"First step of b" below has what changed from this design.

- **Code:** a new `xnu/gpu_client.c` in the driver area. It shares `gpu.c`, `gpu_run.c` and `gpu_queue.c` with the tests; these have to return errors instead of resetting the phone, and `REG()` needs mapped addresses in the kernel.
  The GPU is only switched on when a program first asks. Read supply S3 for it in `display_start`, before `touch_start()`: the touch thread uses the power chip's port afterwards.
- **Calls:** info, submit, wait, log, map, unmap.
- **Memory:** one page table per program, eight programs at most, each with 56 MB outside iOS's RAM (`GPU_SLICES`). Other memory is held in place with `prepare` and mapped page by page. Cached memory is flushed as a whole before and after a job.
- **Interrupts,** in `iack` (`xnu/shim.c`), with a target processor set: 112 wakes the waiting program; 102 and 243 note the address and mark the job as failed, and the GPU goes on. A job longer than 2 s leads to a reset of the GPU.
- **Hidden from iOS:** the service isn't registered, and the test program finds it through the registry. To check first in the kernel's code: that iOS really can't find it then.
- **Test:** `user/gputest.c`, started by a fork in `touchd`, `build.py --gpu`. Pass: PLAN.md, plus a killed program cleaned up 20 times and no display underruns.
- Method tables, all originals checked in our kernel [source] (Thumb: address + 1 when calling):

| Class | Table | Slots to replace |
|---|---|---|
| `SGXDriver543` | `0x80e012b8` | 90 start `0x80df1651`, 91 stop `0x80df26f5`, 146 newUserClient `0x80df51b1` (to `0x803397c1`), 40 and 43 as above |
| `IMGSGXSharedUserClient` | `0x80e01cc4` | 90 `0x80de0a35`, 91 `0x80de0b09`, 208 externalMethod `0x80de128d`, 212 clientClose `0x80de0ba1`, 218 clientMemoryForType `0x8036e199` |

- More functions: `thread` start `0x80042c14`; IOLock alloc, lock, unlock `0x8032969c`, `0x800c2ae8`, `0x800c2b78`; `getPhysicalSegment` `0x8035c2d4`; `current_task` `0x8003f97c`; IOService start, stop, registerService, terminate
  `0x80332405`, `0x80332409`, `0x80333001`, `0x803362d9`; set a text property `0x8032e299`. The driver's name `IMGSGX543GLDriver` is at `0x81211f1f`; `Adreno320GLDriver` is exactly as long.

### First step of b: does an unregistered service stay invisible? (2026-12-27)

**Yes for every lookup by class or property, no for a walk through the registry** [source: disassembly of our kernelcache]:

- `getMatchingServices`, `copyMatchingService`, `waitForMatchingService` and `addMatchingNotification` all go through `0x803335ac` with a wanted state. The walk over a class's instances checks it at `0x80306356` (`[service+36]`).
  The state bits are only set at `0x80337772` (`doServiceMatch`) and `0x80338a16` (`deliverNotification`), both part of the matching that `registerService` begins. `IOService::start` (`0x80332404`) only returns 1.
- `IORegistryCreateIterator` and paths do find it, and opening it (`0x8036fbd8`-`0x8036fc88`) doesn't check the state. That is how `gputest` gets to it.
- Who looks for `IOAcceleratorES`: OpenGLES (`0x2268b98e`, `0x2268bc2c`), Metal (`0x2265334c`), SpriteKit (`0x2cc018e6`), OpenCL (`0x323f39f2`), and outside the shared cache `coreduetd` and `ThermalMonitor`. All use lookups by class; the last two don't
  import a registry iterator. Files compressed by HFS weren't searched.
- For later, once it is registered: ThermalMonitor sets `SetMaxGPUUtilization` through `setProperties`, so slot 43 has to stay replaced.

Changes to the design:

- Comparing both tables with their base classes showed more of Apple's methods that use fields we don't fill. Also replaced: driver slot 116 getWorkLoop (`0x80df52d5` to `0x80333951`) and 192 setPowerState (`0x80df37f1` to `0x803455c1`), client slot 13
  free (`0x80de0ab5` to `0x8036e0cd`). Left, because harmless: driver 13 free (only calls super) and 137 message (returns 0), client 223 (only called by the externalMethod we replace). [source]
- The driver's personality has no `IOUserClientClass`, so our `start` sets it. [source]
- No "log" call: `kern.n4log` already does that.

### The kernel part as built (`xnu/gpu_client.c`, calls in `xnu/gpu_abi.h`, program `user/gputest.c`)

- One lock, one job at a time, the page table is switched only while the GPU is idle. A job over 2 s, or with more than 1000 wrong addresses, ends in a reset; the emulator showed that endless faults could otherwise starve iOS.
- Limits: 256 mappings per program, results of the last 64 jobs.
- Known gap: a program's 56 MB piece isn't cleared for the next program. (The GPU's own cache is emptied before every job since the drawing test; `gpuclient1.img` didn't do that yet.)
- `gputest` starts 36 s after `touchd`: hidden from iOS (with `IOPlatformExpertDevice` as positive control), 500 jobs, two programs at once, wrong addresses, a stuck job, 20 programs killed at work (one while stuck), and at the end interrupts + resets
  = jobs, 3 faults, 2 resets. It ends with `gputest: RESULT PASSED` or `FAILED` in the log.

**Checked in the emulator** (our model, so it finds slips, not wrong ideas about the hardware):

- `build.py --gpu-client-test` with a stand-in kernel: passes, and all 18 faults tried stop it.
- `probe/emulate_kernel.py FOLDER` runs the code of the finished image, entered through Apple's patched tables, with stand-ins at the kernel functions' addresses: passes (43 jobs, 42 interrupts, 1 reset), and the same 18 faults stop it.
- The first four tests were rebuilt with the changed shared code and still pass.
- **Not covered there, shown by the run on the phone below:** whether the real kernel functions do what the stand-ins do, `gputest` in iOS, interrupts through Apple's controller driver while iOS runs, and the effect on the display.

Build and run:

```
python3 -I user/build.py firmware/build/touchd-gpu --gpu
python3 -I tools/patch_rootfs.py firmware/n94-13G36/rootfs.hfsx firmware/n94-13G36/rootfs-gpu1.hfsx firmware/build/touchd-gpu
python3 -I xnu/build.py firmware/build/gpuclient1.img --emmc-root firmware/n94-13G36/rootfs-normal.hfsx --overlay firmware/n94-13G36/rootfs-gpu1.hfsx --normal-boot --display --fast --gpu --seconds 120
uv run --with unicorn probe/emulate_kernel.py firmware/build/gpuclient1
tools/run_image.sh firmware/build/gpuclient1.img logs/m6-e-1.txt 160 firmware/build/collect.img && python3 -I tools/screenshot.py logs/m6-e-1
```

Reading the log of that run (`logs/m6-e-1.txt`):

- `gputest: start`, then one line per test ending in `: OK` or `: FAILED`, with `gputest: WRONG: what, two numbers` before a failure, a line with the totals, and `gputest: RESULT PASSED` or `FAILED`. No RESULT line means it didn't finish.
- `[shim] gpu:` lines from the timer: early and lost have to be 0, and interrupts + resets = jobs. At the end 0 pages held.
- `[shim] display:` has to show 0 underruns. For comparison without the GPU, m7-d-1 (200 s, with touching) had 0 underruns and 579 late of 17969 vsyncs.
- `gpu: supply S3` is read early; in the bare test it was `0x98` (1050 mV).

If `adb` hangs although `lsusb` shows the phone: OpenSnitch probably held the adb server back (user, 2026-12-27). `adb kill-server` and a new start fixed it.

The shared files as they were before step b are in `firmware/build/before-m6b/` (there is no git yet).

### First run on the phone (`logs/m6-e-1.txt`, 2026-12-27): passed

All of this is [measured] unless marked otherwise. One run of 120 s, 1026 MHz, GPU at 128 MHz.

- `gputest: RESULT PASSED`, every test OK: hidden from iOS, one program, two at once, wrong addresses, a stuck job, 20 programs killed at work, nothing left of them, one program after all that, totals.
- 4585 jobs = 4583 interrupts + 2 resets; 0 early, 0 lost, 0 for nothing, 0 refused, 3 faults, 0 pages held at the end. The two resets are the two jobs made to get stuck (1524 and 2535);
  the microcode loaded again without errors and the GPU went on.
- Display: 0 underruns, 11 late of 7167 vsyncs (m7-c-1 without the GPU: 14 of 7171 at the same time). Both screenshots show the complete lock screen, the same as in m7-c-1. 52 degrees at most.
  The user watched the screen: "it just showed the lock screen".
- Time per job, with the program's own checking: 19.4 ms while SpringBoard was starting, 3.1 ms each with two programs at once, 1.26 ms alone at the end. Probably competition for the one processor [unverified].
- Flushing the whole cache takes about 0.55 ms (average of 9269) and happens twice per job, so it is most of what a small job costs. Drawing will need something cheaper than that for every job.
- **One flush took 760 ms**, against 1.5 ms at most in the runs before. The time is by the clock, and interrupts stay on (`xnu/caches.c`), so most likely another thread got the processor in the middle: SpringBoard was starting
  then. (Checked later: "Flushing less, and not under the lock".) It can't make data wrong, because the program waits in its call meanwhile. But `submit` and `wait_for_job` hold the driver's lock during the flush, so a program with
  low priority can keep others from the GPU for that long. To solve before `backboardd` draws with it.
- Still not tested: drawing, GMEM, cached pages, more than 128 MHz.

### Drawing a triangle: what the reading showed (2026-12-27)

Paths: `fd3_*` is `reference/mesa/src/gallium/drivers/freedreno/a3xx/`, the kernel files are in `reference/mako-kernel/drivers/gpu/msm/`.

- **No GMEM and no tiles needed at first.** Mesa can draw straight to memory on this GPU: `fd3_emit_sysmem_prep` (`fd3_gmem.c:732`), RB_MODE_CONTROL with GMEM_BYPASS, a linear buffer, and lines that are a multiple of
  32 pixels long (`fd3_resource.c:18`). [source]
- **The GPU's own cache (UCHE):** wait for idle, then write 0 and `0x90000000` to registers `0xEA0` and `0xEA1` (invalidate, everything). Mesa does it at the start of every batch (`fd3_emit.h:91`), Android's kernel at every
  change of program (`adreno_drawctxt.c:628`), mainline's kernel leaves it to the program. Ours belongs in the kernel part's submit, before the program's list. [source]
- **The end of our jobs is already right for drawing:** `put_flush` sends the same commands as mainline's `a3xx_submit` (HLSQ_FLUSH, wait for idle, CACHE_FLUSH_TS with number and interrupt). [source]
- **Our GPU is 3.2.0.1:** the rescue image reports chip version 1.1 [measured], which the kernel maps to that (`board-mako-gpu.c`) [source]. So Mesa's workaround for patch level 0 (`is_a3xx_p0`) isn't needed, and neither is
  Android's shader after power-on, which is only for the A330v2 (`adreno.c:1693`). [source]
- State for a draw: `fd3_emit_restore`, `fd3_emit_state`, `fd3_program_emit`, `fd3_emit_vertex_bufs` and `draw_impl` (`fd3_emit.c`, `fd3_program.c`, `fd3_draw.c`), roughly 100 registers. The shaders can go into the command
  list itself (CP_LOAD_STATE, SS_DIRECT). One of these registers, 0x10, was among those `configure()` protected; corrected, see the next part. [source]
- Pixel centres: Mesa moves the viewport by half a pixel (`fd3_emit_state`), so the expected picture depends on doing the same. [source]
- Android's kernel has two small shaders as numbers (`build_gmem2sys_cmds`), but the comments don't match the code everywhere (its vertex shader has no "end"), so better not to copy them.
- **Independent check without the phone:** Mesa has a stand-in for the kernel that accepts jobs and does nothing (`src/freedreno/drm-shim`, knows the 320) and can record every job (`FD_RD_DUMP`, `src/freedreno/drm/msm/msm_priv.h:121`).
  So this computer can give us Mesa's own commands and shaders for the same triangle; done, see the next part.
- Unknown: through which protection unit colours are written and vertices and shaders are read. All real faults so far came from unit 0, but only the command processor made them.

### The drawing test as built (`xnu/gpu_draw_test.c`, 2026-12-27)

**Mesa for this computer** (`firmware/build/mesa-host`, installed nowhere; `reference/mesa` is unchanged). The system's Python has to come first, hence the PATH:

```
PATH=/usr/bin:/bin meson setup firmware/build/mesa-host reference/mesa --wrap-mode=nodownload -Dbuildtype=debugoptimized -Dgallium-drivers=freedreno -Dvulkan-drivers= -Dplatforms= \
    -Degl=enabled -Dgles2=enabled -Dopengl=true -Dgbm=enabled -Dglx=disabled -Dglvnd=disabled -Dllvm=disabled -Dtools=freedreno,drm-shim -Dfreedreno-kmds=msm
PATH=/usr/bin:/bin ninja -C firmware/build/mesa-host
tools/analysis/mesa_triangle.sh                    # records tools/analysis/mesa_triangle.c into firmware/build/mesa-triangle, with a readable .txt
python3 -I tools/analysis/mesa_commands.py         # turns that into xnu/gpu_draw_commands.h
python3 -I xnu/build.py firmware/build/gpudraw.img --gpu-draw-test
probe/emulate_all.sh firmware/build/gpudraw stale guarded half hole swap gap twice spill tint gpuline faultline silent noresume walk untranslated
```

- Recording: `FD_GPU_ID=320`, `FD_MESA_DEBUG=sysmem,serialc` (straight to memory), `FD_RD_DUMP=full`. With `direct` (shaders in the list) Mesa crashes in `emit_shader`, so shaders are read from memory, which is its default anyway.
- The triangle takes 314 words in one colour and 288 with a gradient. We change only addresses, corners and the colour. The vertex shader is empty, the pixel shader four instructions.
- **Our list of protected registers was wrong for Mesa.** It came from mainline Linux and forbids 0x10 to 0x17. Mesa's first command on a 320 changes 0x10 (`fd3_emit.c:832`), which our GPU would have reported as an error. That list
  also leaves 0x18, the GPU's reset, open to every program. Android's (`a3xx_protect_init`, `adreno_a3xx.c:3956`) does the opposite in both cases, and `configure()` uses that one now. [source]
- `put_invalidate()` in `gpu_run.c` empties the GPU's cache; `submit` in `gpu_client.c` calls it before every list. What it costs by itself hasn't been measured.
- The test empties the cache with `put_invalidate()` from the second triangle on, with Mesa's own command for it taken out, because that is what the kernel part will rely on.
- **Emulator:** it has a small model of drawing (cache, the two shaders, top-left rule) and of the protected registers. It finds slips of ours, not wrong ideas about the hardware. All faults meant for this test stop it. The time it shows
  per picture means nothing.
- The kernel part with all faults: `probe/emulate_kernel_all.sh firmware/build/gpuclient2 switch clock protection closed stuck microcode read write stray lost untranslated walk tlb silent noresume gpuline faultline table reset nowait`
  (`probe/emulate_all.sh` takes the same list for `--gpu-client-test`). In zsh write the names out: a variable with all of them counts as one name.
- **Run again because shared code changed:** the four earlier tests, the kernel part alone (`--gpu-client-test`) and in the finished image (`gpuclient2.img`, `probe/emulate_kernel.py`, which now also checks that the cache is emptied before
  every job). All pass, and 19 of 20 faults stop the kernel part. The other, `clock`, is half the speed, which only `--gpu-test` measures. `gpuclient2.img` hasn't run on the phone.

What to look at in the log (`GPU DRAW TEST RESULT`, or `GPU TEST STOPPED: what`):

- `clock control` has to be `bffcffff`; `errors 00010000` would be a protected register, `PROTECT_STATUS` says which.
- `moved corners without emptying the cache`: "THE OLD TRIANGLE" shows that the cache matters. "the new triangle" means that the part after it proves nothing about `put_invalidate()`.
- `a picture without pages`: how many faults came from which unit. Line 243 (unit 1) had never been seen before this test.
- Only noted, can't fail the test: a triangle that reaches beyond the picture, the time per full picture, corners at an address without a page.

The shared files from before this are in `firmware/build/before-m6c/`.

### First triangles on the phone (`logs/m6-f-1.txt`, `gpudraw.img`, 2026-12-27): passed

One run of about 9 s with the start, without iOS, GPU at 128 MHz. All [measured] unless marked otherwise.

- **Every pixel right:** one colour (19279 pixels), gradient (5647 pixels, at most 0.50 of a step off, so only the rounding), shared edge (each pixel exactly once; all 192 on the edge went to the first triangle, as in the emulator's
  top-left rule), moved corners after `put_invalidate()`. Nothing around the pictures changed.
- **Emptying the cache is needed.** Without it the GPU drew with two old corners and one new one: exactly that mix gives the 10700 and 19793 differing pixels in the log (calculated afterwards). The two old corners are the first 64 bytes.
  That a cache line has 64 bytes fits, but one case doesn't prove it. [unverified]
- **Solved in m6-f-2 (below): 239 pixels outside that triangle were neither background nor the new colour**, only in this one picture without emptying the cache. The log doesn't have their values. Guess: the GPU writes whole lines, and the rest of a line came from
  the older picture in its cache. [unverified] If so, what the processor writes next to a picture while the GPU draws could get lost. To find out before pictures share pages with anything else: log some of these pixels.
- **A picture without pages:** 34 wrong addresses reported, 16 by unit 0 and 18 by unit 1, both in context 0, all within the picture. It ended after 288 us, nothing changed, and the next picture was right. So **line 243 works**, and drawing goes
  through both units. FSR is `0x4001000a` as in the earlier tests.
- **Corners without a page:** 2 wrong addresses reported by unit 0, nothing drawn, the job ended normally.
- **Time:** a full picture of 256 x 256 in one colour takes 181 us on average with everything around it (at most 196). By area, one layer over the whole screen (768 x 1280) would take about 2.7 ms at 128 MHz. That is an estimate for one plain colour;
  textures and blending cost more. [unverified]
- 62 jobs, 62 interrupts, no errors. Mesa's change of register 0x10 arrived.
- Still not tested: textures, blending, more than one triangle per job, GMEM, cached pages, more than 128 MHz, drawing from iOS.

### Drawing from a program in iOS, as built (2026-12-27; passed on the phone, below)

`xnu/gpu_draw_picture.h` has what both drawing tests share: triangles, which pixels they cover, and Mesa's commands with our addresses. The kernel part is unchanged since `gpuclient2.img` (byte for byte).

- **Bare test, new parts** (`gpudraw2.img`): the odd pixels with place and value, how many have the older picture's colour, and how many share 16 to 128 bytes with a drawn pixel; the processor writing beside a triangle while the
  GPU draws it, 20 times, with the number of lost words; 30 varied triangles. The first two are only noted.
- **The 239 odd pixels, calculated from the old log:** two old corners and the new third one give exactly its 10700 and 19793. If all lines of the older picture had still been in the GPU's cache, there would have been 245 odd pixels with
  lines of 16 bytes, 560 with 32, 1186 with 64. None is 239, so the count alone neither proves nor disproves the guess about whole lines.
- **`user/gputest.c`:** after the old parts and their totals, each picture goes once into the program's piece of GPU memory and once into memory of iOS mapped with GPU_MAP, together with its commands, corners and shaders: one colour,
  gradient, shared edge, moved corners, a picture without pages, one after it. Then two programs drawing 60 varied triangles each at once, one drawing beside one writing numbers, nothing left, totals. After every picture
  all 80 pages are compared. Mesa's own command for emptying the GPU's cache is taken out, so the kernel part has to do it.
- **`gputest` now runs in the emulator too:** `probe/emulate_program.py` loads the finished program beside the finished kernel part, with stand-ins for what it calls in iOS. A forked process runs to its end before its parent goes on, so
  nothing happens at the same time, and all programs get the first page table (so the fault `table` passes here; the kernel part's own test stops it).
- **Emulator results:** everything passes without a fault, also all earlier tests. Of 31 faults 27 stop the program; `clock`, `table`, `nocache` and `leftover` pass, the last two on purpose. `noresume` passes the table test, before these changes too.
  The new fault `leftover` is our guess about the odd pixels.

```
probe/emulate_all.sh firmware/build/gpudraw2 nocache leftover stale guarded half hole swap gap twice spill tint gpuline faultline silent noresume walk untranslated
probe/emulate_kernel_all.sh firmware/build/gpuclient3 --program=firmware/build/touchd-gpu2 nocache leftover stale guarded half hole swap gap twice spill tint
```

The shared files from before this are in `firmware/build/before-m6d/`.

### Second bare drawing run (`logs/m6-f-2.txt`, `gpudraw2.img`, 2026-12-27): passed

About 10 s with the start, same conditions as m6-f-1. 112 jobs, 112 interrupts, no errors. All [measured] unless marked otherwise.

- **The 239 odd pixels are leftovers of the older picture.** The same 239 came again. All have its colour and lie inside its triangle, in rows 160 to 184; in the 24 rows the log shows, each run goes from the new triangle's edge to pixel 143,
  the end of a 64-byte line. All 239 share 64 bytes with a drawn pixel, only 95 share 32. So without `put_invalidate()` the GPU writes whole lines of 64 bytes, partly with what it remembered of them. Why only these rows: probably the
  rest had already left the cache [unverified].
- **With `put_invalidate()` it doesn't happen between jobs:** the processor rewrote the whole picture before each of the other jobs, and every pixel was right.
- **Writing beside the triangle while the GPU draws:** 916 words written in 20 pictures, 0 lost. Weak evidence: at most 60 per picture, and only in about the first 31 of its rows. Until shown otherwise, a picture gets whole 64-byte lines for itself
  against the GPU, and whole 128-byte lines (the processor's L2) in cached memory; separate pages give both.
- 30 varied triangles right in every pixel, the first 30 of those `gputest` draws. A full picture takes 179 us on average. The picture without pages gave 16 + 18 faults again.

### First drawing from a program in iOS (`logs/m6-g-1.txt`, `gpuclient3.img`, 2026-12-27): passed

One run of 120 s, 1026 MHz, GPU at 128 MHz. All [measured] unless marked otherwise.

- **`gputest: RESULT PASSED`, every pixel right**, in the program's piece of GPU memory and in memory of iOS mapped with GPU_MAP (cached, scattered pages): one colour, gradient, shared edge, moved corners, the picture after a wrong address,
  180 varied triangles. Two programs drawing at once, and one drawing beside one writing numbers, are right too.
- A picture without pages: 34 wrong addresses reported each time, nothing else changed. As without iOS.
- All old parts pass with the changed shared code (GPU's cache emptied before every job, Android's list of protected registers), which had not run in iOS before.
- 5236 jobs = 5234 interrupts + 2 resets (the two jobs made to get stuck); 71 faults (3 + 2 x 34); 0 early, 0 lost, 0 for nothing, 0 refused, 0 pages held at the end.
- Display: 0 underruns, 17 late of 7170 vsyncs (11 of 7167 in m6-e-1). 53 degrees at most. The screenshots show the complete lock screen; the user, watching: "the lock screen looks normal".
- Time per picture with the program's own checking of 80 pages: 6.0 and 9.2 ms in memory of iOS, 19.6 ms in GPU memory. Probably because the processor reads GPU memory past its cache [unverified]. For drawing by the processor or copying
  back, that matters.
- Flushing the whole cache: 0.45 ms on average (10441 times), once 276 ms. Same problem as the 760 ms in m6-e-1, still to solve before `backboardd` draws with the GPU.
- Still not tested: textures, blending, several triangles in one job, GMEM, pages the GPU sees as cached, more than 128 MHz.

### Mesa in iOS: what the reading showed (2026-12-27, before building)

Paths: `drm/` is `reference/mesa/src/freedreno/drm/`, `fd/` is `reference/mesa/src/gallium/drivers/freedreno/`. [source] unless marked.

**Are our five calls enough? Almost: submit has to take several lists.**

- Mesa puts several finished pictures into one submit (`should_defer`, `drm/freedreno_ringbuffer_sp.c`), and a list that outgrows 32 KB continues in a second one (`fd_ringbuffer_sp_grow`), which relies on the state the first one set.
  As separate jobs, another program could come in between. A small list of ours that calls Mesa's doesn't work either: Mesa's list already calls a second one, and this GPU only has registers for two levels (`CP_IB1_*`, `CP_IB2_*`).
  Linux puts one call per list into the ring, in one job (`a3xx_submit`).
- The rest can be done in the program: buffers are pieces of the 56 MB, their GPU address is fixed, GPU number, tile memory (512 KB) and speed are constants.
- **Waiting:** our kernel part remembers 64 jobs and answers "bad argument" for older ones. `submit` returns only after the job before it has ended, so every job but the program's last one is over.
- **Freeing:** Linux keeps a buffer until the GPU is done with it. Mesa relies on that: it lets go of a job's buffers right after submitting. The stand-in has to hold pages back until the job has ended.
- Claim version 1.4 of the msm driver: from 4 on (`FD_VERSION_SOFTPIN`) Mesa writes final addresses itself, from 5 on it asks for more that we don't have.
- `fd_device_new_dup` duplicates the file number, so it has to be a real one (5420Xnu's invented 999 wouldn't work here). Mapping goes through the macro `os_mmap`: redirect that instead of replacing `mmap` for the whole program.
- Mesa's own fence is a CACHE_FLUSH_TS without the interrupt bit (`fd_pipe_emit_fence`). It doesn't raise our interrupt: `early` stayed 0 with Mesa's jobs. [measured, `logs/m6-h-1.txt`]

**Straight to memory or in tiles** (`fallback_use_bypass`, `fd/freedreno_autotune.c`): with a clear, more than 5 draws or several samples per pixel Mesa uses tiles in the GPU's own memory (GMEM), otherwise it draws straight to memory.
`FD_MESA_DEBUG=sysmem` forces the second. Pictures and textures are linear on this GPU unless asked otherwise (`fd3_screen.c`).
Recorded on this computer with the gradient triangle [measured]:

| | Buffers | Registers written | Of them protected by us |
|---|---|---|---|
| straight to memory | 11, 0.4 MB | 153 | none |
| in tiles | 23, 2.5 MB | 185 | none |

**Building:**

- 5420Xnu's patch is mostly for Windows and Panfrost. For us only the renaming of `float16_t` in the GLSL compiler matters. Mesa also leaves freedreno's `drm` folder out on Darwin (`src/freedreno/meson.build`), and libdrm (`meson.build`).
- Its compiler wrapper links with `-undefined dynamic_lookup`, which hides missing functions until iOS loads the program. Ours should fail at build time.
- Missing: headers for Darwin and libc++, both in `zig` (Arch `extra`, 0.17.1, the version line 5420Xnu names). With clang22, lld22 and llvm22-libs, which it pulls in, about 635 MB. We need only its headers.
- Not in iOS 9.3.5's libraries, so to be written: `clock_gettime`, `timespec_get`, `open_memstream`, `aligned_alloc`, `getrandom`, `dl_iterate_phdr`. Thread-local variables (`_tlv_bootstrap`) and compiler-rt are there. [measured, export lists of the dyld cache]

**Size:** Mesa for this computer is 23.5 MB of code and tables, with all Adreno generations and desktop GL. One table of the shader optimizer (`nir_opt_algebraic.c`) is 5.1 MB of it and stays. For us 10 to 15 MB [guess]. ptpd's file (164 KB) is far too small.

- `/usr/standalone/update/ramdisk/H4SURamDisk.dmg` is 49504396 bytes, uncompressed, in one piece (12087 blocks from 337705) [measured]. It is for installing updates. 5420Xnu deletes it (`mkrootfs.py`). Its catalog entry isn't executable; that is two bytes.
- **It doesn't fit into the boot image as it is:** the loader refuses a kernel part over 22.0 MB, it has 20.2 now, and `differences()` allows 1023 blocks (4 MB). The image's RAM disk slot is free in normal boots,
  took 20.8 MB before (`logs/m3-a-1.txt`) and is copied by the loader with a checksum, up to 64 MB. The copy costs iOS as much RAM as Mesa is big.
- The later OpenGL bundle needs a new file name in the catalog: `IMGSGX543GLDriver.bundle` only holds `Info.plist` and `_CodeSignature`.

### Mesa in iOS, as built (2026-12-27; passed in the emulator, and straight to memory on the phone, below)

**The parts**

| File | What it does |
|---|---|
| `user/gl/build_mesa.sh`, `mesa-ios.patch` | Mesa 26.2.4 from a copy (`firmware/build/mesa-src`) as static libraries, only freedreno and OpenGL ES 2 |
| `user/gl/ios-cc` (also called as `ios-c++`) | clang with Zig's headers and Apple's linker. A function that iOS 9.3.5 lacks stops the link |
| `user/gl/drm.c`, `kernel_ios.c` | in place of libdrm: answers Mesa's calls for Linux's msm driver, version 1.4, with our kernel part |
| `user/gl/missing.c` | functions iOS 9 doesn't have, such as `clock_gettime` |
| `user/gl/start.c` | starts Mesa without EGL |
| `user/gl/build_program.py` | links a program with Mesa, for iOS or for this computer |
| `user/mesatest.c` | the test program: `triangle`, `triangle-ios`, `many`, `many-ios`, `texture`, `blend`, `buffers`. `-ios` draws into memory of iOS |

The program is 13,851,071 bytes [measured], inside the 20 MB we set.

**Kernel part:** the sixth call `GPU_SUBMIT_LISTS` takes up to 512 lists (4096 bytes, more isn't handed over inside the call) and runs them in turn as one job. The other five are unchanged.

**What we learned**

- **`glFinish` isn't enough for memory of iOS.** Mesa looks at a number the GPU writes at the end of a job, sees that it is done, and never asks the kernel part. But only the kernel part empties the processor's cache, so the program
  could read old pixels. `drmAwaitJobs()` after `glFinish()` fixes it. The emulator's fault `unflushed` shows that the test notices. The later OpenGL bundle has to do the same. [source, and seen in the emulator]
- **Thread-local variables** work in iOS 9.3.5: its libdyld has the code (`0x204b7610`), which dyld calls for every new image. [source]
- **Mesa needs an `LC_UUID`** in the program: it reads its build number from there through `dladdr`, and crashed in the emulator as long as `dladdr` didn't find the program. Our program has one, and on the phone Mesa starts. [measured]
- **One register differs between this computer and ARM:** `RB_Z_CLAMP_MIN` is 0xFF000001 here and 0 there, because `fd3_emit.c` turns a negative number into an unsigned one, which C leaves open. Only a depth buffer would use it, and we have none.
  `mesa_compare.py` allows exactly this one.
- A mistake that draws the shared edge of two triangles twice only shows with blending, so `blend` now has two blended halves.

**The overlay** now travels in the image's RAM disk slot instead of the kernel part, up to 8192 blocks (32 MB). `read_root` in `xnu/storage.c` finds a block by halving the list instead of going through all of it.
`tools/patch_rootfs.py` takes the program as a 4th argument, puts it in place of `/usr/standalone/update/ramdisk/H4SURamDisk.dmg`, makes it executable and trusts its signature. The phone's own file stays as it is.

**Tests, all in the emulator or on this computer**

| Test | Result |
|---|---|
| `tools/analysis/mesa_drm_test.sh`: `drm.c` alone and under Mesa | passed, the mistakes built in are noticed |
| `probe/emulate_mesa_all.sh`: 7 tests straight to memory, in tiles, and without Mesa's recorder | 21 of 21 passed, all 30 compared recordings the same as on this computer |
| the same with faults | `gap half hole swap tint twice spill stale guarded gpuline unflushed` are each noticed by at least one test; `leftover` and `nocache` pass, as they should |
| kernel part with its faults, incl. the new `secondlist` and `order`; `gputest` with its faults; bare drawing test | as before |
| `probe/emulate_storage.py`: the finished image's own loader and storage driver read the volume | passed: 3415 blocks (13,987,840 bytes) in 722 requests; `shift last first damaged` are noticed |

`probe/ios_process.py` runs a program with iOS's real libraries from the dyld cache; memory, threads and locks are ours (`probe/ios_helpers.c`), and so are the system calls. **Not shown by this:**

- the pictures in tiles (only the commands are compared; the emulator doesn't draw them),
- anything that happens while a job still runs (a job is over as soon as it is submitted),
- iOS starting the replaced file: signature check, memory limits, real dyld. `gputest` starts it with `fork` and `execve`; in the emulator that call is only logged. It works on the phone [measured, below].

**Commands**

```sh
user/gl/build_mesa.sh
export IOS_LIBS=$PWD/firmware/build/ios-libs
python3 -I user/gl/build_program.py ios firmware/build/mesatest user/mesatest.c
python3 -I user/build.py firmware/build/touchd-mesa1 --gpu --mesa=triangle,triangle-ios      # --debug=sysmem,serialc is the default
python3 -I tools/patch_rootfs.py firmware/n94-13G36/rootfs.hfsx firmware/n94-13G36/rootfs-mesa1.hfsx firmware/build/touchd-mesa1 firmware/build/mesatest
python3 -I xnu/build.py firmware/build/mesa1.img --emmc-root firmware/n94-13G36/rootfs-normal.hfsx --overlay firmware/n94-13G36/rootfs-mesa1.hfsx --normal-boot --display --fast --gpu --seconds 160
# tests
probe/emulate_mesa_all.sh firmware/build/mesa1 firmware/build/mesatest [FAULT...]
uv run --with unicorn probe/emulate_storage.py firmware/build/mesa1.img firmware/n94-13G36/rootfs-normal.hfsx firmware/n94-13G36/rootfs-mesa1.hfsx [--fault=NAME]
tools/analysis/mesa_drm_test.sh
```

`sysmem` draws straight to memory, `serialc` keeps Mesa from using threads of its own. Copies of the shared files from before this step are in `firmware/build/before-m6e/`.

### First run of Mesa on the phone (`logs/m6-h-1.txt`, `mesa1.img`, 2026-12-27): passed

[measured] Mesa reports "FD320, OpenGL ES 3.0 Mesa 26.2.4". Straight to memory, without Mesa's own threads:

| | Pictures | Time with starting Mesa and checking | Most GPU memory |
|---|---|---|---|
| in GPU memory (`triangle`) | plain and gradient, right in every pixel | 597 ms | 480 KB |
| in memory of iOS (`triangle-ios`) | the same | 143 ms | 224 KB |

- `gputest` passed before it, as in m6-g-1. In all 5027 jobs, 5025 interrupts, 2 resets, 71 faults (all made on purpose by `gputest`), 0 early, 0 lost, 0 pages held, 0 display underruns, 53 degrees at most. Lock screen reached (screenshot).
- iOS starts the program that replaces `H4SURamDisk.dmg`. 14680 blocks came from the image, none wrong.
- The longest flush of the whole cache was 51 ms this time (276 ms in m6-g-1, 760 ms in m6-e-1).

### Second run of Mesa on the phone (`logs/m6-i-1.txt`, `mesa2.img`, 2026-12-27): passed

All seven tests of `user/mesatest.c`, each in three ways, 21 in all: straight to memory, in tiles, and in tiles with Mesa's own threads. So a failure shows which part is to blame. `user/build.py --debug` takes several ways with `/` between them:

```sh
python3 -I user/build.py firmware/build/touchd-mesa2 --gpu --mesa=triangle,triangle-ios,many,many-ios,texture,blend,buffers --debug=sysmem,serialc/gmem,serialc/gmem
```

The rest is as for `mesa1`, with `mesa2` in the names. Passed in the emulator: storage, kernel part and `gputest` with all faults, Mesa in all three ways. The emulator doesn't draw tiles, so their pictures were first seen on the phone.
Copies from before this change: `firmware/build/before-m6g/`.

[measured] All 21 passed: pictures right (blending within 1 of 255), also in tiles and with Mesa's threads. In all 5312 jobs, 5310 interrupts, 2 resets, 71 faults (all made on purpose by `gputest`), 0 early, 0 lost, 0 pages held,
0 display underruns, 53 degrees at most, lock screen reached (screenshot).

- GPU memory at most: 0.2 to 0.6 MB straight to memory, 2.2 to 2.7 MB in tiles; `buffers` (300 buffers in 5 jobs) 9.2 MB and 13.0 MB. A program's piece is 56 MB.
- A test takes 76 to 732 ms with starting Mesa and checking. That says nothing about drawing speed, which hasn't been measured.
- **The long flush is back:** the longest one took 758 ms (51 ms in m6-h-1). It has to go before iOS's own graphics use the GPU, because the driver holds its lock meanwhile.

### Flushing less, and not under the lock: what the reading showed (2026-12-27, nothing built yet)

**The 760 ms: the thread didn't have the processor.** [measured, from the old logs; which thread it was is open]

- Our sampler counts 993 times a second whose program is running. `gputest` shows up as a second `ptpd` (pid 89 or 90), because it has that program's file. From 50 to 60 s:

| Run | Flushes | Their time by the clock | Longest | Samples of `gputest` (about 1 ms each) |
|---|---|---|---|---|
| m6-e-1 | 233 | 853 ms | 760 ms | 114 |
| m6-i-1 | 251 | 1392 ms | 758 ms | 117 |
| m6-h-1, for comparison | 243 | 90 ms | 1.3 ms | 122 |

- The same work and the same processor time, so the extra 760 to 1300 ms went by while others ran. SpringBoard has 5900 to 6000 of the roughly 9900 samples then. All samples together are as many as in m6-h-1, so no interrupts were lost.
- m6-i-1 had more than the one long flush: without it, the other 250 still took 634 ms.
- Not known: whether the longest one was the driver's. About 48 of the 251 are Apple's own calls, without our lock. Why 760 and 758 are so alike is a guess: the same point of the same start.
- The kernel takes the processor from a thread inside kernel code if the preemption count is 0 and the "urgent" bit is set (`0x800c6818` to `0x800c6868`). `flush_whole_cache` doesn't raise the count. [source]

**The lock** (`0x800c2ae8`, slow path `0x800c2d40`) [source]: a thread that has to wait for it lends the holder its priority, at least 31 and at most 95 (`0x800c2dec` to `0x800c2e62`), until the holder gives it back (`0x800c30b2`). So a waiting
`backboardd` pushes a weak holder on. It doesn't help while nobody waits, or while the holder itself sleeps.

**The flush isn't the longest time under our lock.** [source: `xnu/gpu_client.c`]

- `wait_idle()` sleeps with the lock held until the job before has ended, up to 2 s if it is stuck. `submit`, unmap, open and close all call it.
- `map()` calls `prepare` with the lock held, which may read pages from storage. `open_client()` fills a page table, about 8 ms (17 ms for two, m6-d-1).
- GPU_UNMAP doesn't flush at all, and GPU_WAIT doesn't for a job it has forgotten (more than 64 jobs ago), although `drm.c` then takes it as ended. Not seen to go wrong so far.

**How others do it** [source]

- kgsl: by address, per buffer, when the program asks (`kgsl_ioctl_gpumem_sync_cache`, `kgsl_cache_range_op`). Uncached and write-combined buffers are skipped, and from a threshold on it flushes everything (`kgsl.c:3071`).
- 5420Xnu: as ours now, everything before and after each job, under one lock (`xnushim5420/gpu.c:641`). m0xnu: its GPU memory is mapped uncached, so no flush per job.

**Flushing by address reaches Krait's L2.** Linux uses only `mcr p15, 0, x, c7, c14, 1` in 64-byte steps (`cache-v7.S`, `v7_dma_flush_range`), and Krait selects no separate L2 driver [source]. `forget()` in `xnu/display.c` does the same for uncached
surfaces, with right pictures [measured].

- This kernel's own: `0x800bd224` (address, bytes) in 32-byte steps; `0x800bc6e8` in front of it also takes physical addresses, through the kernel's fixed mapping of RAM. `IOFlushProcessorCache` leads there. [source]
- Through that mapping it doesn't matter which program is running, or whether it has unmapped the memory meanwhile. Cleaning and invalidating a line never loses data, so a page too many does no harm.
- **Cost:** about 21 ns per line, 0.34 ms per MB [estimated: copying a frame took 4.89 ms with `forget()` in m7-d-1 and 3.62 without in m7-e-1]. Everything takes 0.37 to 0.55 ms. So by address pays off up to about 1 MB; a full-screen picture (3.75 MB) would take 1.3 ms.
  For the screen's surfaces the answer is write-combined memory, which iOS asks for anyway (`CACHED` in `xnu/build.py` turns that off).

### Flushing less, and not under the lock, as built (2026-12-27; passed in the emulator and on the phone)

Image `firmware/build/flush1.img`. Copies from before: `firmware/build/before-m6j/`. The calls in `gpu_abi.h` are unchanged, so Mesa's part and `drmAwaitJobs()` are too.

- **By page:** `flush_page()` in `xnu/caches.c`. `flush_for()` in `xnu/gpu_client.c` takes a program's pages from the GPU's page table. Above 256 pages (1 MB, from the estimate above) it flushes everything.
- **Without the lock:** the flush before a job comes before the lock is taken, the one after it when the lock is given but before the program hears that the job is over. Also without it: waiting for the job before, `prepare` and `complete`,
  filling and clearing page tables. After each of these the driver looks again whether the program is still there.
- A place whose program is coming or going is marked `BETWEEN`: no jobs, no maps, and nobody else gets it. Unmap and close only wait for the program's own job, no longer for others'.
- **Two gaps closed:** GPU_UNMAP flushes, and GPU_WAIT also flushes for a job whose result is forgotten.
- Still under the lock: switching the GPU on, a reset, and entering the pages of new memory into the table.
- **New in the log:** `lock, times and longest us` per call. The first number is the longest hold in which our sampler (once per ms) saw no other thread; in brackets the longest one with another thread in between, and about how many ms of it the holder was without the processor.
  The longest flush of everything now says that too, with the process and the caller's address.

**Tests**

- `gpu_client_test.c` has a second thread that unmaps, submits, closes or comes in while the first one waits. 15 mistakes built into copies of the driver were all noticed, among them the driver from before.
- `probe/emulate_cache.py`: the program and the GPU see two copies of memory that only a flush brings together, so a missing flush gives wrong data. New faults: `nobefore unflushed early onepage`, and `firstmap` for the kernel part only.
- `gputest` has a new part, "much memory" (576 pages), which takes the way of flushing everything.
- All earlier tests and faults give what they should, incl. the five bare tests, storage, Mesa (21 of 21, commands the same) and `mesa_drm_test.sh`.
- **Not shown by the emulator:** real caches, real thread switches, and what a page costs. The phone run below covers these.

### The phone run (`logs/m6-j-1.txt`, `flush1.img`, 2026-12-27): passed

- `gputest: RESULT PASSED`, with "much memory" and 21 of 21 Mesa tests. 11439 jobs = 11437 interrupts + 2 resets, 71 faults (as in m6-i-1), 0 early, 0 lost, 0 pages held, 0 refused. [measured]
- Display: 0 underruns, 19 of 9571 vsyncs late. 53 degrees at most. Lock screen reached, and the run went on to its end at 160 s. [measured]
- **Longest time the lock was held** [measured], in us; the limit was 1000, apart from the last row:

| Call | No other thread seen meanwhile | With another thread in between |
|---|---|---|
| submit | 356 | 388 |
| wait | 49 | 360 |
| map | 209 | - |
| info | 140 | - |
| unmap | 33 | - |
| close | 8 | - |
| open | 1 | - |
| GPU on or reset | 4075 | 2732 |

- **Flushes for jobs** [measured]: 22581 by page (1449280 pages, 2847 ms) and 80 of everything. A page takes about 2.0 us, so 0.5 ms per MB by the clock, interruptions included (estimated before: 0.34).
  Everything takes about 0.43 ms without the longest one, so the two are equal at about 0.85 MB. The limit of 1 MB is close enough.
- **The longest flush of everything:** 9.1 ms, about 8 of them without the processor. It is the one before a job in `submit` (called from `0x811052e5`, before `take()`), so the lock wasn't held. This is the same effect as the old 760 ms, now harmless to others.
- **Time per job with checking**, compared with m6-i-1 [measured]: one program at the start 9.4 ms (21.4), alone at the end 0.32 ms (1.0), but two programs at once 8.0 and 8.2 ms (3.3 and 3.4).
  Probably the last is slower because the first part ended sooner, so this one fell into SpringBoard's start; before, it ran after that [unverified]. Both parts together took 8.8 s instead of 12.4 s.
- Not reached: iOS's own graphics using the GPU, more than 128 MHz, write-combined surfaces of iOS.

### Mesa behind iOS's own OpenGL: reading (2026-12-27)

Addresses are those of the iPhone 4S dyld cache, 9.3.5, unshifted. Everything here is [source] (disassembly or the projects' code) unless marked.

**How the two projects do it** (`reference/5420Xnu/gpu/`, `reference/m0xnu/gpu/ios-gl/`)

- One Mach-O bundle holds the 129 `gld*` functions Apple's loader wants (`mali_gld.c`), the link to Mesa (`gles_mesa.c`), generated jump code (`gl_tramp.S`, `gl_disp_entries.h`), a libdrm stand-in and Mesa.
  Installed as `/System/Library/Extensions/NAME.bundle/NAME`, ad hoc signed, its hash in the trust cache. NAME is the kernel driver's `IOGLESBundleName`, changed in the kernel to another name of the same length.
- **It goes around GLEngine for drawing.** GLEngine only creates the context. Then the bundle overwrites the function table inside EAGLContext's private memory (8300 bytes; GLEngine's context at +16, the table from +20) with Mesa's functions,
  and replaces EAGLContext methods: `getMacroContextPrivate`, `commonInitWithAPI:properties:`, `texImageIOSurface:...`, `presentRenderbuffer:`, `renderbufferStorage:fromDrawable:`, `+setCurrentContext:`.
- Failures are silent: any missing function or a non-zero answer means software drawing. The bundle must write its own log line for each stage.
- Their lessons [reported]: surfaces must be shared, not copied (icons stay blank, copying back is slow); a `glFlush` in the middle of a picture must be ignored; track the current context per thread; small surfaces don't start on a page;
  some surfaces are RGBA. 24 to 29 pictures per second for swipes on 5420Xnu; black dashes in the wallpaper are unsolved there.

**What GLEngine calls**

- Loading (`_gfxInitializeLibrary`, 0x22635620, once per process): `dlopen`, `gldGetVersion` must give 4, 1, 16 and an id within 0xFF00, all 129 names must exist, `gldCreateDevice` must return 0.
- Creating a context (`gliCreateContextWithShared`, 0x3042f854): `gldCreateContext` (index 13), on failure `gldDestroyContext` (15); then its state is set up. `gliSetInteger` goes on to `gldSetInteger` (24), `gliGetInteger` to `gldGetInteger` (25).
- The drawing functions call `gldUpdateDispatch` (18), textures, buffers, framebuffers, programs, fences and queries; those run only for functions that aren't replaced in the table. The list comes from a scan of all indirect calls
  in GLEngine by offset, so a call through an unusual path could be missing.
- `+setCurrentContext:` (0x2268ac54) only writes a thread's slot and calls nobody, so the bundle has to notice a change itself.

**How surfaces get there**

- Screen: `make_buffer_current` (0x22ff36a8) makes a GL_TEXTURE_2D (nearest, clamped), calls `attachImage:toCoreSurface:invertedRender:` (0x2268affc) and attaches the texture to a framebuffer object. It does that once per surface and keeps the result.
- Layers: `attach_surface_texture` (0x22ff230c) and `create_surface_from_iosurface` (0x22ff33d0; 0x1908, 0x80E1, 0x1401, so BGRA bytes).
- **Both end in `texImageIOSurface:target:internalFormat:width:height:format:type:plane:invert:`** (0x2268b20c), called as a message, so replacing that one method catches every surface. `mesa_own_texture()` in `user/gl/start.c` already does what it needs.
- End of a picture (`IOMFBDisplay::finish_update`, 0x23000fa4): `SwapBegin`, the layers, then `flush_command_stream` = `glFlush` (0x230015ae), then `SwapEnd` (0x230016f2). Our display driver doesn't wait for the GPU, so this `glFlush` must return only
  when all jobs are done and flushed (`drmAwaitJobs`). With a fence supported, `glFenceSync` comes before `SwapBegin` (0x2300103a).

**What backboardd needs before it uses OpenGL**

- No switch: OpenGL is on unless the environment has `CA_ENABLE_OGL=0`. `EAGLServer::renderer()` (0x22ffe5fc) tries Metal, then OpenGL ES 3, then 2. A context that can be created is enough. Without one it asks again at every picture and draws in software.
- Metal stays off: it needs the property `MetalPluginName` on the service (0x22653410), and our kernelcache doesn't contain that text [measured].
- OpenGL finds the kernel driver with `IOServiceGetMatchingService("IOAcceleratorES")`, so ours must be registered (`registerService`, 0x80333001). It is hidden so far.
- OpenGL ES 3 needs bit 0x20000 in the pixel format's mask. The projects leave it out (0x301), so ES 2 is used. We do the same.

**Where to put the bundle.** No new file is needed, so the volume's catalog stays as it is:

- `/usr/standalone/update/Trek.Release.bbfw`: firmware for the iPhone's modem, 20469566 bytes, one piece, not compressed [measured]. Nothing here uses it (CommCenter is off). Its name has 17 characters, exactly like `IMGSGX543GLDriver`.
- So: kernel text at 0x81211f1f becomes `Trek.Release.bbfw`, and libGFXShared's pattern `/System/Library/Extensions/%s.bundle/%s` (39 characters, offset 0x263b4fb of the cache) becomes `/usr/standalone/update/%s`. `patch_rootfs.py` already edits and re-signs the cache.
- Blocks in the overlay: 3415 now (with mesatest), about 3400 more for the bundle, 8192 allowed.
- Unverified: whether sandboxed apps may load a program from there. It only matters once apps use the GPU.

**Limits that matter**

- Kernel part: 8 programs, 56 MB of GPU memory each. Shared surfaces don't use that, they lie in a 224 MB window per program, but at most 256 of them. How many backboardd uses isn't known.
- More than 256 pages shared means the whole cache is flushed per job, about 0.43 ms. backboardd will always be above that. Fine for a few jobs per picture; the write-combined surfaces (`CACHED`) can wait.
- Mesa's speed at 128 MHz isn't measured.

### Mesa behind iOS's own OpenGL, as built (2026-12-27; passed in the emulator; phone run below)

**The parts**

- `user/gl/gl_driver.c`: the 129 `gld*` functions. Only programs in `GL_PROGRAMS` (now just `ptpd`, our test) get a device; all others get 10015 and go on in software.
- `user/gl/gl_glue.c`: contexts, surfaces, `glFlush` that waits (`glFinish` and `drmAwaitJobs`), and four replaced methods of EAGLContext. Log lines start with `gl:`; a failed job is reported at once (`BAD JOB`).
- `user/gl/gl_table.py` makes the table from Apple's own code. `user/gltest.c` is the test, a part of touchd (`user/build.py --gl=surface,layers,copied,contexts,many`), started by `gputest.c` after the Mesa tests.
- Kernel: `xnu/build.py --gl` registers the driver (`registerService` 0x80333001) and changes `IOGLESBundleName` (0x81211f1f) to `Trek.Release.bbfw`. Without `--gl` the image is as before. New in the report: pieces mapped, most by one program, how many found no place.
- Files: `tools/patch_rootfs.py ... TOUCHD PROGRAM BUNDLE`. The path in libGFXShared (0x2263b4fb) becomes `/usr/standalone/update/%s`.

**More from Apple's code** [source]

- `commonInitWithAPI:properties:` (0x2268a868) makes the share group, and with it loads the bundle, before it makes the context. So a program's first context is already inside the old method when the bundle replaces it.
- `gldUpdateDispatch` (called at 0x304a1676) gets GLEngine's own table and the changed bits, not the EAGLContext's table, and only when one of GLEngine's drawing functions runs.
- QuartzCore uses both `getMacroContextPrivate` and `setCurrentContext:`.

**Mistakes the emulator found, all fixed**

- The first context kept GLEngine's functions for everybody who uses the plain `gl` functions. Now `+setCurrentContext:` is replaced too.
- A deleted texture gave its surface back while commands with it still waited, so the next surface could get the same memory. Now iOS gets it back after the next `glFlush`, or after 64 of them.
- A thread that ended kept its Mesa context alive forever. `setCurrentContext:nil` now lets go of it.
- Mesa itself: `u_trace.c` never prepares a lock that it uses at every flush. On Linux zeros are good enough there, on iOS it is a real lock. Fixed in `mesa-ios.patch`.

**How it was tested**

- `probe/emulate_gl.py` runs touchd and the bundle with iOS's real libraries. The `gl` functions are Apple's own code from the cache, so they find our functions where Apple looks for them.
  Stand-ins: Objective-C, EAGLContext with GLEngine and libGFXShared, IOSurface. **Whether Apple's real ones behave like that only the phone can show.**
- The tests: triangles into a surface; layers of the processor over one another, one of them starting 128 bytes into a page; a surface the GPU can't read (rows of 20 bytes), which is copied; two contexts in turns, sharing a texture and in two threads; 300 layers that come and go.
- `probe/emulate_gl_all.sh` with faults: gap gpuline guarded half hole spill stale swap twice unflushed nobefore noflush oldtable refused missing. Each is noticed.
- Earlier tests again with `gl1.img`: all as before, including the bare ones (`gl1client`, `gl1draw`, `gl1queue`, `gl1table`, `gl1memory`) and an image without `--gl` (`gl1hidden`).
- The emulator now knows BGRA pictures, rows of any multiple of 32 bytes, and blending with the alpha already in the colours, as QuartzCore's layers have it.
- Not tested: QuartzCore's own shaders, which the emulator can't draw, and everything about speed.

**Open for the phone runs**

- Every `glFlush` waits for the GPU. If backboardd calls it in the middle of a picture, that costs time; the log shows how often and how long.
- Programs that are refused ask again at every picture. The bundle stays loaded, so that should be cheap [unverified].
- At most 256 pieces mapped per program. How many backboardd needs isn't known; the report will show it.

### First phone run of iOS's own OpenGL (`logs/m6-k-1.txt`, `gl1.img`, 2026-12-27): OpenGL right, but the run FAILED on an old test

**All five `gltest` tests OK, every pixel right** [measured]: through Apple's real EAGLContext, GLEngine and IOSurface, with 0 bad jobs. Only the surface that is meant to be copied was `COPIED`. `glFlush` took 1.6 to 4.4 ms in the first
picture of a program, and 0.46 ms on average in the test with two contexts. No program but `ptpd` got a device; the bundle doesn't log a refusal, so whether backboardd asked isn't in the log.

**What failed:** `gputest: WRONG: wait e00002c2 00000435`, so "two programs at once" and `RESULT FAILED`. It runs before anything with OpenGL.

- `e00002c2` for a job that was submitted means its result is forgotten: `results[]` in `xnu/gpu_client.c` holds the last 64 jobs of all programs together. [source]
- Job 1077 was the last one of the program that failed (its 307th). The other did all its 500, 230 of them after job 1077. [from the log: 2614 flushes by page = 2 x 1307 jobs, 500 of them from the test before]
- So the program got no processor time for at least 64 jobs of the other, between submitting and asking for the result. SpringBoard was starting (5611 of about 9900 samples). How long it was isn't measured. [the only way to this answer
  in the source; reproduced in the emulator, below]
- The gap was there before (m6-j-1 passed with the same code), and any run can hit it. The program's memory is flushed even then, so the pixels are right, but `drm.c` counts such a job as good: an error of the GPU could go unnoticed.
- Fixed in `gl1b.img`, below.

**Otherwise** [measured]

- 6240 jobs = 6238 interrupts + 2 resets, 71 faults, 0 early, 0 lost, 0 pages held, 0 refused; display 0 underruns, 17 of 9569 vsyncs late; lock screen complete in both screenshots; the run went on to its end at 160 s.
- At most 11 pieces mapped by one program, 0 found no place.
- Lock: at most 436 us (wait) when no other thread ran; switching on or reset 4766 us. New: one `submit` held it for 12.0 ms by the clock, about 12 of them without the processor (388 us at most in m6-j-1). That is within the limit, which is
  for running time, but others would have waited that long.
- No crash seen: no panic and no ReportCrash among the sampled programs. The log has no direct line for a crashed service.
- **mediaserverd's sandbox refuses to read the bundle** (`deny(1) file-read-data /usr/standalone/update/Trek.Release.bbfw`). It goes on in software. This answers the open question about sandboxed programs, at least for this one: they
  can't load it from there. It matters once apps use the GPU, not for backboardd as far as known [unverified].
- "30 triangles" shows 4294843916 us in `glFlush`: -123 ms. `microseconds()` in `user/gltest.c` uses `gettimeofday`, and the clock was probably set back in between. Only the number is wrong; `mach_absolute_time` would fix it.

### Results kept for each program (`gl1b.img`, 2026-12-27; passed in the emulator and on the phone)

Copies from before: `firmware/build/before-gl1b/`. New: `touchd-gl1b`, `mesatest-gl1b`, `rootfs-gl1b.hfsx`; the bundle is still `glbundle`.

- `xnu/gpu_client.c`: the last 64 results are kept in `struct client`, so only a program's own jobs push them out. They are cleared when a new program gets the place. Asking for another program's job is refused now.
- The tests measure time with `mach_absolute_time` (`mesatest.c`: `CLOCK_MONOTONIC`), not with `gettimeofday`, which iOS sets while we run. `gputest.c` and `mesatest.c` had the same mistake as `gltest.c`.
- **Reproduced first:** with the old driver the new checks fail, `emulate_kernel.py` with the phone's own answer: `a result after 70 jobs of another program: 0xe00002c2`. `gpu_client_test.c` does the same with 200 jobs, and also checks
  that a program's own 65th job pushes out only the oldest result. It used to demand the old behaviour.
- **All earlier tests and faults again:** the same results as with `gl1` line by line (kernel part, program, five bare tests, without `--gl`), the OpenGL tests with 15 faults, Mesa with 11, storage, `mesa_drm_test.sh`. Every fault is noticed except
  `clock`, `nocache`, `leftover`, `nobyhand`, as before (and `noresume` in the bare table test, as with `gl1`).
- Not solved by this: a program can still go without the processor for long while iOS starts. It only no longer loses anything by it.

### Second phone run of iOS's own OpenGL (`logs/m6-k-2.txt`, `gl1b.img`, 2026-12-27): passed

All [measured] unless marked. GPU at 128 MHz.

- `gputest: RESULT PASSED`: all old tests, 21 of 21 Mesa tests, and the five through Apple's real EAGLContext, GLEngine and IOSurface, every pixel right, 0 bad jobs.
- 12559 jobs = 12557 interrupts + 2 resets, 71 faults, 0 early, 0 lost, 0 pages held, 0 refused; at most 11 pieces mapped by one program, 0 found no place.
- Display: 0 underruns, 17 of 9568 vsyncs late. Lock screen complete in the screenshot. 48 degrees at the hottest at the end. No panic, no ReportCrash.
- Lock: at most 332 us (submit) when no other thread ran. The longest with another thread in between was 1174 us (wait), about 1 ms of it without the processor. GPU on or reset: 4175 us. The 12 ms of m6-k-1 didn't come again.
- `glFlush` in small pictures (256 x 256): 1.6 ms for one triangle, 3.4 ms for 30, 1.8 ms at most for layers. These include the wait for the GPU. They say little about a full screen.
- mediaserverd's sandbox refused to read the bundle again, as in m6-k-1.
- Whether a program went without the processor for 64 jobs again isn't in the log, so this run alone doesn't show the fix at work; the emulator does.

### QuartzCore's shaders, and backboardd let in (`gl2.img`, 2026-12-27; passed in the emulator, not on the phone yet)

How QuartzCore draws with OpenGL ES 2 [source: its code in the dyld cache]:
- It never asks whether a shader compiled or a program linked (0x22f23d3a to 0x22f23f90), nor whether a framebuffer is complete. A failure would only be a missing layer.
- Two functions write most of its shaders while it runs: 0x22f3ee48 (corners) and 0x22f24688 (pixels), from a key of 584 bytes (`probe/quartz_shaders.py` has its fields). 16 for pixels and 8 for corners are fixed
  (tables 0x34629f50 and 0x3462a084). In front of each goes `#define NOISE_SIZE 32` and `#define DITHER_SCALE 128` (0x22f3e648). `2DRect` becomes `2D` where the texture is one.
- All 52 places of the table that it uses are in ours, and none is empty.

**Apple's compiler takes more than OpenGL ES allows, and Mesa refuses it** [measured, Mesa on this computer]: a vector divided by `DITHER_SCALE`, which is a whole number; `D*(1 - S)` in an ordinary way of blending; a float for
pixels without a precision (fixed 51). Of 1493 pairs made with Apple's own two functions, 143 failed. `user/gl/apple_shader.h` corrects the text in `glShaderSource`; then one is left, fixed 48 (motion blur), which needs
`MOTION_BLUR_SAMPLES`. Nothing in iOS 9.3.5 defines it [source], so it can't work on an iPhone either. Test: `tools/analysis/quartz_shaders.sh`, which compiles, links and draws with each pair (nothing is really drawn), and also
runs without the corrections. Which keys QuartzCore really makes isn't known; ones that can't be (a blending number past its table of 48) were left out.

What changed in the bundle (`glbundle2`):
- `backboardd` may use it too. A refused program is logged at its 1st, 10th, 100th... time of asking.
- Every line in the log names the program (`gl: backboardd: ...`). New lines: `BAD SHADER` and `BAD PROGRAM` with Mesa's reason and the text, `ERROR` for an OpenGL error, `CRASHED` with addresses, since a service that crashes
  leaves nothing in the log. The handler for crashes hasn't been tested; the emulator has no signals.
- About every 10 seconds of drawing: how often it waited for the GPU with something to do (`done`) and without (`empty`), how long, and how many jobs. More `done` than the display's `swaps` means that it waits in the middle of pictures.

`gltest` now also compiles a shader that only Apple's compiler takes; the old bundle fails there. `gl2.img` has a touchd without the GPU tests (`touchd-gl2`): they want to be the kernel part's only program and block the GPU for
2 seconds. The emulator ran them from `touchd-gl2test` instead. Emulator: OpenGL 5 of 5 as `ptpd` and as `backboardd`, SpringBoard refused, all other tests and faults as with gl1b. The kernel part didn't change, so the bare
tests ran with gl1b's images.

### First run with backboardd on the GPU (`logs/m6-l-1.txt`, `gl2.img`, 2026-12-27): passed, with two things to fix

- The user saw nothing wrong on the screen (no wallpaper, as before) and found scrolling faster. Both screenshots show Settings drawn right, with the blurred bar [measured].
- Pictures while scrolling: 24 to 26 per second in five of the reports of 10 s, 14.4 in one and 19.4 in another; m7-f-2 with Apple's renderer had 14 to 18 the same way (swaps under 15 vsyncs apart; other scrolling) [measured].
- 5536 jobs, 0 lost, 0 faults, 0 resets, no bad job, shader or program, no crash, 0 underruns; lock held for 0.36 ms at most, 52 degrees at most. 554 of 14368 vsyncs late (17 of 9568 in m6-k-2, which hardly drew), copying a
  picture took 11.3 ms at most, 3.6 on average [measured].
- backboardd waits for the GPU 5.4 ms at a time, about 1.8 times per picture (1728 waits by 167 s, 974 swaps in the whole run), so roughly 10 ms of the 40 per picture. Where the rest goes hasn't been measured.
- At most 51 pieces mapped by one program (256 can be). SpringBoard and Preferences were refused, each fewer than 10 times, so asking again costs nothing. No sandbox message for backboardd.
- **Error 502, again and again** (at most 20 are logged): probably `glFramebufferParameteriAPPLE`. Mesa's function answers with just that code, because the Adreno 320 lacks the extensions it wants [source: fbobject.c:1985]; that this is the call
  isn't confirmed. Error 500 once at the start, cause unknown.
- **Many surfaces are copied instead of shared**, up to 179 at once. The kernel part refused 305 pieces of memory: iOS couldn't hold them (`hold` in `map`, gpu_client.c). It asks for reading and writing, so perhaps those are read-only
  for backboardd [unverified]. The code isn't logged. Others don't start on 32 bytes (one at ...798), which the GPU needs.

### Read-only surfaces, and error 502 (`ro2.img`, 2026-12-27; passed in the emulator; on the phone sharing works, 502 remains, below)

**Why iOS refused to hold surfaces** [source, addresses in the kernelcache]: `map()` asked for them both ways, and they are read-only for backboardd.
- IOSurface can wrap memory that a program already has (key `IOSurfaceAddress`). It takes the direction from that memory's protection: read-only memory gives direction 2 (0x80613c76 to 0x80613c8a).
- A surface with direction 2 is mapped read-only (kIOMapReadOnly, 0x1000) into every program that looks it up (0x806154ca to 0x806154da).
- `prepare` (0x8035d1e4, wiring in 0x8035cba8) sets the flag "only read" for direction 2 alone (0x8035cc72). Without it, the page list for a part that can't be written ends with 2, KERN_PROTECTION_FAILURE (0x800971bc to 0x800971d4), which comes back as it is.
- That these are the 305 refusals of m6-l-1 is **inferred**: that log has no codes. It fits: of the 54 copies it lists, 47 had a layout that the GPU can read, so only the kernel part can have refused them [measured]. The other 7 don't start on 32 bytes or have odd rows, and are still copied.

**Fixed in `xnu/gpu_client.c`:** if holding both ways gives 2, it holds the memory for reading and enters its pages with AP2 (0x200, `READ_ONLY` in gpu_queue.h; `msm_iommu.c:550`), so that the GPU can't write there: the pages may be a file's.
A write is reported as a wrong address. `complete` doesn't look at the direction (0x8035d294, 0x8035d2e4). Any other refusal is logged with its code (the first 10), and the report counts what was mapped only to read.
- 512 pieces per program instead of 256: backboardd had up to 51 mapped and 179 copied. `room_for()` no longer starts over at every overlap, because it runs with the lock held.

**Error 502, one source of it** (the phone has another, `glDeleteProgram`, next section) [source, and seen in the emulator with the old bundle]: `glFramebufferParameteriAPPLE`, called from one place in QuartzCore (0x22f4b0f0) with 0x8A79 and 0x8A7A or 0x8A7D, only for surfaces whose sides are multiples of 32. What it means isn't known; Mesa ignored it with that
error, and nothing was missing. The bundle (`glbundle3`) swallows just this parameter now. **Error 500**, once before the first picture: cause still unknown, but until the first picture is done Mesa now logs the function it comes from (a line starting with `|`).

**Tests:** new are "read-only memory" in `gpu_client_test.c` and `gputest.c` (the GPU reads it, a write is refused and reported, nothing changes), `fixed` in `gltest.c` (a surface made of read-only memory has to be shared), and QuartzCore's call in `surface`. New fault `readonly`: the GPU ignores AP2.
With `gl2`'s kernel part `fixed` fails with COPIED, as on the phone. All earlier emulator tests and faults as before, incl. 49 bare runs, storage, `mesa_drm_test.sh` and QuartzCore's shaders.
- **Only the phone can show:** that the real GPU obeys AP2, and that iOS really answers 2 (it does: m6-m-1). `ro2.img` shows only the second; the first needs `touchd-ro1test` (its GPU tests want to be the only program).
- `emulate_gl_all.sh` took "glGetError" in a log line for an error of Python and hid the result; fixed.
- Copies from before: `firmware/build/before-readonly/`.

### Phone run with read-only surfaces shared (`logs/m6-m-1.txt`, `ro2.img`, 2026-12-27): sharing works, step g2 NOT passed

[measured] unless marked. Settings looked right in both screenshots.
- **Sharing works:** 0 refused, 103 pieces mapped only to read, 124 surfaces shared and 14 copied at the end. At most 127 pieces mapped by one program, 0 found no place.
- 2439 jobs and as many interrupts, 0 lost, 0 faults, 0 resets, 0 bad, 0 display underruns. Lock held 0.36 ms at most, apart from switching the GPU on (17.7 ms; 4.2 before). Hottest 53 degrees.
- (Causes of the next three points: next section.)
- **Error 502 is still there.** Mesa names `GL_INVALID_OPERATION in glDeleteProgram`, many times before the first picture. Later ones have no name, because the messages are off by then. So 0x8A79 was not the only source. Which program is deleted, and why Mesa refuses, isn't known.
- **Error 500** is `GL_INVALID_ENUM in glGetString`; with which name isn't known.
- **Not faster, probably slower:** while scrolling mostly 3 vsyncs between pictures. Waiting for the GPU took 11 to 14.5 ms on average in the scrolling reports (4.9 to 5.9 in m6-l-1), 1059 ms at most (23). Jobs per wait: about 2.6 to 4.2 (2.2 to 4.1).
  The scrolling wasn't the same (3 touches against 26), so the picture rates can't be compared exactly. The cause isn't known. Ideas, all **unverified**: the GPU reads linear surfaces in iOS's RAM more slowly than its own copies; `glDisable(GL_DEBUG_OUTPUT)` at the end of every picture; more to flush.
- To the user, scrolling felt the same as in m6-l-1 [reported by the user]. The longer waits are measured, and were there before any scrolling: 42.6 ms for the first picture (7.9 in m6-l-1), 119 ms on average over the 13 waits before scrolling (5.3).
- Still not shown: that the real GPU obeys AP2.

### Why the waits got longer, errors 502 and 500, and where a picture's time goes (`ro3.img`, 2026-12-27; passed in the emulator and on the phone, below)

**The longer waits came from our own change, not from sharing surfaces.** `all_done()` in `gl_glue.c` called `glDisable(GL_DEBUG_OUTPUT)` for every picture, inside the time it measured.
- [source, `reference/mesa`] `enable.c:597` doesn't look whether anything changes. It leads through `_mesa_update_debug_callback` (`debug_output.c:743`) to `fd_set_debug_callback` (`freedreno_context.c:467`), and that always calls `util_queue_finish()`: it gives
  Mesa's thread for shaders ("ir3q", one thread here) a job and waits until that thread has done it and everything before it. So each picture waited until iOS let another thread run, and for all shaders still being compiled.
- [measured] The first picture was the same in both runs (2 jobs, the same two surfaces, one shared and one copied): 42.6 ms instead of 7.9. So sharing isn't needed to explain it. Clocks and supplies in both logs are the same.
- [measured] The system call for waiting on a condition (305) is among the 16 most frequent only in m6-m-1, 503 to 650 times in each scrolling report, 2.8 per picture in the two with steady scrolling.
- [measured] In m6-m-1's scrolling reports the processor had 4.5 to 7.6 ms per picture left over, in most of m6-l-1's 11 to 53. A thread that has to get its turn waits longer then.
- **Inferred, not measured:** that this is all of the extra 6 to 9 ms while scrolling. The log has only the sum. The next run shows it: the waits should be back at about 5 to 6 ms.
- **Fixed:** the messages are switched off once per context, before the time starts. The log now also says how much of the wait was `sending` (Mesa building the commands and the kernel part taking them); the rest is waiting for the GPU.
- `emulate_gl.py` counts how often Mesa comes by there, and fails if it is more than twice per context. The old bundle fails in every test (61 times in `many`), the new one has 2 per context.

**Error 502** [source]: Apple's `glDeleteShader` and `glDeleteProgram` jump through the same place of the table, 2384 (`0x22687972`, `0x2268793a`). Our table sent both to Mesa's `glDeleteProgram`, which refuses a shader with just that error (`shaderobj.c:454`).
So QuartzCore's shaders were never deleted. Now `our_DeleteProgram` asks `glIsShader` first. m0xnu's and 5420Xnu's tables have the same mistake. `gl_table.py` stops from now on if two different functions share a place and nobody has said so.

**Error 500** [source]: QuartzCore asks `glGetString` for `0x8A1E` (`0x22f3e238`), between the extensions and the renderer. It looks through the answer for names of extensions, after GL_EXTENSIONS, and takes none as "no" (`0x22f3e716`, `0x22f3e72c`). So nothing was missing. Now it gets an empty text.

**Where a picture's time goes** [measured, from the reports' differences; ms per picture]:

| Report | Pictures | Time | backboardd | of it copying the picture | of it flushing everything | SpringBoard + Preferences | nobody | Jobs |
|---|---|---|---|---|---|---|---|---|
| m6-m-1, 100 to 110 s | 179 | 55.9 | 27.3 | 3.8 | 3.1 | 15.6 | 7.6 | 4.0 |
| m6-m-1, 110 to 120 s | 192 | 52.1 | 27.6 | 3.8 | 3.1 | 15.2 | 4.5 | 4.0 |
| m6-l-1, 80 to 90 s | 160 | 62.5 | 10.3 | 3.7 | 1.5 | 14.5 | 11.5 | 2.0 |
| m6-l-1, 150 to 160 s | 117 | 85.5 | 19.1 | 3.6 | 2.6 | 10.9 | 28.8 | 3.4 |

- "Time" is 10 s divided by the pictures, so it includes pauses. "Nobody" is the kernel's own process: mostly idling. The finger was down all the time in the two reports of m6-m-1, so those are the best measure of scrolling.
- **With steady scrolling the processor is the limit, not the GPU:** only 4.5 to 7.6 ms of 52 to 56 are left over, although backboardd waited about 13 ms per picture. Others used that time. This is probably why the user felt no difference, and a faster GPU clock alone would gain little there [inferred].
- Of backboardd's 27 ms, our own kernel part takes about 7: copying the picture to the screen's memory (3.8) and flushing the whole cache before and after each job (3.1, 8 times). Mesa itself is only about 9 % of the samples that the log lists (44 % of all).
- **A lead in our display code, not measured yet:** a picture is taken over at our own 60 Hz timer, or at once if none is pending, and copied. If the screen's real vsync doesn't come between the end of the copy and the next tick, `vsync_gated` waits one more tick
  ("late", `display.c`). That happens for 0.5 to 0.7 of all pictures in every report. Until then the next picture can't be taken over [source]. (That it costs 16.7 ms each time was wrong: "Late pictures: reading" below.) In m6-l-1 from 80 to 90 s, 136 of 160 pictures came exactly 3 vsyncs apart although the
  processor had 11.5 ms per picture left over, so something other than computing sets the pace there. Whether it is this is **unverified**. This also is what "554 of 14368 vsyncs late" means.
- Ideas, in the order of what they may save, all unverified: complete a swap with the screen's own vsync interrupt; show iOS's surface without copying; flush once per picture instead of around each job; compile shaders in the drawing thread
  (`serialc`), because with one processor the extra thread can only make drawing wait.

**Tests with `ro3.img`** (`glbundle4`, `touchd-ro3`, `rootfs-ro3.hfsx`; the emulator's tests use `touchd-ro3test`): OpenGL 13 of 13, all 15 faults noticed, QuartzCore's shaders as before (1493 pairs, only fixed 48 bad), storage. New in `gltest`'s `surface`: deleting shaders and programs,
and the string 0x8A1E; the old bundle fails there. The kernel part's files are the same bytes as in `ro2`, so the bare tests weren't run again. The kernel part (27 faults), the test program (16) and Mesa (21 tests, 11 faults) were, with `ro3`: as before.
- `tools/analysis/hot.py` can name our kernel part and Mesa now (`--image=`, `--bundle=`).
- Copies from before: `firmware/build/before-queue/`.

### Phone run with the short waits (`logs/m6-n-1.txt`, `ro3.img`, 2026-12-27): passed, step g2 done

[measured] unless marked. The user scrolled in Settings and saw nothing wrong.
- **No OpenGL error at all:** no 502, no 500. No bad job, shader or program, no crash.
- **The waits are short again:** 5.4 to 5.6 ms on average in the three scrolling reports (11 to 14.5 in m6-m-1, 4.9 to 5.9 in m6-l-1), 23 ms at most (1059). First picture 8.6 ms (42.6). So the call per picture was the cause of the longer waits.
- Of those 5.6 ms, 2.5 are `sending`, which is mostly the processor's work; about 3.1 are left for the GPU.
- **Steady scrolling: 20.1, 23.3 and 24.4 pictures per second** (17.9 and 19.2 in m6-m-1). backboardd takes 23 to 24 ms per picture (27), SpringBoard and Preferences 9.5 to 11.5 (15). The scrolling wasn't exactly the same, so not all of it need come from the fix.
- **The processor is the limit:** only 2.5 to 3 ms per picture are left over.
- 3858 jobs and as many interrupts, 0 lost, 0 faults, 0 resets, 0 refused, 0 found no place, 0 underruns. Lock held 0.38 ms at most, apart from switching the GPU on (17.7 ms). Hottest 54 degrees.
- 0.64 to 0.66 of the pictures were still completed one tick late, as before (526 in all). Copying the picture 3.6 ms, flushing everything 2.9 ms per picture.
- Still not shown: that the real GPU obeys AP2.

### Late pictures: reading for step h1 (2026-12-27)

**What "late" measures.** A swap is completed at the first tick of our timer after the screen's vsync. If the vsync comes `d` after our tick, the picture stays pending `16.7 - d` longer than it has to, whether it counts as "late" or not [source, `display.c`].
- Calculated for pictures that arrive at random times (copy 3.6 ms): 0.64 late belongs to a vsync about 6 ms after the tick, and pictures then complete about 19 ms after their address is written instead of 8.3, so about 11 ms too late on average. The real arrivals aren't random, so this is an estimate.
- "Late" per report: 0.57, 0.65, 0.64, 0.66 in m6-n-1; 0.23 to 0.33 all through m5-d-1; 0.81 to 0.98 in most of m5-h-1 [measured]. (The guess here, that the distance stays put within a run, was wrong: the screen runs at 58.9 Hz, so it goes through all values about once a second. See the phone run below.) m5-f-1 went from 0.26 to 0.93.
- **What it can cost at most:** while scrolling steadily the processor has only 2.5 to 3 ms per picture left over (m6-n-1) [measured]. If the work per picture stays the same, following the vsync gives at most about 6 %: 23.3 pictures per second would become about 25 [calculated].
- Whether anybody waits for the completion isn't known. Completing wakes threads that sleep on the swap queue (0x80d39d66), and the wait behind `IOMobileFramebufferSwapWait` sleeps there (0x80d38058) [source]. Whether backboardd calls it for each picture wasn't checked.

**Linux** [source, `reference/mako-kernel/drivers/video/msm`]: `mdp4_isr` (`mdp4_util.c:504`) reads the status, clears what it read, then looks at the bits that are enabled. Turning vsync on clears the bit first, then enables it (`vsync_irq_enable`, `mdp4_overlay_dsi_video.c`).
The handler only notes the time and wakes the waiting threads. Linux waits for PRIMARY_VSYNC after a commit, but frees the old buffer only at the commit after that. It drives the picture through the overlay; we write DMA_P's address directly.
- Timing from Linux's panel file (`mipi_lgit_video_wxga_pt.c`): 960 x 1312 pixels at 75.6 MHz, 16.65 ms, with 24 lines (0.3 ms) between vsync and the first line. The bootloader set ours, so its real period is **unverified**.
- When exactly DMA_P takes a new address is **unverified**. After the vsync the old picture has been read to its end either way.

**Kernel** [source, kernelcache]: `thread_call_enter1` is 0x80045a54 (Thumb: + 1). It turns interrupts off itself, and moves a call that waits for its time to the ones that run now. 0x80045d08 looks alike, but cancels.
A delayed enter (0x800465e8) takes a call back out of the ones that run now, so a vsync that comes while `vsync()` sets its timer can get lost: check for that after setting it.

### Late pictures: following the screen's vsync, as built (`h1.img`, 2026-12-27; passed in the emulator and on the phone, below)

**What changed** (`xnu/display.c`, one line in `iack` in `xnu/shim.c`, `build.py --compare-vsync`):
- MDP's interrupt (line 107) counts and notes the vsync, and starts the thread that completes pictures. The thread and the command gate are as before.
- If no interrupt comes for 25 ms, the timer runs the thread. After 67 ms of silence, 100 interrupts for nothing, or 100 less than 1 ms apart, the line is switched off for good and the old rule stays; the log then says `line OFF` and why.
- Setting the timer can take a round that the interrupt just asked for out of the queue. So the thread looks at the count of interrupts after setting it.
- **`h1.img` compares:** the old rule and the new one in turns of 2 s. The timer keeps its own beat during the other's turns, or its turns would start right behind the vsync and look too good. Without `--compare-vsync` an image always follows the vsync.
- New in the log: `screen's vsync:` (vsyncs, interrupts, line on or OFF), and `rule timer:` and `rule vsync:` with, for each, the pictures, the time from the address to the vsync, from there to completed, waits in the queue, and the time between pictures.

**Tested** with `probe/emulate_display.py` (one run) and `probe/emulate_display_all.sh` (all): the image's own code on a model of the screen, the interrupt, the kernel's timer and a program that draws. The model is ours: when MDP takes a new address and how fast threads get their turn are assumptions.
- The old code (`ro3`) shows 0.70 late with the vsync 8 ms after our tick and 0.48 at 12 ms, so the phone's 0.64 to 0.66 fits about 9 ms [calculated by the model]. Pictures then complete about 8 ms after the vsync.
- With the new rule they complete about 0.2 ms after it, 0.3 ms for nine of ten.
- **"late" doesn't go to 0 with the new rule, but to about 0.25:** the copy takes 3.6 of 16.7 ms, so the vsync comes during it for about every fifth picture, which then has to wait for the next one. Only step h2 can change that. Judge h1 by "from there to completed" instead.
- Passes: nine offsets, three refresh rates, no interrupt, one that stops, one for nothing, lost vsyncs, a late address, a slow thread, two pictures at once, and about 200 vsyncs per run at random instructions of ours. If the status can't be cleared, nobody can know when a vsync came;
  there the test only asks that the interrupt ends and iOS goes on.
- Noticed, as it has to be: a vsync reported too early, an interrupt that doesn't start the thread, a dead timer, pictures in the wrong buffer, a picture that stays pending.
- **All earlier tests with `h1`, as before:** the kernel part (27 faults) and the test program (16), OpenGL 13 of 13 and its 15 faults, Mesa 21 of 21 and its 11 faults, QuartzCore's shaders, storage, `mesa_drm_test.sh`. The object files of the GPU's kernel part, storage and touch are the same bytes as in `ro3`, so the bare tests weren't run again.
- **Only the phone can show:** that interrupt 107 arrives, what it costs or gains in pictures per second, and that nothing tears.
- Copies from before: `firmware/build/before-h1/`.

### Phone run with both rules (`logs/m6-o-1.txt`, `h1.img`, 2026-12-27): passed, but no faster

[measured] unless marked. The user scrolled for 60 s and saw nothing wrong.
- **Interrupt 107 works:** 9407 vsyncs, 9407 interrupts, none for nothing, the timer never had to step in, 0 underruns.
- **From the vsync to completed: 53 us on average, 355 at most** (690 pictures). With the old rule 8.2 ms, 16.7 at most (750 pictures).
- **Pictures per second: no clear difference.** Steady scrolling from 90 to 130 s: 23.4 with the timer (455 gaps), 23.6 with the vsync (466 gaps). In the single reports it goes either way (22.6 to 24.9 with the vsync, 23.2 to 23.5 with the timer), so 1 % says nothing.
  So the late pictures cost next to nothing, and hardly anybody waits for the completion [inferred]. Fewer pictures waited in the queue: 6 % (8.8 ms each) instead of 11 % (12.0 ms).
- **The screen runs at 58.9 Hz** (16.97 ms), not 60. Our timer ran at 60, so the distance to the vsync went through all values about once a second [calculated]; that is why "late" was so even in every report.
  iOS is still told 16.667 ms per picture (`FRAME_US`); with the vsync rule the notices themselves now come at the screen's rate.
- 6282 jobs and as many interrupts, 0 lost, 0 faults, 0 resets, 0 refused, no OpenGL error, no crash. Lock 0.37 ms at most, apart from switching the GPU on (17.7 ms). Hottest 54 degrees. Copying a picture 3.6 ms, as before.
- The new rule stays: it is no slower, and step h2 needs to know exactly when the screen has left a picture.

### Showing the picture without copying it: reading for step h2 (2026-12-27)

Kernel addresses are those of the kernelcache. Everything is [source] unless marked.

**The display unit's memory protection** (`reference/mako-kernel`)
- MDP reads memory through two units of the same kind as the GPU's: `0x07500000` (fault interrupt 96) and `0x07600000` (94), 2 contexts each (`devices-iommu.c:63`, `:330`). Clocks: `smmu_p` (AHB_EN bit 15) and `mdp_axi` (MAXI_EN bit 23, halt bit 8 of DBG_BUS_VEC_E; `clock-8960.c:749`, `:1138`, `:5576`).
- Context 0 gets streams 0 and 2, context 1 streams 1 and 3 to 10 (`devices-iommu.c:572`).
- **DMA_P reading straight from memory goes through context 0.** Linux does that when the mixer writes its picture to memory first ("blt"): DMA_P's address is `read_addr` (`mdp4_overlay_dsi_video.c:1093`), mapped in the read domain (`mdp4_util.c:2323`). With the Nexus 4's
  `mdp_iommu_split_domain = 1` (`board-mako-display.c:262`) that domain is only in context 0 of both units (`mdp4_overlay.c:3876`). Which of the two units DMA_P uses isn't said, so all four contexts get the same table, as for the GPU.
- Table format, ACTLR, PRRR and so on are the ones `gpu_run.c` already uses (`__program_context`). Linux maps the pictures in 4 KB pages (`mdp4_overlay.c:338`) and flushes single entries while the screen runs (`__flush_iotlb_va`).
- **Linux's check of a unit (`msm_iommu_probe`) must not be copied here:** it switches context 0 on without a table, and our screen is running. Mainline switches the picture off before it attaches the unit, "in which case we'll start getting faults" (`mdp4_kms.c:448`).
  Ours can go on while the screen runs only if the picture being shown is in the table at its own address. Whether that works without a flicker is **unverified**.

**How iOS makes the screen's surfaces**
- `IOMFBDisplay::create_surface` (0x23002e34) leads to 0x22fe9e2c. IOSurface allocates with `IOBufferMemoryDescriptor`, options `0x110023`, or `0x110063` for purgeable ones (0x80613d4c to 0x80613d72): pageable, not contiguous. So the pages are scattered.
- iOS can also take a surface from a named region, "PurpleGfxMem" from `/vram` (0x80616806; our `DISPLAY` patches skip that). QuartzCore asks for it if bit 2 of its flags is set (0x22fea3f0), which depends on a flag of the display (0x23002e4c). Whether ours has that flag wasn't checked.

**Who holds a surface, and for how long**
- Completing a swap (0x80d39a54) goes through the layers (0x80d39e0c): it lets go of the surface before (0x80d395cc: `complete`, use count down, release) and keeps the new one at `+0x2a8` of the driver. So a surface stays in place until the *next* swap is completed. We complete that once the screen
  has left the old one, which is the right moment for showing surfaces directly too. That iOS doesn't draw into a surface before it gets it back is **inferred**: on the iPhone it would show.
- Swap `+0x110` says which layers change. A swap can take the layer away, and then its surface goes while the screen still shows it. We only keep the last picture then, which is no longer enough.
- 0x80d3c668 completes a swap at once, without us, if a flag at `+0xb32` is set. Whether that ever happens wasn't checked.
- `prepare` counts (`+0x3c`, 0x8035d226), so we can hold a surface's memory a second time ourselves.

**Choices**

| Way | For | Against |
|---|---|---|
| Page table for MDP | surfaces stay as they are, so copying and showing can take turns in one image; same kind of unit as the GPU's, whose code works | these two units are untested on our phone |
| Region "PurpleGfxMem" | no table, and these surfaces wouldn't need flushing | copying from memory that isn't cached is slower, so no fair comparison; the GPU's kernel part refuses pages outside iOS's RAM; iOS may not ask for it |
| All surfaces in one piece (option 0x10) | small patch | needs 3.75 MB in one piece of iOS's RAM each time, and concerns every surface |
| The GPU copies | no new hardware | costs GPU time at 128 MHz, and the wait stays |

**What it can bring** [calculated]: copying costs 3.6 ms of 42.3 per picture (m6-o-1). Looking up 960 pages, filling the table and flushing the cache once (0.43 ms) stay, together perhaps 0.6 to 1 ms (an estimate). So about 3 ms or 7 %: 23.6 pictures per second would become about 25.

### Showing the picture without copying it, as built (step h2, 2026-12-27, emulator only)

**Files:** `xnu/screen_table.c/.h` (MDP's units and their table, shared), `xnu/mdp_table_test.c` (bare test), `xnu/display.c`, `build.py --mdp-table-test`, `--direct`, `--compare-direct`. Copies from before: `firmware/build/before-h2` (code), `before-h2-docs`.

**How a picture is shown directly**
- The table is at `0xE1400000` (16 KB, then 1 KB per megabyte), the same for all four contexts. In it: our two buffers at their own addresses, and two places ("slots") for pictures at `0xA0800000` and `0xA0C00000`. Without the table those are unused RAM.
- For each picture: hold the surface's memory (`prepare`, `retain`), write its 960 pages into the slot that isn't on the screen, let the units forget (`CTX_TLBIALL`), ask all four contexts for one page (another one each time), flush the cache once, write DMA_P's address.
- The units go on only when a copied picture has been on the screen for two vsyncs, within 200 us of a vsync and with MDP's interrupt working. The bootloader's picture isn't in the table.
- Our hold ends when the screen has left the picture. iOS lets go only when the next swap completes, as before.
- **Copied instead:** other row length, start not on a page, a page outside iOS's RAM, `prepare` fails, no interrupt line. **Copied for good:** clock or units don't answer, a context was on already, an old or wrong page, any fault (looked for at every vsync; no interrupt of its own).
- Empty swap, or giving up while a surface is shown: the picture is copied to a buffer first. At the end of the run too, so `tools/screenshot.py` still works.
- `--compare-direct`: 2 s copying, 2 s direct, both completed by the screen's interrupt. Log lines `rule copy` and `rule direct`: gaps between pictures, preparing, underruns. The line `direct:` says whether it is on, and how many were shown, refused, left by copying, faults.

**The bare test (`firmware/build/mdptable.img`), about 13 s.** What the user should see: the text stays, green for 3 s, then green, blue and yellow by turns for 3 s, a short disturbance, the text again. Every picture gets brighter downwards.
**Red** means the table is ignored, **stripes** mean wrong or old pages. The disturbance is wanted: an address without a page, which shows the unit and context DMA_P uses. The program can't tell by itself what is on the screen, only that step proves the table is used.

**What the emulator can't show** (all [unverified] until the phone runs): whether MDP goes on without a flicker when its units go on or forget, whether it reads ahead before the vsync, whether a missing page can be ended with RESUME, whether `prepare` works at that place in real iOS,
and what flushing the cache for each picture costs the programs afterwards. In the model preparing takes 0.72 ms against 3.65 ms, but the model's times are put in by hand: only the phone can measure that.

**Found while testing:** the units could have gone on while the bootloader's picture was still being shown, if MDP takes an address only at the first line (hence two vsyncs). And `emulate_display_all.sh` skipped all new runs without a word, because `grep -q` in a pipe with `pipefail` failed (shellcheck SC2337).

**Results (emulator, 2026-12-27; the outputs are in `firmware/build/h2` and `firmware/build/mdptable`)**
- `mdptable.img`: passes, also if DMA_P uses the other unit (`otherunit`); the 11 faults are noticed (protection, walk, tlb, silent, noresume, untranslated, already, underrun, novsync, noclock, closed).
- `h2.img`, `emulate_display_all.sh`: 115 of 115 runs end as they should, 75 of them without copying. The step h1 image on the changed model: 40 of 40.
- `h2.img`, everything else: kernel part, programs, OpenGL, Mesa, storage, QuartzCore's shaders pass; every fault is noticed except `clock`, `nocache` and `leftover`, as before. OpenGL's and Mesa's faults give the same results as with h1.
- `probe/emulate.py` changed, so the five bare GPU tests were built again (`h2bare-*`) and run with faults: as they should.

### The bare test on the phone (`logs/m6-p-1.txt`, `mdptable.img`, 2026-12-28): passed

- **DMA_P reads through unit 0 (`0x07500000`), context 0** [measured]: the address without a page (`0xa1100000`) was reported there, FSR `4000000a`, FSYNR `0f000004`, 111 reports, all as they should be; none from the other three contexts.
- MDP goes on while its units go on, and while they forget (1471 times in 3 s): 0 underruns, 0 faults in every part before the wrong address [measured]. The user watched and said it looked good.
- 180 changes between two pictures, no old or wrong page in the samples. Filling the table (960 pages) and forgetting took at most 783 us [measured], without iOS.
- A missing page can be ended with RESUME: 3 underruns during the wrong address, then 59 vsyncs of text without an underrun or a fault [measured].
- All four contexts were off before (SCTLR 0, FSR 0) [measured].

### Showing the picture without copying it, on the phone (`logs/m6-q-1.txt`, `h2.img`, 2026-12-28): passed, and faster

[measured] unless marked. The user unlocked, scrolled in Settings and saw nothing wrong. Copying and showing directly took turns of 2 s.
- **Steady scrolling, the four reports from 100 to 140 s: 38.4 ms per picture directly (615 gaps), 41.7 with copying (547).** That is 26.1 pictures per second against 24.0, 8 % less time; about 3 ms were expected. Direct was faster in each of the four reports, by 2.2 to 4.8 ms.
- Preparing a picture: 0.67 ms instead of 3.75; the longest 1.47 against 4.65.
- `direct: on`, 848 shown, 0 refused, 0 left by copying, 0 faults. 0 underruns with both rules. So `prepare` works at that place in real iOS, and the units go on without disturbing the screen.
- 6617 jobs and as many interrupts, 0 lost, 0 faults, 0 resets, 0 refused; no OpenGL error. Lock 0.37 ms at most, apart from switching the GPU on (17.7 ms). Hottest 50 degrees. `tools/screenshot.py` still works.
- From now on images are built with `--direct`.

### Flushing the whole cache less often: reading for step h3 (2026-12-28, nothing built)

**What it costs** [measured, m6-q-1, 80 to 140 s]: 3.6 to 3.9 jobs per picture, exactly 2 flushes per job, 0.39 ms each. With the display's own (one per picture shown directly) and iOS's, 7.7 to 8.4 flushes and 3.0 to 3.2 ms per picture.
What the programs lose afterwards because the cache is empty isn't in that.

**Where they come from** [source]
- `submit` flushes before each job, `wait_for_job` after each (`gpu_client.c`, `flush_for`). `drm.c`'s `submit` asks for the end of the job before (`wait_for(before, 0)`), and that flushes too, although nobody reads anything then.
- A picture has several jobs because Mesa sends a batch as soon as another one reads what it draws (`fd_batch_resource_read_slowpath`, `freedreno_batch.c:593`), as for blurs. So jobs also leave in the middle of a picture, not only in `glFlush` at its end.
- Buffers in the GPU's own memory are write-combined and need no flush. Only surfaces of iOS (`own` in `drm.c`) do.

**What is needed**
- Before a job: whatever the processor wrote into surfaces since the last flush. Within a picture that is a surface mapped only now, one that somebody wrote into meanwhile (`IOSurfaceGetSeed` counts that [as the code for copied surfaces already uses it]), or one that Mesa wrote into itself (`cpu_prep` for writing).
- After a job: only before the processor reads what the GPU drew. That is at the end of the picture (`drmAwaitJobs`), or when Mesa reads a surface (`cpu_prep`). Lines left in the cache until then are clean, because the flush before the first job wrote them back, so they can't land on the GPU's pixels.
- QuartzCore calls `IOSurfaceLock` and `IOSurfaceGetBaseAddress` in its software renderer, a destructor (`~IOMFBDisplay`) and `CAIOSurfaceCodingProxy`, and nowhere in its OpenGL renderer [source, a scan of its calls through stubs]. So backboardd shouldn't write into a surface while it draws a picture; other ways in weren't looked for.
- **Trap:** today "the job is over" also means "flushed". If the wait in between no longer flushes, `drm.c` has to remember up to which job it was flushed, or `wait_for` returns early and the last flush never happens. Mesa always asks `cpu_prep` for shared buffers (`fd_bo_state`, `freedreno_bo.c:829`), so that case can be caught there.

**Expected** [calculated]: 2 flushes for jobs per picture instead of 7.2 to 7.8, so about 2.2 ms less of 38.4, or 6 %: 26 pictures per second would become about 27.6. More if refilling the cache costs much.

**Not chosen:** write-combined surfaces (`--uncached`): the processor reads them when apps draw in software, and that is slow. Flushing by page: a full-screen picture takes 1.9 ms, more than everything (0.39).
**Left for later:** the display's own flush for each picture. It is needed only if the processor drew the surface.

### Downloaded (2026-12-27, with the user's yes)

| What | From | To |
|---|---|---|
| kgsl: `drivers/gpu/msm/`, `drivers/iommu/msm_iommu*`, `include/linux/msm_kgsl.h` | github.com/voron00/android_kernel_lge_mako, the commit we have (`5efc0d87`) | `reference/mako-kernel` |
| Mesa 26.2.4, tag `mesa-26.2.4`, commit `96cb4312`; still has `freedreno/a3xx` | gitlab.freedesktop.org/mesa/mesa | `reference/mesa` |
| `a300_pm4.fw` (9220 bytes, sha256 `f78c57e8...`), `a300_pfp.fw` (1156 bytes, `b6e66400...`) | gitlab.com/kernel-firmware/linux-firmware, commit `6569e83c`, folder `qcom/` | `firmware/adreno/` |

26.2.4 because 5420Xnu's patch with the iOS build changes is for it. Of the tools for building Mesa, `meson`, `python-mako`, `python-yaml` and `python-packaging` are installed. For iOS, `zig` may be needed too (Arch's `extra`, through system-config).

## Changing iOS's files without writing to the phone

`xnu/build.py --emmc-root A --overlay B`: A is what the phone has, B what it should have. The blocks that differ go into the image, and the storage driver
uses them instead of the eMMC's (`read_root` in `xnu/storage.c`). They travel in the RAM disk slot, at most 8192 blocks. Both volumes come from `tools/patch_rootfs.py`.

Programs for iOS are built with `user/build.py`: clang, Apple's linker from the AUR package `cctools`, stand-ins for the libraries, and m0xnu's `codesign.py`. The
AUR package only builds with `ac_cv_prog_cc_c23=no` (autoconf 2.73); system-config's task `cctools` does that.

## Known problems

1. **Timer interrupts.** If the phone starts us non-secure, the fast interrupts (FIQ) that Apple's timer uses don't arrive.
   5420Xnu met exactly this and sends the timer through normal interrupts instead (`exy_irq_entry` in `fiq.S`). ios-jflte
   copies the idea for this chip, untested. [source]
2. **Krait is not a Cortex-A9.** Places 5420Xnu had to patch for its A15, probably needed here too: instruction cache and TLB flushes
   that the A9 broadcasts to other cores by itself, and cache loops written for the A9's cache size. [source; for Krait unverified]
3. **Several cores.** Still unsolved on the A15: programs crash at random with more than one. Start with `cpus=1`. [reported]
4. **GPU, probably the biggest job.** iOS 9's interface needs an OpenGL ES driver (5420Xnu `DEVLOG.md`). Mesa supports the
   Adreno 320 through freedreno, but nobody has been found who built that for iOS. On Linux, a Nexus 7 (same chip) project
   reports hangs with it. [reported]
5. **Wi-Fi** is Qualcomm's own (WCN36xx) and needs firmware running on a separate processor. None of the three projects has
   a driver for it. [source for the hardware]
6. **Logs.** Without a log every failure looks the same, so milestone 1 comes first. Options: screen, RAM log, serial.
7. **Watchdog.** The three ports arm a watchdog, so a hang ends in a reset instead of a stuck phone. Keep that.

## Firmware

- iPhone 4S `iPhone4,1` 9.3.5 `13G36`. ios-jflte's `tools/fw.py` fetches and decrypts the kernelcache (18.9 MB), the device tree and the
  restore ramdisk (20.8 MB) with public keys. The full root filesystem image is 1475 MiB. [source: its NOTES.md]
- 5420Xnu uses the iPad 2 (`iPad2,2`) build instead. Its addresses don't all match the iPhone 4S ones.
- App Store apps with encryption, iCloud and other Apple services won't work or can't be expected to. [unverified]
