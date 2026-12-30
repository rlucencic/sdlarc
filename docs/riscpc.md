# Acorn RiscPC (ARM610 / ARM710 + IOMD + VIDC20) Bring-Up Plan

Exploration notes for adding Acorn **RiscPC 600 / 700** support to `esp32arc` + `sdlarc`
alongside the existing 26-bit Archimedes models (A440, A3010, A3020, A5000, A540).

## Verified ROMs Available (`~/sdlemu/arc/roms/`)

| File | Size | Version String | Target CPU |
|---|---:|---|---|
| `riscos350.rom` | 2 MB | `RISC OS 3.50 (18 Feb 1994)` | ARM610 (RiscPC 600) |
| `riscos360.rom` | 4 MB | `RISC OS 3.60 (13 Apr 1995)` | ARM610 / ARM710 (RiscPC 600/700) |
| `riscos370.rom` | 4 MB | `RISC OS 3.70 (30 Jul 1996)` | ARM610 / ARM710 / StrongARM |
| `riscos371.rom` | 4 MB | `RISC OS 3.71 (19 Feb 1997)` | ARM610 / ARM710 / StrongARM |

## 1. CPU Core: ARMv3 (`ARM610` / `ARM710`)

`esp32emu/components/arm2` is a 26-bit ARMv2/ARM3 core (`ARM2_PAGES = 16384`, PSR packed in `R15`).
RiscPC requires a 32-bit **ARMv3** core (gated behind a desktop-only compile flag so ESP32 builds
remain untouched):

- **Program Status Registers:** Separate 32-bit `CPSR` + banked `SPSR_fiq`, `SPSR_irq`, `SPSR_svc`,
  `SPSR_abt`, `SPSR_und`; `MRS` and `MSR` instructions.
- **Modes:** 26-bit compatibility modes (`USR26`/`FIQ26`/`IRQ26`/`SVC26`, used by RISC OS 3.5–3.7)
  **and** 32-bit modes (`USR32`/`FIQ32`/`IRQ32`/`SVC32`/`ABT32`/`UND32`), with banked `R13`/`R14`
  for `ABT` and `UND`.
- **CP15 ARMv3 System Control & 2-Level MMU:**
  - `R0` ID: `0x41560610` (ARM610) or `0x41007100` (ARM710)
  - `R1` Control: `M` (MMU enable), `A` (align fault), `C` (cache), `W` (write buffer),
    `P` (Prog32), `D` (Data32), `L` (late abort), `B` (endian)
  - `R2` Translation Table Base (16 KB L1 table, 4096 entries × 1 MB)
  - `R3` Domain Access Control (16 × 2-bit domains)
  - `R5` Fault Status (FSR), `R6` Fault Address (FAR)
  - `R5`/`R6`/`R7` TLB & IDC flush/purge operations
  - L1 Section (1 MB) + L2 Large Page (64 KB) / Small Page (4 KB) hardware walker with software
    TLB cache (same pattern as `esp32sun/sun4m` SRMMU).

## 2. Physical Memory Map (IOMD)

| Physical Range | Size | Device |
|---|---:|---|
| `0x00000000–0x003FFFFF` | 2–4 MB | OS ROM (`riscos350`–`riscos371`), mirrored at reset until MMU enabled |
| `0x02000000–0x021FFFFF` | 1–2 MB | Optional VRAM (dual-ported video RAM) |
| `0x03010000–0x03013FFF` | 16 KB | SMC FDC37C665GT SuperIO (floppy, IDE, serial, parallel — reuses `c711.c`) |
| `0x03200000–0x032001FF` | 512 B | **IOMD** (`ID = 0xD4E7`): IRQ A/B/C/D, FIQ, DMA IRQ, T0/T1, PS/2 kbd, mouse, I²C CMOS, 6× DMA |
| `0x03240000–0x033FFFFF` | — | Podule / EASI expansion slots (reuses `scsicard.c` EtherH / SCSI podules) |
| `0x03400000–0x035FFFFF` | — | **VIDC20** write port |
| `0x10000000–0x1FFFFFFF` | up to 256 MB | 4 × 64 MB DRAM SIMM banks (8–64 MB typical) |

## 3. VIDC20 (`0x03400000`)

- 256-entry 24-bit palette (`0x00xxxxxx` data, `0x10xxxxxx` address), border (`0x40xxxxxx`),
  cursor palette (`0x50–0x70xxxxxx`).
- Horizontal & vertical timing (`0x80–0x9Fxxxxxx`) supporting modes up to 1600×1200.
- Pixel depths: 1, 2, 4, 8 bpp (CLUT), 16 bpp (RGB555), and 24/32 bpp (XBGR8888), with
  double-buffered DMA from VRAM or DRAM via IOMD Video DMA (`VIDCUR`/`VIDEND`/`VIDSTART`/`VIDINIT`).
- 32-pixel-wide 2 bpp hardware cursor via IOMD Cursor DMA.
- 16-bit stereo linear PCM sound (`SD0CURA/B`, `SD0ENDA/B`) via IOMD Sound DMA channel 0 alongside
  legacy 8-bit µ-law.

## 4. Phased Implementation Plan

1. **Phase 1 — `arm32` core in `esp32emu`:** ARMv3 instruction set (`MRS`/`MSR`, `CPSR`/`SPSR`,
   32-bit/26-bit modes) + CP15 2-level MMU + unit tests.
2. **Phase 2 — `iomd.c` + `vidc20.c` in `esp32arc`:** Minimal RiscPC board booting `riscos350.rom`
   (2 MB, ARM610) to the RISC OS 3.50 desktop (reusing `c711.c`, `ide.c`, `floppy.c`, `cmos.c`).
3. **Phase 3 — RISC OS 3.60 / 3.70 (4 MB) + `sdlarc` integration:** Add `RiscPC 600` / `RiscPC 700`
   models, 16/24-bit VIDC20 modes, 16-bit stereo sound, and smoke test.
