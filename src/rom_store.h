#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "arc.h"

#define ROM_MAX_SIZE    ARC_ROM_MAX

/* Load the ROM of `os` into buf (ROM_MAX_SIZE bytes): a file in the machine's
 * roms/ folder (any name) that holds that OS (the boards also read flash
 * partitions), the newest version where there are several (RISC OS 2.01
 * over 2.00, 3.11 over 3.10, the German 3.19 only alone). Its size in
 * *size, its version ("RISC OS 3.11 (29 Sep 1992)") in *name.
 */
bool rom_store_load(arc_os_t os, uint8_t *buf, uint32_t *size, const char **name);

/* The version rom_store_load() would take for `os`, looked for once (the
 * setup screen's System row); NULL: none there
 */
const char *rom_store_version(arc_os_t os);

/* Acorn's SCSI expansion card's ROM (32 or 64 KB into buf: the A540's
 * hard disc), from the roms/ folder by its expansion card header (the
 * AKA31's first); its card's name in *name
 */
bool rom_store_scsi_card(uint8_t *buf, uint32_t *size, const char **name);

/* Optional i-cubed EtherH (EtherLan 500/600) podule ROM (up to 64 KB) from
 * roms/ by its expansion card header (manufacturer 0x0046, product 0x00D4,
 * 0x00EC, or 0x011C) */
bool rom_store_eth_card(uint8_t *buf, uint32_t *size, const char **name);

/* Load a RiscPC ROM (RISC OS 3.50 2 MB, or 3.60/3.70 4 MB) into buf (4 MB) */
bool rom_store_load_riscpc(int pref, uint8_t *buf, uint32_t *size, const char **name);

/* Where the last one loaded came from: on the Pi always "the data folder"
 * (the boards: "the flash" or "the SD card")
 */
const char *rom_store_source(void);
