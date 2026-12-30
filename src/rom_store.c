#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "emu/emu.h"
#include "emu/log.h"
#include "rom_store.h"

static const char *TAG = "rom";

static const uint32_t sizes[] = { 512 * 1024, 512 * 1024, 2 * 1024 * 1024 };
static char s_name[64];

/* An image's version as a number for choosing among an OS's images: 120,
 * 200, 201, 310, 311; RISC OS 3.19 (the German one) below them all
 */
static int rank(const char *version)
{
    const char *p = version;
    while (*p && (*p < '0' || *p > '9')) {
        p++;
    }
    int v = 0;
    for (; *p && ((*p >= '0' && *p <= '9') || *p == '.'); p++) {
        v = *p == '.' ? v : v * 10 + (*p - '0');
    }
    return v == 319 ? 1 : v;
}

/* The image of `os` to take: of the files in the machine's roms/ folder of
 * its size (Arthur's often have a byte too many: those too) that hold it,
 * the newest version (RISC OS 2.01 over 2.00, 3.11 over 3.10; 3.19 only
 * alone): the folder's order doesn't decide. Its path and version into
 * path and version; false if none
 */
static bool find(arc_os_t os, uint8_t *buf, char *path, size_t path_len, char *version, size_t version_len)
{
    DIR *dir = opendir(emu_rom_dir());
    if (dir == NULL) {
        return false;
    }
    int best = -1;
    struct dirent *e;
    while ((e = readdir(dir)) != NULL) {
        char p[1500];
        struct stat st;
        snprintf(p, sizeof(p), "%s/%s", emu_rom_dir(), e->d_name);
        if (e->d_name[0] == '.' || stat(p, &st) != 0 || st.st_size < sizes[os] || st.st_size > sizes[os] + 16) {
            continue;
        }
        FILE *f = fopen(p, "rb");
        if (f == NULL) {
            continue;
        }
        char name[64];
        arc_os_t found;
        bool ok = fread(buf, 1, sizes[os], f) == sizes[os] &&
                  arc_rom_identify(buf, sizes[os], &found, name, sizeof(name)) != NULL && found == os;
        fclose(f);
        if (ok && rank(name) > best) {
            best = rank(name);
            snprintf(path, path_len, "%s", p);
            snprintf(version, version_len, "%s", name);
        }
    }
    closedir(dir);
    return best >= 0;
}

bool rom_store_load(arc_os_t os, uint8_t *buf, uint32_t *size, const char **name)
{
    if ((unsigned)os > ARC_OS_RISCOS3) {
        return false;
    }
    char path[1500];
    if (!find(os, buf, path, sizeof(path), s_name, sizeof(s_name))) {
        return false;
    }
    FILE *f = fopen(path, "rb");
    bool ok = f != NULL && fread(buf, 1, sizes[os], f) == sizes[os];
    if (f != NULL) {
        fclose(f);
    }
    if (!ok) {
        return false;
    }
    EMU_LOGI(TAG, "ROM from %s", path);
    *size = sizes[os];
    *name = s_name;
    return true;
}

const char *rom_store_version(arc_os_t os)
{
    static char versions[ARC_OS_RISCOS3 + 1][64];
    static bool looked[ARC_OS_RISCOS3 + 1];
    if ((unsigned)os > ARC_OS_RISCOS3) {
        return NULL;
    }
    if (!looked[os]) {
        /* (a buffer of its own: the machine's ROM copy may be running) */
        uint8_t *buf = malloc(sizes[os]);
        char path[1500];
        looked[os] = true;
        if (buf == NULL || !find(os, buf, path, sizeof(path), versions[os], sizeof(versions[os]))) {
            versions[os][0] = 0;
        }
        free(buf);
    }
    return versions[os][0] ? versions[os] : NULL;
}

/* Acorn's SCSI expansion card's ROM: a file of 32 or 64 KB with an
 * expansion card header for Acorn's product 2 (SCSI): byte 0 the extended
 * ECId (0), bytes 3-4 the product, 5-6 the manufacturer (0); a full CDFS &
 * SCSI ROM (AKA32/AKA35, with both CDFS and Acorn SCSIFS) before the
 * AKA31 ("SCSI expansion card", SCSIFS only), and any other product 2
 * image last
 */
static bool has(const uint8_t *buf, uint32_t n, const char *text)
{
    size_t len = strlen(text);
    for (uint32_t i = 0; i + len <= n; i++) {
        if (buf[i] == (uint8_t)text[0] && memcmp(buf + i, text, len) == 0) {
            return true;
        }
    }
    return false;
}

