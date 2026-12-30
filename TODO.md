# sdlarc to do

Proposed work. Changes to the Archimedes itself go into
[esp32arc](https://github.com/rlucencic/esp32arc)'s core
(`components/archimedes`) and esp32emu's ARM2; esp32arc's `TODO.md` has the
core's and the board's lists. This one is the desktop's.

Where it stands (2026-12-19): the A440 (ARM2 at 8 MHz, Arthur 1.20, RISC OS
2.00 or 3.11) and the A3020 / A4000 (ARM250 at 12 MHz with SWP, the 82C711,
the IOEB, RISC OS 3.11, an IDE hard disc), the same machines as on the Tab5;
and the desktop's own (item 1): the A440's ARM3 upgrade, the A540, the
A5000 and the A3010 (the later models stay off the board: the user's
call), up to 16 MB.

1. **The later models: ARM3 and the rest of the ARM250's** (the user's
   request, 2026-12-19). Desktop first, as sdltt's TT and Falcon and
   sdlpc's 386: behind a flag in esp32arc's core, so the Tab5's objects
   stay as they are. The A5000 was left out of esp32arc on purpose (the
   user's call: it would never reach full speed on the board); the
   desktop has the time. What it takes:
   - **The ARM3**: an ARM2 with SWP, a 4 KB cache and coprocessor 15's
     registers (the ID, the cache's control and its cacheable, updateable
     and disruptive areas, which RISC OS sets at start), the core clocked
     apart from MEMC's memory: 25 or 26 MHz in the cache, the memory's
     speed on a miss. esp32emu's ARM2 has the ARM250's SWP already; the
     cache can begin as timing alone (its tags), as esp32ste's 68030
     caches are.
   - **The models**, roughly in the order they build on what's there:
     the A440 with an ARM3 upgrade (the A440 as it is, a CPU row); the
     A5000 (an ARM3 at 25 MHz, MEMC1a, VIDC1a, IOC with the 82C710 for the
     floppies (high density), IDE, serial and parallel, RISC OS 3.11, 2 to
     8 MB); the A540 (an ARM3 at 26 MHz, more MEMCs for up to 16 MB, SCSI);
     the A3010 (the ARM250 without the hard disc, its joystick ports).
   - **The setup screen**: the Model row with the System, Memory and CPU
     rows following it, as sdltt's and sdlami's.
   - **Checks**: RISC OS 3.11 to the desktop on each, the cache off and on
     (`*Cache Off` / `On`, RISC OS's ARM3 support), games and demos that
     want an ARM3 against the A440's speed.
   - Done 2026-12-19 (CLAUDE.md, esp32arc's CLAUDE.md "The ARM3"): the
     ARM3 in esp32emu's ARM2 core behind `ARM2_ARM3` (coprocessor 15, its
     cache's tags, its two clocks), the A440's upgrade (the CPU row) and
     the A5000 (the Model row; 2 or 4 MB). RISC OS 3.11 turns the cache on
     (`*Cache`: "Cache on"; Off gives the A3020's speed to the tick); RISC
     OS 2.00 and Arthur run with it off. Dhrystone against !SICK's on real
     machines: the A5000 4.27 times the A440 (real 4.82), the A440's ARM3
     3.41 (real 3.66). On the Pi 5 the A5000 at 100%, 6-17% of a core; the
     nightly smoke test has it. And the A3010 (2026-12-19): the A3020
     without the hard disc, 1 MB and up, its two joystick ports on the
     IOEB (gamepads; RISC OS 3.11's Joystick module reads them), a TV's
     monitor lead (the desktop at 640 x 256, 50 Hz), the smoke test's
     `a3010`. And the A540 (2026-12-19): an ARM3 at 26 MHz with the
     memory at 12 MHz, a MEMC for each 4 MB (4, 8 or 16 MB; a second MEMC's
     8 MB on the A440 and A5000 too), RISC OS 3.11 above 4 MB, Dhrystone
     within 5% of the real one's ratio, the smoke test's `a540`; its SCSI
     disc (Acorn's AKA31/AKA32/AKA35 card: the ROMs from arcarc.nl,
     esp32emu's WD33C93A and SCSI disc, esp32arc's "The A540's SCSI card")
     and RISC OS 2.01, its own OS. Blank SCSI discs now get `"SCSIDisc4"`
     (`arc_hd_create_named()`), and the SCSI card's CD-ROM at SCSI ID 4
     (Sony CDU-541, `.iso`, `rom_store.c` preferring full AKA32/AKA35
     CDFS & SCSI ROMs over AKA31) is wired into CDFS (checked in `sdlarc`
     with *The RISC DISC Vol. 1* 510 MB ISO: `*Devices`, `*CDFS`, `*Cat`,
     Filer window `CDFS::0.$`). ARM3 and A3010 games checked in `sdlarc`:
     *Star Fighter 3000* on A5000 (8.17 MIPS, 97.2% cache hits), *Spheres
     of Chaos* on A540 (8.22 MIPS, 99.4% cache hits), and *SWIV* on A3010
     (started via joystick port 0). ARM2 `STR` (`2N` uncached) and ARM3 `STM`
     (no extra internal cycle when cached) fixed in `esp32emu`'s `arm2.c`:
     Dhrystone ratios now match real `!SICK` closely (A440+ARM3 3.58× vs real
     3.66×, A540 4.60× vs real 4.60×). All 6 Archimedes smoke tests (`arc`,
     `a5000`, `a540` with CDFS, `a3020`, `arthur`, `a3010`) pass on Pi 5.

## Roadmap (2026-12-30)

- [x] Add `.apd` / `.jfd` / `.hfe` copy-protected disc image support. (Done 2026-12-30: `.hfe` v1/v3, `.apd` `"APDX0001"`, and `.jfd` `"JFDI"` parsers with optional zlib gzip inflation and MFM bitstream sector decoding in `esp32arc/floppy.c`; accepted in `sdlarc`.)
- [x] Add Ethernet podule backed by `usernet`. (Done 2026-12-30: i-cubed EtherLan 500 / EtherH DP8390/NS8390 Ethernet podule in podule slot 1 with 32 KB packet RAM, built-in Acorn Expansion Card header + optional EtherH ROM loader, backplane IRQ routing, and `usernet` NAT in `esp32arc/scsicard.c` and `sdlarc`.)
- [x] Explore RiscPC (ARM610/710 + VIDC20) support. (Done 2026-12-30: implemented ARMv3 `arm32` core with CP15 2-level MMU in `esp32emu/arm32`, IOMD + VIDC20 + hardware pointer + PS/2 KART + quadrature mouse in `esp32arc/riscpc.c`, and integrated **RiscPC 600** into `sdlarc` — verified booting `riscos350.rom` to the RISC OS 3.50 Desktop at 100% speed.)
