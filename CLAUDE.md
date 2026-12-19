# sdlarc: the Acorn Archimedes on Linux and macOS through SDL 3

esp32arc's Archimedes (`../esp32arc/components/archimedes`, platform
independent) on the sdlemu runtime (`../sdlemu`, its CLAUDE.md: the
workflow, the Pi, the lessons), the ARM2 esp32emu's. The machine's own
behaviour, lessons and tests are esp32arc's CLAUDE.md; this project is the
glue.

## Layout

| Path | What |
|---|---|
| `src/main.c` | The Archimedes as an `emu_machine_t`: esp32arc's `main/main.c` through `../sdlemu/tools/port_glue.py` and `port_finish.py`, then by hand: RAM and ROM on ARM2 pages by `posix_memalign()`, the picture copied line by line as the raster passes (the core's `copy_by_line`, in the emulation thread: the boards' copier task on another core caught games drawing during the frame half done, see below), the console's `C` frame timing in nanoseconds (reported as a 1 GHz clock's cycles), the ROM message, `shutdown()` saves the CMOS RAM and writes the discs back |
| `src/settings.c` | esp32arc's, over `emu/nvs.h` (section `arc`, each model's and OS's CMOS RAM as hex) |
| `src/rom_store.c` | A file in `~/sdlemu/arc/roms/` (`emu_rom_dir()`) of the OS's ROM size (or up to 16 bytes more: Arthur's images) that holds it (any name) |
| `TODO.md` | The desktop's own list (esp32arc's `TODO.md` is the core's and the board's): the ARM3 models and the A3010 (2026-12-19) |
| `CMakeLists.txt` | The core's sources globbed; `ARM2_PREFETCH` (esp32emu's ARM2 keeps the two instructions it has fetched when a store overwrites them, as the chip's pipeline does: Elite's protection); `ARM2_ARM3` (the ARM3: the A5000, the A440's upgrade; the boards' build hasn't it) |

Keep `src/main.c` in step with esp32arc's `main/main.c`.

## Build, run, check

```sh
../sdlemu/tools/pi.sh sdlarc build
../sdlemu/tools/pi.sh sdlarc headless     # or run: the window here
../sdlemu/tools/console.sh i c
../sdlemu/tools/pi.sh sdlarc shot out.png
```

Console: the runtime's (`h`) and esp32arc's: `k <hex>` tap a key (47
Return), `K <hex> 0|1`, `m <dx> <dy> <btn>` (1 Select, 2 Menu, 4 Adjust),
`P <x> <y> <btn>`, `T <text>`, `R <os> <KB> [model]`, `C [n|stop]` frame
timing.

Checked on the Pi (2026-11-15, headless): the A440 (4 MB) with RISC OS
3.11 at 100% to its desktop and icon bar (~20 s), RISC OS 2.00 to its
desktop.

Software (2026-12-02, the Linux PC, windows drawn in software while its
NVIDIA driver and kernel module disagreed; the user's TOSEC 2012 set, the
A440 with RISC OS 3.11 and 4 MB). Running a disc's application: F12 (`k
0c`), `filer_opendir adfs::0.$` (the Filer sees its !System: Draw, Elite
and Sim City need System: set), Return, F12, `filer_run adfs::0.$.!App`,
Return. Games to their titles or into play: Lemmings, Oh No! More
Lemmings, James Pond, Nebulus, Pacmania, Populous, Speedball 2, SWIV, Star
Fighter 3000, Poizone (its OK box: `P 254 170`), Mad Professor Mariarti,
EGO: Repton 4, Lander; Elite to its manual word check and Sim City to a
new city (both on the icon bar first: a click there); the demos Spheres of
Chaos and RiscDream; Draw and Speech! on the icon bar. What they needed:
- **Short and long images**: 814080 (half a cylinder short), 815104 and
  the like (cut at a sector), 820224 (a sector more): esp32arc's
  `floppy.c` takes any size up to a track over 800 KB as ADFS D/E now. The
  Application Suite's disc 2 (820224) has its extra sector inside, not at
  the end (a bad dump: three of its applications' sprites shifted); the
  rest of it works.
- **Poizone's scrolling message in pieces**: the copier thread copied while
  the program drew on (here the emulation runs a frame in a fraction of a
  millisecond), and a copy at the display's start still caught the message
  half drawn (it's written during the frame). Line by line now.
- **Elite aborted at the slot's end + 4** (&80004 with 4 MB, &7A004 with
  1 MB): its unpacker stores over the instruction after next and counts on
  the ARM2 running the old one (prefetched): the new one jumped into
  zeroed memory. `ARM2_PREFETCH`.

- Multi-disc games: the console's `F <drive> <name>` swaps (0 is :0, 1
  :1; images on the command line all go into :0, the last one staying):
  Chuck Rock ("Insert disk 2 & press fire": disc 2 into :0, then Space;
  swapped too soon, while the intro still read disc 1, the game read the
  wrong disc and stuck) to its title; Cannon Fodder ("Please insert disk
  2 in internal drive": :0) to its recruits, briefing and Mission 1 in
  play, and from disc 3 (maps 37-72: the moor, interior and second desert
  sets) Mission 13, "Much Much Moor", in play: the game knows its discs by
  `Disk2.2/DSK` and `Disk3.3/DSK`, picks disc 3 from map 37 on, and its
  save (`*/CSG`, on a blank disc: `F 0 +`) starts with the 0-based map,
  the mission at &18 (map 36, mission 13: "Insert disk 3", then Mission
  13 phase 1 from disc 3). Its pointer is its own: `m`, 0.75 pixels a
  count. Zool to its code-sheet check. Simon the Sorcerer (ten discs; on
  the icon bar, a click there) to its manual check: "Click on compass
  point where (a symbol) appears on page n". A click off the points it
  takes leaves the question; two wrong answers and the game exits
  (`exit()` from its script interpreter: the game's rule, not a fault).
- **Chuck Rock's title had 56 lines of noise at the bottom**: its display
  is 256 lines (VDSR 52, VDER 308) but its border window ends at line 252
  (VBER), and VIDC blanks the display outside the border's window: the
  picture now keeps those lines black (esp32arc's `vidc.c`, `top` and
  `bottom`).
- **Sound** (2026-12-02, the Linux PC, the emulator's own PipeWire stream
  recorded: sdlemu's CLAUDE.md): BASIC's `SOUND 1,-15,89,100` plays
  434.9 Hz, middle C 258.5 Hz: 20 cents under concert pitch, which is
  RISC OS 3.11's own tuning (`Sound_Pitch` gives &32D7BB3 for &4000, a
  32-bit phase step at its 48 us: 258.60 Hz), the emulation within 0.06%
  of it. Lemmings' level: the game's 62,500 bytes a second (8 channels,
  SFR 14), stereo, the queue 63 ms, the rate within 0.01%, never dry; its
  silences fade to 0 (the high pass), not cut. Its menu and levels steer
  a pointer of the game's own from the mouse's moves: the console's `m`
  moves it, `P` (worked out from the OS's pointer) doesn't. Heard on the
  user's speakers: right.

The A5000 and the A440's ARM3 (2026-12-19, TODO 1; esp32arc's CLAUDE.md,
"The ARM3"): the Model row's third button, a CPU row (the A440: ARM2 or
ARM3 at 25 MHz; the others their own), its CMOS apart (`cmos6`), the CPU
card's line with the cache's state and its hits. On the Pi 5 (headless)
the A5000 runs at 100%, the emulation's thread 6% of a core at the RISC OS
3.11 desktop, 17% in a BASIC loop (10.6 million instructions a second);
the Mac 7% at the desktop. sdlemu's smoke test has it (`a5000`, the IDE
disc from smoke.conf's `arc-hd`).

The A3010 (2026-12-19, TODO 1; esp32arc's CLAUDE.md, "The A3010"): the
Model row's second button (the row in age order through `model_order[]`;
`settings.model` keeps `arc_model_t`, the A3010 3), 1, 2 or 4 MB, its CMOS
apart (`cmos7`), no hard disc. Gamepads: `gamepad()` makes pads 0 and 2
the A3010's joystick 0, 1 and 3 joystick 1 (`arc_joystick()`); on the
other models it gives the keys the runtime gives a machine without
joysticks (cursor keys, Space, Return), counted with the keyboard's
(`pad_keys()`: `hid_key()` notes those six), and `gamepad_keys` keeps
Start Return and Back Escape on all. The machine card has a Joysticks row
(the A3010's). Checked on the Mac (headless, SDL's virtual pads):
`Joystick_Read` gives &10040, &C0C0, &4000; the A440's pad the cursor keys,
Space, Return (BASIC's INKEY), Back Escape, Start Return. sdlemu's smoke
test has it (`a3010`: pad 0 holds up and fire while BASIC reads it; no
disc). Its desktop starts as on a TV (640 x 256, 50 Hz; the A3020 and
A5000 keep their VGA monitor's 640 x 480): the IOEB's monitor ID,
esp32arc's lessons.

The A540 and more than 4 MB (2026-12-19, TODO 1; esp32arc's CLAUDE.md,
"The ARM3"): the Model row in the order the machines came out (A440,
A540, A5000, A3010, A3020 / A4000), the A540's System row all three OSes
and Memory 4, 8 or 16 MB, the A440 up to 8 MB and the A5000 2, 4 or 8 MB
(a second MEMC); more than 4 MB only with RISC OS 3.11 (`os_set()` drops
the memory to 4 MB for Arthur or RISC OS 2.00, `ram_set()` picks RISC OS
3.11 above it: RISC OS 2.00's Wimp says "Too many pages in this
machine"); `RAM_MAX` 16 MB; the A540's CMOS `cmos8`-`10`; the card's
Memory row names the MEMCs ("Four MEMC1a"). On the Mac the 16 MB A540 at
100%, 13% of a core at BASIC's prompt. sdlemu's smoke test has it (`a540`:
16 MB, RISC OS 3.11's page count). Desktop only, as every later model (the
user's call).

The A540's SCSI disc and RISC OS 2.01 (2026-12-19, the user's ROMs from
arcarc.nl; esp32arc's CLAUDE.md, "The A540's SCSI card"): `ARC_PODULES`
and esp32emu's `scsi` and `wd33c93` in CMakeLists.txt; `rom_store.c`
finds the card's ROM by its expansion card header (Acorn's product 2,
the AKA31's first: `rom_store_scsi_card()`) and fits it to the A540 when
there; the drives are four (`DRIVE_SCSI`: the card's disc, an `.hdf`, a
blank from the same sizes); the Discs row says whether the card is there.
OS ROMs: the data folder's newest of each OS (`rom_store.c`'s `rank()`:
RISC OS 2.01 over 2.00, 3.11 over 3.10, the German 3.19 only alone: the
folder's order no longer decides), the System row's buttons "RISC OS 2"
over the version found ("2.01 (05 Jul 1990)", or "no ROM":
`rom_store_version()`, looked for once), `--choice "System=RISC OS 2"`;
more than 4 MB with RISC OS 3 or 2.01 and up (`os_takes_memcs()`, and
`start()` gives 4 MB to an OS that can't). RISC OS 2.01 runs the 16 MB
A540 and the 8 MB A440, its cache on. Checked on the Mac: the A540 with
`aka31.rom`, a new blank SCSI disc (`F 3 +`), `*CDir` and `*Cat` on it.

Checked on the Mac (2026-12-19): Arthur 1.20 (A440 4 MB) to its blue
desktop; A3020 (RISC OS 3.11, 4 MB) with `BLANK0002.hdf` (`IDEDisc4`,
`*Cat :4`) and `RO3Apps1.adf`; A540 (RISC OS 3.11, 16 MB) with `aka35.rom`
(auto-selected over `aka31.rom` and rejecting the duplicated-page
`aka32.rom` dump), `SCSIDisc4` blank SCSI disc, and CDFS CD-ROM at SCSI
ID 4 (*The RISC DISC Vol. 1*, 510 MB ISO: `*Devices`, `*CDFS`, `*Cat`,
and Filer window `CDFS::0.$` with app sprites); *Star Fighter 3000* on
A5000 (320×256 8 bpp, 8.17 MIPS, 97.2% ARM3 cache hit rate); *Spheres of
Chaos* on A540 (320×256 8 bpp, 8.22 MIPS, 99.4% ARM3 cache hit rate);
*SWIV* on A3010 (320×256 4 bpp, started via A3010 joystick port 0). Also
fixed two desktop UX bugs in `esp32arc`: brief clicks/taps falling between
RISC OS's 100 Hz ticks during `sdlarc`'s frame sleep (`MIN_HOLD` 25 ms in
`keyboard.c`), and empty IDE `:4` stalling ADFS for several seconds at
boot/click (`ide.c` now aborts immediately when no `.hdf` is inserted).

Not yet: the window and mouse by hand on the Pi, Simon the Sorcerer past
its manual check (the answers are in its manual).
