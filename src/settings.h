#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "arc.h"

/* Desktop-only RiscPC 600 (ARM610 + IOMD + VIDC20) model */
#define ARC_MODEL_RISCPC    ((arc_model_t)(ARC_MODEL_A540 + 1))

/* Machine settings kept in NVS (namespace "arc") */
typedef struct {
    uint8_t model;          /* arc_model_t */
    uint8_t os;             /* arc_os_t (all but the A440 and A540: RISC OS 3) */
    uint16_t ram_kb;        /* 512 KB to 16 MB (settings_min_kb() to settings_max_kb()) */
    uint8_t arm3;           /* the A440 with an ARM3 at 25 MHz (an upgrade's) */
    uint8_t menu_middle;    /* the mouse's Menu button: 0 the right one, 1 the middle one */
    uint8_t net;            /* Ethernet podule (EtherLan 500 / EtherH in slot 1, usernet): 0 off, 1 on */
} settings_t;

extern settings_t settings;

void settings_load(void);
void settings_save(void);

/* A model's least and most memory: the A440 512 KB, the A3010 1 MB, the
 * A540 4 MB, the others 2 MB; the A540 up to 16 MB (a MEMC each 4 MB), the
 * A440 and A5000 8 MB (a second MEMC: Simtec's, Atomwide's, IFEL's cards),
 * the ARM250 machines 4 MB. More than 4 MB needs RISC OS 3 or 2.01 (main.c's
 * os_takes_memcs(): RISC OS 2.00's Wimp says "Too many pages in this
 * machine", Arthur uses 4)
 */
uint16_t settings_min_kb(arc_model_t model);
uint16_t settings_max_kb(arc_model_t model);
/* All but the A440 and A540: RISC OS 3 only */
bool settings_riscos3_only(arc_model_t model);

/* Each model's and OS's CMOS RAM (ARC_CMOS_SIZE bytes; they use it
 * differently): false if none was saved yet
 */
bool settings_load_cmos(arc_model_t model, arc_os_t os, uint8_t *cmos);
void settings_save_cmos(arc_model_t model, arc_os_t os, const uint8_t *cmos);
