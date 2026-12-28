# The other way: iOS 6 as an Android app

Not chosen (2026-12-27). Kept in case the real kernel fails. It would reuse the engine from `~/Desktop/surface-rt/ios`: PortQuarry
answers iOS's system calls while Apple's ARMv7 code runs directly on the CPU. Less work, but no real iOS kernel.

Read in the source, never run:

- PortQuarry's Android app is arm64 only and needs Android 7 or newer. Its interpreter would be too slow (on the Surface RT, no
  first frame within 75 s), so the native engine is needed.
- Mainline Linux isn't an option: the Nexus 4 device tree has eMMC, regulators and volume keys, but no display, touch or USB.
- The 3.4 Android kernel has seccomp filters with traps, and returns from a trap with the registers intact
  (`syscall_trace`, `arm_syscall` with -1). `CONFIG_SECCOMP=y` in LineageOS 15.1 and in voron00's unofficial 18.1.
- `memfd_create` is in the 18.1 source but not in 15.1.
- That 18.1 build ([archive.org](https://archive.org/details/lineage-18.1-20230712-UNOFFICIAL-mako-signed)) needs repartitioning.
  Its published build is older than the last source commit, so check that `memfd_create` is really in it.

Changes the engine would need:
1. `flush_code`: this kernel's `cacheflush` returns success even when it skipped a page. Our code relies on EFAULT, so the
   pages have to be touched first, or stale code runs.
2. `MADV_POPULATE_READ` and `MAP_FIXED_NOREPLACE` don't exist in 3.4.
3. A 32-bit build of the app with the engine connected. Unknown: whether Android's app sandbox allows the helper process.

First test: the engine's own checks (`ios/native`) through `adb shell`, without an app.
