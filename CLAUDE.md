# Project instructions (nexus-4-ios)

Read `docs/PLAN.md` for the current state, then `docs/NOTES.md`. Keep both up to date.

- **Writing to the phone:** ask before every flash, erase, format or `dd`, naming the partition. Prefer
  `fastboot boot`, which is meant to run from RAM. Never write the bootloader partitions (`sbl1`-`sbl3`, `tz`, `rpm`, `aboot`)
  or the partitions with the radio calibration and IMEI.
- **Backups of the phone are private** (IMEI, calibration, possibly accounts). Never print, commit or upload them.
- **Apple, Google and Qualcomm files** (IPSW, kernelcache, root filesystem, firmware) stay in `firmware/`. If this becomes
  a git repo, ignore that folder before the first commit.
- **Third-party code:** read a script before running it. Several reference tools write to partitions or need root.
- Mark every hardware claim: **[source]**, **[measured]**, **[reported]** (a project says so) or **[unverified]**.
- The reference projects are GPL-3.0. Code taken from them makes ours GPL-3.0 when published.
- If a milestone's test fails, stop and report instead of working around it.