bool rom_store_scsi_card(uint8_t *buf, uint32_t *size, const char **name)
{
    static char s_card[48];
    DIR *dir = opendir(emu_rom_dir());
    if (dir == NULL) {
        return false;
    }
    char best[1500] = "";
    int best_rank = -1;
    uint32_t best_size = 0;
    struct dirent *e;
    while ((e = readdir(dir)) != NULL) {
        char p[1500];
        struct stat st;
        snprintf(p, sizeof(p), "%s/%s", emu_rom_dir(), e->d_name);
        if (e->d_name[0] == '.' || stat(p, &st) != 0 || (st.st_size != 32768 && st.st_size != 65536)) {
            continue;
        }
        FILE *f = fopen(p, "rb");
        if (f == NULL) {
            continue;
        }
        uint32_t n = (uint32_t)st.st_size;
        bool ok = fread(buf, 1, n, f) == n && buf[0] == 0x00 && buf[3] == 0x02 && buf[4] == 0x00 && buf[5] == 0x00 &&
                  buf[6] == 0x00 && (n < 4096 || memcmp(buf, buf + 2048, 2048) != 0);
        fclose(f);
        if (!ok) {
            continue;
        }
        int rank = has(buf, n, "CDFS & SCSI Expansion Card") && has(buf, n, "Acorn SCSIFS") ? 3 :
                   has(buf, n, "SCSI expansion card") ? 2 : 1;
        if (rank > best_rank) {
            best_rank = rank;
            best_size = n;
            snprintf(best, sizeof(best), "%s", p);
            snprintf(s_card, sizeof(s_card), "%s", rank == 3 ? "AKA32/AKA35 CDFS & SCSI expansion card" :
                     rank == 2 ? "AKA31 SCSI expansion card" : "Acorn SCSI expansion card");
        }
    }
    closedir(dir);
    if (best_rank < 0) {
        return false;
    }
    FILE *f = fopen(best, "rb");
    bool ok = f != NULL && fread(buf, 1, best_size, f) == best_size;
    if (f != NULL) {
        fclose(f);
    }
    if (ok) {
        EMU_LOGI(TAG, "SCSI card ROM from %s", best);
        *size = best_size;
        *name = s_card;
    }
    return ok;
}

bool rom_store_eth_card(uint8_t *buf, uint32_t *size, const char **name)
{
    static char s_eth[48];
    DIR *dir = opendir(emu_rom_dir());
    if (dir == NULL) {
        return false;
    }
    struct dirent *e;
    while ((e = readdir(dir)) != NULL) {
        char p[1500];
        struct stat st;
        snprintf(p, sizeof(p), "%s/%s", emu_rom_dir(), e->d_name);
        if (e->d_name[0] == '.' || stat(p, &st) != 0 || st.st_size < 4096 || st.st_size > 65536 ||
            (st.st_size & (st.st_size - 1)) != 0) {
            continue;
        }
        FILE *f = fopen(p, "rb");
        if (f == NULL) {
            continue;
        }
        uint32_t n = (uint32_t)st.st_size;
        bool ok = fread(buf, 1, n, f) == n && buf[0] == 0x00 && buf[5] == 0x46 && buf[6] == 0x00;
        uint16_t prod = ok ? (uint16_t)(buf[3] | ((uint16_t)buf[4] << 8)) : 0;
        ok = ok && (prod == 0x00D4 || prod == 0x00EC || prod == 0x011C);
        fclose(f);
        if (ok) {
            closedir(dir);
            snprintf(s_eth, sizeof(s_eth), "i-cubed EtherLan %s",
                     prod == 0x00D4 ? "500" : prod == 0x00EC ? "600" : "500/600");
            EMU_LOGI(TAG, "Ethernet podule ROM from %s", p);
            *size = n;
            *name = s_eth;
            return true;
        }
    }
    closedir(dir);
    return false;
}

const char *rom_store_source(void)
{
    return "the data folder";
}

bool rom_store_load_riscpc(int pref, uint8_t *buf, uint32_t *size, const char **name)
{
    static const struct { const char *file; uint32_t bytes; const char *label; } candidates[] = {
        { "riscos350.rom", 2 * 1024 * 1024, "RISC OS 3.50 (RiscPC 600)" },
        { "riscos360.rom", 4 * 1024 * 1024, "RISC OS 3.60 (RiscPC 700)" },
        { "riscos371.rom", 4 * 1024 * 1024, "RISC OS 3.71 (RiscPC 700)" },
        { "riscos370.rom", 4 * 1024 * 1024, "RISC OS 3.70 (RiscPC 700)" },
    };
    static const int orders[3][4] = {
        { 0, 1, 2, 3 }, /* RISC OS 3.50 */
        { 1, 2, 3, 0 }, /* RISC OS 3.60 */
        { 2, 3, 1, 0 }, /* RISC OS 3.71 */
    };
    const int *ord = orders[(unsigned)pref < 3 ? pref : 0];
    for (int k = 0; k < 4; k++) {
        int i = ord[k];
        char path[1500];
        snprintf(path, sizeof(path), "%s/%s", emu_rom_dir(), candidates[i].file);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        bool ok = fread(buf, 1, candidates[i].bytes, f) == candidates[i].bytes;
        fclose(f);
        if (ok) {
            EMU_LOGI(TAG, "RiscPC ROM from %s", path);
            *size = candidates[i].bytes;
            snprintf(s_name, sizeof(s_name), "%s", candidates[i].label);
            *name = s_name;
            return true;
        }
    }
    return false;
}
