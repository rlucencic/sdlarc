/*
 * Acorn Archimedes emulator with SDL 3.
 *
 * The Pi's side (window, sound, keyboard, setup screen, web page, console,
 * settings, the data folder) is the shared runtime in ../sdlemu, the
 * machine esp32arc's; this file plugs the Archimedes into it, as
 * esp32arc's main/main.c does on the boards (and mostly is that file):
 * memory, ROM, settings, CMOS RAM, keyboard map, mouse and touch,
 * floppy discs, status.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "emu/thread.h"
#include <unistd.h>
#include "emu/log.h"
#include "emu/console.h"
#include "emu/emu.h"
#include "arc.h"
#include "arm2.h"
#include "riscpc.h"
#include "usernet.h"
#include "rom_store.h"
#include "settings.h"

static const char *TAG = "main";

static arc_config_t s_cfg;
static riscpc_t s_rpc;
static bool s_is_rpc;
static uint8_t *s_rpc_vram;
static uint8_t *s_rpc_rom;
static uint8_t *s_rom_copy;
static const char *s_rom_name;
static uint8_t s_scsi_rom[65536];       /* the A540's SCSI card's ROM */
static const char *s_scsi_name;
static uint8_t s_eth_rom[65536];        /* optional EtherH podule ROM in slot 1 */
static const char *s_eth_name;
static usernet_t *s_net;
static usernet_config_t s_net_cfg;
static const uint8_t s_net_mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
static uint8_t s_cmos[ARC_CMOS_SIZE];
static int s_cmos_model = -1, s_cmos_os = -1;   /* whose CMOS RAM s_cmos holds */
static volatile bool s_cmos_dirty;

/* ---- Memory ----
 *
 * The biggest RAM (16 MB, the A540's: the smaller sizes use the start of
 * it), the ROM copy, both on ARM2 pages, and the ARM2's page table.
 */
#define RAM_MAX         (16 * 1024 * 1024)

static void *aligned(size_t size)
{
    return SDL_aligned_alloc(ARM2_PAGE_SIZE, size);     /* (never freed) */
}

static void reserve_memory(void)
{
    settings_load();
    s_cfg.ram = aligned(RAM_MAX);
    s_rom_copy = aligned(ROM_MAX_SIZE);
    s_rpc_vram = aligned(RISCPC_VRAM_SIZE);
    s_rpc_rom = aligned(4 * 1024 * 1024);
    s_cfg.page_table = malloc(ARM2_PAGES * sizeof(uintptr_t));
    EMU_LOGI(TAG, "RAM %s, ROM %s", s_cfg.ram ? "ok" : "MISSING", s_rom_copy ? "ok" : "MISSING");
}

/* ---- CMOS RAM: each model and OS keeps its own, saved from the stats thread ---- */

static void cmos_changed(void)
{
    s_cmos_dirty = true;
}

static void save_cmos(void)
{
    if (s_cmos_dirty && s_cmos_os >= 0) {
        s_cmos_dirty = false;
        uint8_t copy[ARC_CMOS_SIZE];
        memcpy(copy, s_cmos, sizeof(copy));
        settings_save_cmos(s_cmos_model, s_cmos_os, copy);
    }
}

static void load_cmos(void)
{
    if (s_cmos_os != settings.os || s_cmos_model != settings.model) {
        save_cmos();
        s_cmos_model = settings.model;
        s_cmos_os = settings.os;
        if (!settings_load_cmos(settings.model, settings.os, s_cmos)) {
            if (settings.model == ARC_MODEL_RISCPC) {
                riscpc_cmos_defaults(s_cmos);
            } else {
                arc_cmos_defaults(settings.model, settings.os, s_cmos);
            }
            s_cmos_dirty = true;
        }
    }
}

/* ---- The picture: each line's bytes copied out of RAM as the raster passes
 * it, in the emulation thread (the core's copy_by_line) ----
 *
 * The boards copy the whole frame from a core 0 task, woken at the display's
 * start, so as not to load the emulation's core. Here the emulation runs a
 * frame in a burst of a fraction of a millisecond, then waits for the next:
 * a thread woken at the display's start copied while the program went on
 * drawing, and caught what it draws as the beam goes half done; and a copy
 * of the whole frame at the display's start still showed Poizone's
 * scrolling message in pieces (it writes it during the frame). A frame's
 * 40-160 KB cost the emulation thread next to nothing.
 */

/* ---- Discs: changed floppy tracks and hard disc sectors go to their files ---- */

static void flush(void *arg)
{
    (void)arg;
    arc_floppy_flush();
    arc_hd_flush();
    arc_scsi_flush();
}

static void net_send(const uint8_t *frame, int len)
{
    if (s_net) {
        usernet_from_guest(s_net, frame, len);
    }
}

static void net_log(void *ctx, const char *text)
{
    (void)ctx;
    EMU_LOGW(TAG, "%s", text);
}

static void net_stop(void)
{
    usernet_free(s_net);
    s_net = NULL;
}

static void net_start(void)
{
    net_stop();
    usernet_config_t nc = { .loopback_only = true, .log = net_log };
    const char *spec = getenv("SDLARC_FORWARDS");
    for (const char *p = spec; p && *p && nc.nfwd < USERNET_FORWARDS;) {
        unsigned h, g;
        if (sscanf(p, "%u:%u", &h, &g) == 2 && h && h < 65536 && g && g < 65536) {
            nc.fwd[nc.nfwd].host_port = (uint16_t)h;
            nc.fwd[nc.nfwd++].guest_port = (uint16_t)g;
        } else {
            EMU_LOGW(TAG, "SDLARC_FORWARDS: %s: not <port>:<guest port>[,...]", p);
            break;
        }
        p = strchr(p, ',');
        p = p ? p + 1 : NULL;
    }
    s_net_cfg = nc;
    s_net = usernet_new(&nc);
    if (!s_net) {
        EMU_LOGW(TAG, "no network: usernet couldn't start");
    }
}

static void net_poll(void)
{
    if (!s_net) {
        return;
    }
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    usernet_poll(s_net, (uint32_t)((uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u));
    const uint8_t *f;
    int n;
    while ((n = usernet_peek(s_net, &f)) > 0 && arc_net_receive(f, n)) {
        usernet_pop(s_net);
    }
}

static void shutdown(void)
{
    net_stop();
    save_cmos();
    arc_floppy_flush();
    arc_hd_flush();
    arc_scsi_flush();
}

static void every_second(void)
{
    save_cmos();
    static int dirty_for;
    if (arc_floppy_dirty() || arc_hd_dirty() || arc_scsi_dirty()) {
        if (++dirty_for >= 2) {
            emu_paused(flush, NULL);
            dirty_for = 0;
        }
    } else {
        dirty_for = 0;
    }
}

/* ---- Starting ---- */

static const char *const os_names[] = { "Arthur", "RISC OS 2", "RISC OS 3", "" };

static bool os_takes_memcs(int os);

static bool start(void)
{
    uint32_t rom_size;
    if (s_rom_copy == NULL || s_cfg.ram == NULL || s_cfg.page_table == NULL) {
        emu_set_message("Not enough memory for the Archimedes.");
        return false;
    }
    if (settings.model == ARC_MODEL_RISCPC) {
        if (!s_rpc_rom || !s_rpc_vram || !rom_store_load_riscpc(settings.os, s_rpc_rom, &rom_size, &s_rom_name)) {
            static char text[1400];
            snprintf(text, sizeof(text), "No RiscPC ROM: copy riscos350.rom, riscos360.rom or riscos371.rom into %s.", emu_rom_dir());
            emu_set_message(text);
            return false;
        }
        load_cmos();
        net_stop();
        riscpc_config_t rcfg = {
            .cpu_id = rom_size > 2u * 1024 * 1024 ? ARM32_ID_ARM710 : ARM32_ID_ARM610,
            .ram = s_cfg.ram,
            .ram_size = 16u * 1024 * 1024,
            .vram = s_rpc_vram,
            .vram_size = RISCPC_VRAM_SIZE,
            .rom = s_rpc_rom,
            .rom_size = rom_size,
            .cmos = s_cmos,
            .cmos_changed = cmos_changed,
        };
        riscpc_init(&s_rpc, &rcfg);
        s_is_rpc = true;
        EMU_LOGI(TAG, "%s, 16 MB DRAM + 2 MB VRAM", s_rom_name);
        return true;
    }
    s_is_rpc = false;
    if (!rom_store_load(settings.os, s_rom_copy, &rom_size, &s_rom_name)) {
        static char text[1400];
        static const char *const files[] = { "arthur120.rom", "riscos200.rom", "riscos311.rom" };
        snprintf(text, sizeof(text), "No %s ROM: copy it into %s (as %s, or any name).", os_names[settings.os],
                 emu_rom_dir(), files[settings.os]);
        emu_set_message(text);
        return false;
    }
    load_cmos();
    s_cfg.model = settings.model;
    s_cfg.arm3 = settings.model == ARC_MODEL_A5000 || settings.model == ARC_MODEL_A540 ||
                 (settings.model == ARC_MODEL_A440 && settings.arm3);
    s_cfg.ram_size = settings.ram_kb * 1024u;
    if (s_cfg.ram_size > 4u * 1024 * 1024 && !os_takes_memcs(settings.os)) {
        s_cfg.ram_size = 4u * 1024 * 1024;  /* (settings from before the ROM went) */
        EMU_LOGW(TAG, "%s takes 4 MB at most", os_names[settings.os]);
    }
    s_cfg.rom = s_rom_copy;
    s_cfg.rom_size = rom_size;
    s_cfg.cmos = s_cmos;
    s_cfg.cmos_changed = cmos_changed;
    s_cfg.picture_ready = NULL;
    s_cfg.copy_by_line = true;      /* see The picture */
    /* the A540's SCSI card, when its ROM is in the data folder */
    uint32_t scsi_size = 0;
    s_scsi_name = NULL;
    s_cfg.scsi_rom = NULL;
    s_cfg.scsi_rom_size = 0;
    if (settings.model == ARC_MODEL_A540 && rom_store_scsi_card(s_scsi_rom, &scsi_size, &s_scsi_name)) {
        s_cfg.scsi_rom = s_scsi_rom;
        s_cfg.scsi_rom_size = scsi_size;
    }
    /* Ethernet podule (i-cubed EtherLan 500 / EtherH) in podule slot 1 */
    uint32_t eth_size = 0;
    s_eth_name = NULL;
    s_cfg.eth_rom = NULL;
    s_cfg.eth_rom_size = 0;
    s_cfg.net_send = NULL;
    if (settings.net) {
        net_start();
        if (s_net) {
            s_cfg.net_send = net_send;
            memcpy(s_cfg.net_mac, s_net_mac, 6);
            if (rom_store_eth_card(s_eth_rom, &eth_size, &s_eth_name)) {
                s_cfg.eth_rom = s_eth_rom;
                s_cfg.eth_rom_size = eth_size;
            }
        }
    } else {
        net_stop();
    }
    /* the year for RISC OS's own two bytes, once the clock was set */
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    s_cfg.cmos_year = tm.tm_year + 1900 >= 2024 ? (uint16_t)(tm.tm_year + 1900) : 0;
    if (!arc_init(&s_cfg)) {
        emu_set_message("The Archimedes could not be set up: see the log.");
        return false;
    }
    EMU_LOGI(TAG, "%s%s, %s, %u KB", settings.model == ARC_MODEL_A5000 ? "A5000" :
             settings.model == ARC_MODEL_A3020 ? "A3020" : settings.model == ARC_MODEL_A3010 ? "A3010" :
             settings.model == ARC_MODEL_A540 ? "A540" : "A440",
             settings.model == ARC_MODEL_A440 && s_cfg.arm3 ? " with an ARM3" : "", s_rom_name,
             (unsigned)settings.ram_kb);
    if (s_scsi_name) {
        EMU_LOGI(TAG, "podule 0: %s", s_scsi_name);
    }
    if (arc_net_fitted()) {
        EMU_LOGI(TAG, "podule 1: %s (usernet, MAC %02x:%02x:%02x:%02x:%02x:%02x)",
                 s_eth_name ? s_eth_name : "EtherLan 500 (built-in header)",
                 s_net_mac[0], s_net_mac[1], s_net_mac[2], s_net_mac[3], s_net_mac[4], s_net_mac[5]);
    }
    return true;
}

static void screen_mode(emu_screen_t *mode)
{
    if (s_is_rpc) {
        riscpc_screen_mode(&s_rpc, &mode->width, &mode->height, NULL);
        mode->hz = ARC_FRAME_HZ;
        return;
    }
    arc_screen_size(&mode->width, &mode->height);
    mode->hz = ARC_FRAME_HZ;
}

static uint32_t screen_signature(void)
{
    return s_is_rpc ? riscpc_screen_signature(&s_rpc) : arc_screen_signature();
}

static void render_line(int y, uint16_t *dst)
{
    if (s_is_rpc) {
        riscpc_render_line_rgb565(&s_rpc, y, dst);
    } else {
        arc_render_line_rgb565(y, dst);
    }
}

static void on_reset(void)
{
    if (s_is_rpc) {
        riscpc_reset(&s_rpc);
    } else {
        arc_reset();
    }
}

/* ---- Keyboard, mouse, touch ---- */

/* HID keyboard usages 0x00-0x67 to Archimedes key numbers (row << 4 |
 * column, UK positions); K() marks an entry (key 0 is Escape)
 */
#define K(code)     ((code) | 0x80)
static const uint8_t usage_to_arc[0x68] = {
    [0x04] = K(0x3C), [0x05] = K(0x52), [0x06] = K(0x50), [0x07] = K(0x3E),     /* a b c d */
    [0x08] = K(0x29), [0x09] = K(0x3F), [0x0A] = K(0x40), [0x0B] = K(0x41),     /* e f g h */
    [0x0C] = K(0x2E), [0x0D] = K(0x42), [0x0E] = K(0x43), [0x0F] = K(0x44),     /* i j k l */
    [0x10] = K(0x54), [0x11] = K(0x53), [0x12] = K(0x2F), [0x13] = K(0x30),     /* m n o p */
    [0x14] = K(0x27), [0x15] = K(0x2A), [0x16] = K(0x3D), [0x17] = K(0x2B),     /* q r s t */
    [0x18] = K(0x2D), [0x19] = K(0x51), [0x1A] = K(0x28), [0x1B] = K(0x4F),     /* u v w x */
    [0x1C] = K(0x2C), [0x1D] = K(0x4E),                                         /* y z */
    [0x1E] = K(0x11), [0x1F] = K(0x12), [0x20] = K(0x13), [0x21] = K(0x14),     /* 1 2 3 4 */
    [0x22] = K(0x15), [0x23] = K(0x16), [0x24] = K(0x17), [0x25] = K(0x18),     /* 5 6 7 8 */
    [0x26] = K(0x19), [0x27] = K(0x1A),                                         /* 9 0 */
    [0x28] = K(0x47),      /* Return */
    [0x29] = K(0x00),      /* Escape */
    [0x2A] = K(0x1E),      /* Backspace */
    [0x2B] = K(0x26),      /* Tab */
    [0x2C] = K(0x5F),      /* Space */
    [0x2D] = K(0x1B),      /* - */
    [0x2E] = K(0x1C),      /* = */
    [0x2F] = K(0x31),      /* [ */
    [0x30] = K(0x32),      /* ] */
    [0x31] = K(0x33),      /* \ */
    [0x32] = K(0x33),      /* non-US # */
    [0x33] = K(0x45),      /* ; */
    [0x34] = K(0x46),      /* ' */
    [0x35] = K(0x10),      /* ` */
    [0x36] = K(0x55),      /* , */
    [0x37] = K(0x56),      /* . */
    [0x38] = K(0x57),      /* / */
    [0x39] = K(0x5D),      /* Caps Lock */
    [0x3A] = K(0x01), [0x3B] = K(0x02), [0x3C] = K(0x03), [0x3D] = K(0x04),     /* F1-F4 */
    [0x3E] = K(0x05), [0x3F] = K(0x06), [0x40] = K(0x07), [0x41] = K(0x08),     /* F5-F8 */
    [0x42] = K(0x09), [0x43] = K(0x0A), [0x44] = K(0x0B), [0x45] = K(0x0C),     /* F9-F12 */
    [0x46] = K(0x0D),      /* Print */
    [0x47] = K(0x0E),      /* Scroll Lock */
    [0x48] = K(0x0F),      /* Pause -> Break */
    [0x49] = K(0x1F),      /* Insert */
    [0x4A] = K(0x20),      /* Home */
    [0x4B] = K(0x21),      /* Page Up */
    [0x4C] = K(0x34),      /* Delete */
    [0x4D] = K(0x35),      /* End -> Copy */
    [0x4E] = K(0x36),      /* Page Down */
    [0x4F] = K(0x64),      /* Right */
    [0x50] = K(0x62),      /* Left */
    [0x51] = K(0x63),      /* Down */
    [0x52] = K(0x59),      /* Up */
    [0x53] = K(0x22),      /* Num Lock */
    [0x54] = K(0x23),      /* keypad / */
    [0x55] = K(0x24),      /* keypad * */
    [0x56] = K(0x3A),      /* keypad - */
    [0x57] = K(0x4B),      /* keypad + */
    [0x58] = K(0x67),      /* keypad Enter */
    [0x59] = K(0x5A), [0x5A] = K(0x5B), [0x5B] = K(0x5C),                       /* keypad 1 2 3 */
    [0x5C] = K(0x48), [0x5D] = K(0x49), [0x5E] = K(0x4A),                       /* keypad 4 5 6 */
    [0x5F] = K(0x37), [0x60] = K(0x38), [0x61] = K(0x39),                       /* keypad 7 8 9 */
    [0x62] = K(0x65),      /* keypad 0 */
    [0x63] = K(0x66),      /* keypad . */
    [0x64] = K(0x10),      /* ISO ` ~ (left of Z) -> Archimedes ` ~ */
    [0x67] = K(0x25),      /* keypad = -> keypad # */
};

/* Modifier usages $E0-$E7: LCtrl LShift LAlt LGUI RCtrl RShift RAlt RGUI
 * (the Archimedes has no GUI keys: they're Alt)
 */
static const uint8_t modifier_to_arc[8] = { 0x3B, 0x4C, 0x5E, 0x5E, 0x61, 0x58, 0x60, 0x60 };

static uint8_t s_modifiers;

/* Gamepads (the runtime's): the A3010's joysticks, pad 0 (and 2) joystick
 * 0, pad 1 (and 3) joystick 1, either fire button its one. The other
 * models have no joystick port: there the pads give the keys the runtime
 * gives a machine without joysticks (the cursor keys, A and X Space, B and
 * Y Return), down while the keyboard or a pad holds them. Start and Back
 * are Return and Escape on all of them (the runtime's, gamepad_keys)
 */
static const uint8_t pad_usage[6] = { 0x52, 0x51, 0x50, 0x4F, 0x2C, 0x28 };    /* EMU_PAD_* bits 0-5 */
static const uint8_t pad_start_back[8] = { 0, 0, 0, 0, 0, 0, 0x28, 0x29 };
static uint8_t s_pad_buttons[EMU_PADS];     /* each pad's EMU_PAD_* */
static uint8_t s_pad_kbd;                   /* bit b: the keyboard holds pad_usage[b] */
static uint8_t s_pad_down;                  /* bit b: pad_usage[b]'s key down in the machine */

static void pad_keys(void)
{
    uint8_t held = s_pad_kbd;
    for (int i = 0; i < EMU_PADS && settings.model != ARC_MODEL_A3010; i++) {
        held |= s_pad_buttons[i] & 0x3F;
    }
    uint8_t changed = held ^ s_pad_down;
    s_pad_down = held;
    for (int b = 0; b < 6; b++) {
        if (changed >> b & 1) {
            arc_key(usage_to_arc[pad_usage[b]] & 0x7F, held >> b & 1);
        }
    }
}

/* The A3010's joystick 0 or 1 from its pads (arc_joystick()'s bits) */
static uint8_t pad_joystick(int port)
{
    uint8_t bits = 0;
    for (int i = port; i < EMU_PADS && settings.model == ARC_MODEL_A3010; i += 2) {
        bits |= (s_pad_buttons[i] & 0x0F) | (s_pad_buttons[i] & (EMU_PAD_FIRE | EMU_PAD_FIRE2) ? 0x10 : 0);
    }
    return bits;
}

static void gamepad(int pad, const emu_pad_t *p)
{
    s_pad_buttons[pad] = p->buttons;
    arc_joystick(0, pad_joystick(0));
    arc_joystick(1, pad_joystick(1));
    pad_keys();
}

static const uint8_t usage_to_ps2[0x68] = {
    [0x04] = 0x1C, [0x05] = 0x32, [0x06] = 0x21, [0x07] = 0x23, /* a b c d */
    [0x08] = 0x24, [0x09] = 0x2B, [0x0A] = 0x34, [0x0B] = 0x33, /* e f g h */
    [0x0C] = 0x43, [0x0D] = 0x3B, [0x0E] = 0x42, [0x0F] = 0x4B, /* i j k l */
    [0x10] = 0x3A, [0x11] = 0x31, [0x12] = 0x44, [0x13] = 0x4D, /* m n o p */
    [0x14] = 0x15, [0x15] = 0x2D, [0x16] = 0x1B, [0x17] = 0x2C, /* q r s t */
    [0x18] = 0x3C, [0x19] = 0x2A, [0x1A] = 0x1D, [0x1B] = 0x22, /* u v w x */
    [0x1C] = 0x35, [0x1D] = 0x1A,                               /* y z */
    [0x1E] = 0x16, [0x1F] = 0x1E, [0x20] = 0x26, [0x21] = 0x25, /* 1 2 3 4 */
    [0x22] = 0x2E, [0x23] = 0x36, [0x24] = 0x3D, [0x25] = 0x3E, /* 5 6 7 8 */
    [0x26] = 0x46, [0x27] = 0x45,                               /* 9 0 */
    [0x28] = 0x5A, [0x29] = 0x76, [0x2A] = 0x66, [0x2B] = 0x0D, /* Ret Esc BS Tab */
    [0x2C] = 0x29, [0x2D] = 0x4E, [0x2E] = 0x55, [0x2F] = 0x54, /* Spc - = [ */
    [0x30] = 0x5B, [0x31] = 0x5D, [0x33] = 0x4C, [0x34] = 0x52, /* ] \ ; ' */
    [0x35] = 0x0E, [0x36] = 0x41, [0x37] = 0x49, [0x38] = 0x4A, /* ` , . / */
    [0x39] = 0x58,                                              /* Caps */
    [0x3A] = 0x05, [0x3B] = 0x06, [0x3C] = 0x04, [0x3D] = 0x0C, /* F1-F4 */
    [0x3E] = 0x03, [0x3F] = 0x0B, [0x40] = 0x83, [0x41] = 0x0A, /* F5-F8 */
    [0x42] = 0x01, [0x43] = 0x09, [0x44] = 0x78, [0x45] = 0x07, /* F9-F12 */
};

static void hid_key(uint8_t usage, bool pressed)
{
    if (s_is_rpc) {
        if (usage == 0xE0) { riscpc_ps2_key(&s_rpc, 0x14, false, pressed); return; }
        if (usage == 0xE1) { riscpc_ps2_key(&s_rpc, 0x12, false, pressed); return; }
        if (usage == 0xE2) { riscpc_ps2_key(&s_rpc, 0x11, false, pressed); return; }
        if (usage == 0xE4) { riscpc_ps2_key(&s_rpc, 0x14, true,  pressed); return; }
        if (usage == 0xE5) { riscpc_ps2_key(&s_rpc, 0x59, false, pressed); return; }
        if (usage == 0xE6) { riscpc_ps2_key(&s_rpc, 0x11, true,  pressed); return; }
        if (usage == 0x4F) { riscpc_ps2_key(&s_rpc, 0x74, true,  pressed); return; }
        if (usage == 0x50) { riscpc_ps2_key(&s_rpc, 0x6B, true,  pressed); return; }
        if (usage == 0x51) { riscpc_ps2_key(&s_rpc, 0x72, true,  pressed); return; }
        if (usage == 0x52) { riscpc_ps2_key(&s_rpc, 0x75, true,  pressed); return; }
        if (usage == 0x4C) { riscpc_ps2_key(&s_rpc, 0x71, true,  pressed); return; }
        if (usage < sizeof(usage_to_ps2) && usage_to_ps2[usage]) {
            riscpc_ps2_key(&s_rpc, usage_to_ps2[usage], false, pressed);
        }
        return;
    }
    for (int b = 0; b < 6; b++) {
        if (usage == pad_usage[b]) {
            s_pad_kbd = pressed ? s_pad_kbd | (uint8_t)(1u << b) : s_pad_kbd & (uint8_t)~(1u << b);
            pad_keys();
            return;
        }
    }
    if (usage >= 0xE0 && usage <= 0xE7) {
        int bit = usage - 0xE0;
        uint8_t code = modifier_to_arc[bit];
        uint8_t mask = 0;
        for (int i = 0; i < 8; i++) {
            mask |= modifier_to_arc[i] == code ? 1u << i : 0;
        }
        bool was = (s_modifiers & mask) != 0;
        s_modifiers = pressed ? s_modifiers | (1u << bit) : s_modifiers & ~(1u << bit);
        bool now = (s_modifiers & mask) != 0;
        if (was != now) {
            arc_key(code, now);
        }
        return;
    }
    if (usage < sizeof(usage_to_arc) && usage_to_arc[usage]) {
        arc_key(usage_to_arc[usage] & 0x7F, pressed);
    }
}

/* HID buttons (bit 0 left, 1 right, 2 middle) to Select, Menu, Adjust:
 * Menu on the right button (two-button mice), or the middle one as on
 * Acorn's mouse
 */
static uint8_t arc_buttons(uint8_t hid)
{
    uint8_t b = hid & 1;
    if (settings.menu_middle) {
        b |= (hid & 4) ? 2 : 0;
        b |= (hid & 2) ? 4 : 0;
    } else {
        b |= hid & 6;
    }
    return b;
}

static void hid_mouse(int dx, int dy, uint8_t buttons)
{
    if (s_is_rpc) {
        riscpc_mouse(&s_rpc, dx, dy, arc_buttons(buttons));
        return;
    }
    arc_mouse(dx, dy);
    arc_mouse_buttons(arc_buttons(buttons));
}

/* The touch screen as a touchpad (the runtime's): its moves in the
 * picture's pixels to mouse counts the way RISC OS 3 moves the pointer out
 * of the box, 3 OS units a count (its 640 x 256 modes: 1.5 pixels across,
 * 0.75 down), a pixel 2 OS units or, in modes of up to 400 x 300, 4 on
 * that axis. A tap clicks Select, the long press holds Menu.
 */
static int touch_counts(int d, int *thirds, int size, int small)
{
    *thirds += d * (size <= small ? 4 : 2);
    int c = *thirds / 3;
    *thirds -= c * 3;
    return c;
}

static void touchpad(int dx, int dy, uint8_t buttons)
{
    static int tx, ty;
    int w, h;
    arc_screen_size(&w, &h);
    arc_mouse(touch_counts(dx, &tx, w, 400), touch_counts(dy, &ty, h, 300));
    arc_mouse_buttons(buttons & 3);     /* Select, Menu */
}

/* ---- Setup screen choices ---- */

enum { CHOICE_MODEL, CHOICE_OS, CHOICE_MEMORY, CHOICE_CPU, CHOICE_NET, CHOICE_MENU, CHOICES };

/* The Model row's buttons in the order the machines came out (1987, 1990,
 * 1991, 1992, 1992; settings.model keeps arc_model_t)
 */
static const char *const model_names[] = { "A440\nARM2, 8 MHz", "A540\nARM3, 26 MHz", "A5000\nARM3, 25 MHz",
                                           "A3010\nARM250, joysticks", "A3020 / A4000\nARM250, IDE",
                                           "RiscPC 600\nARM610, VIDC20", "" };
static const arc_model_t model_order[] = { ARC_MODEL_A440, ARC_MODEL_A540, ARC_MODEL_A5000, ARC_MODEL_A3010,
                                           ARC_MODEL_A3020, ARC_MODEL_RISCPC };
static const char *const cpu_names_a440[] = { "ARM2\n8 MHz", "ARM3\n25 MHz (an upgrade)", "" };
static const char *const cpu_names_a3020[] = { "ARM250\n12 MHz", "" };
static const char *const cpu_names_a5000[] = { "ARM3\n25 MHz, its cache", "" };
static const char *const cpu_names_a540[] = { "ARM3\n26 MHz, its cache", "" };
static const char *const cpu_names_rpc[] = { "ARM610\n30 MHz, MMU", "" };
static const char *const os_names_rpc[] = { "RISC OS 3.50\nARM610", "RISC OS 3.60\nARM710", "RISC OS 3.71\nARM710", "" };
static const char *const ram_names_rpc[] = { "16 MB\n+ 2 MB VRAM", "" };
static const uint16_t ram_sizes_rpc[] = { 16384 };

/* The System row: the OS on the first line, on the second the version the
 * data folder has (rom_store_version(): the newest there), or "no ROM"
 */
static const char *const *os_row(bool riscos3_only)
{
    static char labels[3][80];
    static const char *row[4], *row3[2];
    for (int os = 0; os < 3; os++) {
        const char *v = rom_store_version((arc_os_t)os);
        size_t skip = strlen(os_names[os]) - (os == ARC_OS_ARTHUR ? 0 : 1);    /* "RISC OS " of "RISC OS 2.01" */
        snprintf(labels[os], sizeof(labels[os]), "%s\n%s", os_names[os],
                 v && strlen(v) > skip ? v + skip + (v[skip] == ' ') : "no ROM");
        row[os] = labels[os];
    }
    row[3] = "";
    row3[0] = labels[ARC_OS_RISCOS3];
    row3[1] = "";
    return riscos3_only ? row3 : row;
}
static const uint16_t ram_sizes_a440[] = { 512, 1024, 2048, 4096, 8192 };
static const char *const ram_names_a440[] = { "512 KB", "1 MB", "2 MB", "4 MB", "8 MB", "" };
static const uint16_t ram_sizes_a5000[] = { 2048, 4096, 8192 };
static const char *const ram_names_a5000[] = { "2 MB", "4 MB", "8 MB", "" };
static const uint16_t ram_sizes_a540[] = { 4096, 8192, 16384 };
static const char *const ram_names_a540[] = { "4 MB", "8 MB", "16 MB", "" };
static const uint16_t ram_sizes_a3010[] = { 1024, 2048, 4096 };
static const char *const ram_names_a3010[] = { "1 MB", "2 MB", "4 MB", "" };
static const uint16_t ram_sizes_a3020[] = { 2048, 4096 };
static const char *const ram_names_a3020[] = { "2 MB", "4 MB", "" };
static const char *const menu_names[] = { "Right", "Middle", "" };
static const char *const net_names[] = { "Off", "EtherLan 500\nPodule 1 (usernet)", "" };

/* All but the A440 and A540: RISC OS 3 */
static bool a3020(void)
{
    return settings_riscos3_only(settings.model);
}

static int model_get(void)
{
    for (int i = 0; i < (int)(sizeof(model_order) / sizeof(model_order[0])); i++) {
        if (model_order[i] == settings.model) {
            return i;
        }
    }
    return 0;
}

/* All but the A440 and A540 run RISC OS 3; each its own memory sizes */
static void model_set(int i)
{
    if (i >= 0 && i < (int)(sizeof(model_order) / sizeof(model_order[0]))) {
        settings.model = model_order[i];
        if (a3020()) {
            settings.os = ARC_OS_RISCOS3;
        }
        if (settings.ram_kb < settings_min_kb(settings.model)) {
            settings.ram_kb = settings_min_kb(settings.model);
        }
        if (settings.ram_kb > settings_max_kb(settings.model)) {
            settings.ram_kb = settings_max_kb(settings.model);
        }
        settings_save();
    }
}

static int os_get(void)
{
    if (settings.model == ARC_MODEL_RISCPC) {
        return settings.os <= 2 ? settings.os : 0;
    }
    return a3020() ? 0 : settings.os;
}

/* Whether the OS the data folder has takes more than one MEMC (over 4 MB):
 * RISC OS 3, and RISC OS 2.01 (the A540's) and up; RISC OS 2.00's Wimp says
 * "Too many pages in this machine", Arthur uses 4 MB
 */
static bool os_takes_memcs(int os)
{
    if (os == ARC_OS_RISCOS3) {
        return true;
    }
    const char *v = os == ARC_OS_RISCOS2 ? rom_store_version(ARC_OS_RISCOS2) : NULL;
    return v != NULL && strncmp(v, "RISC OS 2.0", 11) == 0 && v[11] >= '1' && v[11] <= '9';
}

static void os_set(int i)
{
    if (settings.model == ARC_MODEL_RISCPC) {
        if (i >= 0 && i <= 2) {
            settings.os = i;
        }
    } else if (a3020()) {
        settings.os = ARC_OS_RISCOS3;
    } else if (i >= ARC_OS_ARTHUR && i <= ARC_OS_RISCOS3) {
        settings.os = i;
        if (!os_takes_memcs(i) && settings.ram_kb > 4096) {
            settings.ram_kb = 4096;
        }
    }
    settings_save();
}

static const uint16_t *ram_sizes(int *n)
{
    if (settings.model == ARC_MODEL_RISCPC) {
        *n = 1;
        return ram_sizes_rpc;
    }
    if (settings.model == ARC_MODEL_A540) {
        *n = 3;
        return ram_sizes_a540;
    }
    if (settings.model == ARC_MODEL_A5000) {
        *n = 3;
        return ram_sizes_a5000;
    }
    if (settings.model == ARC_MODEL_A3010) {
        *n = 3;
        return ram_sizes_a3010;
    }
    *n = a3020() ? 2 : 5;
    return a3020() ? ram_sizes_a3020 : ram_sizes_a440;
}

static int ram_get(void)
{
    int n;
    const uint16_t *sizes = ram_sizes(&n);
    for (int i = 0; i < n; i++) {
        if (sizes[i] == settings.ram_kb) {
            return i;
        }
    }
    return n - 1;
}

static void ram_set(int i)
{
    int n;
    const uint16_t *sizes = ram_sizes(&n);
    if (i >= 0 && i < n) {
        settings.ram_kb = sizes[i];
        if (settings.ram_kb > 4096 && !os_takes_memcs(settings.os)) {
            settings.os = ARC_OS_RISCOS3;
        }
        settings_save();
    }
}

/* The CPU: the A440's ARM2 or an ARM3; the others' their own */
static int cpu_get(void)
{
    return settings.model == ARC_MODEL_A440 ? settings.arm3 : 0;
}

static void cpu_set(int i)
{
    if (settings.model == ARC_MODEL_A440 && (i == 0 || i == 1)) {
        settings.arm3 = (uint8_t)i;
        settings_save();
    }
}

static int net_get(void)
{
    return settings.net;
}

static void net_set(int i)
{
    if (i == 0 || i == 1) {
        settings.net = (uint8_t)i;
        settings_save();
    }
}

static int menu_get(void)
{
    return settings.menu_middle;
}

static void menu_set(int i)
{
    if (i == 0 || i == 1) {
        settings.menu_middle = i;
        settings_save();
    }
}

static const emu_choice_t choices[CHOICES] = {
    { "Model", model_names, model_get, model_set, false },
    { "System", os_names, os_get, os_set, false },
    { "Memory", ram_names_a440, ram_get, ram_set, false },
    { "CPU", cpu_names_a440, cpu_get, cpu_set, false },
    { "Network", net_names, net_get, net_set, false },
    { "Menu button", menu_names, menu_get, menu_set, true },
};

/* The System, Memory and CPU rows follow the model */
static const char *const *choice_names(int i)
{
    if (i == CHOICE_CPU) {
        return settings.model == ARC_MODEL_RISCPC ? cpu_names_rpc : settings.model == ARC_MODEL_A5000 ? cpu_names_a5000 :
               settings.model == ARC_MODEL_A540 ? cpu_names_a540 : settings.model == ARC_MODEL_A440 ? cpu_names_a440 : cpu_names_a3020;
    }
    if (i == CHOICE_OS) {
        return settings.model == ARC_MODEL_RISCPC ? os_names_rpc : os_row(a3020());
    }
    if (i == CHOICE_MEMORY) {
        return settings.model == ARC_MODEL_RISCPC ? ram_names_rpc : settings.model == ARC_MODEL_A3010 ? ram_names_a3010 :
               settings.model == ARC_MODEL_A540 ? ram_names_a540 : settings.model == ARC_MODEL_A5000 ? ram_names_a5000 :
               a3020() ? ram_names_a3020 : ram_names_a440;
    }
    return NULL;
}

/* ---- Discs: two floppy drives, the A3020's and A5000's IDE disc, the
 * A540's SCSI disc (SCSI ID 0) and CD-ROM (SCSI ID 4, CDFS) ---- */

#define DRIVE_IDE       ARC_FLOPPIES
#define DRIVE_SCSI      (ARC_FLOPPIES + 1)
#define DRIVE_CD        (ARC_FLOPPIES + 2)
#define DRIVES          (ARC_FLOPPIES + 3)

static const char *const extensions[] = { ".adf", ".adl", ".img", ".apd", ".jfd", ".hfe", ".hdf", ".iso", NULL };
static const char *const drive_names[DRIVES] = { ":0", ":1", "IDE disc", "SCSI disc", "CD-ROM" };
static const disks_size_t sizes[] = {
    { 819200, "800 KB floppy (E)" },
    { 40 * 516096, "20 MB hard disc" },     /* cylinders of 16 heads x 63 sectors */
    { 81 * 516096, "40 MB hard disc" },
    { 162 * 516096, "80 MB hard disc" },
};

static bool has_ext(const char *name, const char *ext)
{
    size_t n = strlen(name), m = strlen(ext);
    return n > m && !strcasecmp(name + n - m, ext);
}

static bool disc_accepts(int drive, const char *name)
{
    if (drive == DRIVE_CD) {
        return has_ext(name, ".iso");
    }
    if (drive == DRIVE_IDE || drive == DRIVE_SCSI) {
        return has_ext(name, ".hdf");
    }
    return !has_ext(name, ".hdf") && !has_ext(name, ".iso");
}

static bool disc_takes_blank(int drive)
{
    return drive != DRIVE_CD;
}

static uint32_t disc_default_size(int drive)
{
    return drive == DRIVE_IDE || drive == DRIVE_SCSI ? 81 * 516096 : 819200;
}

static const char *disc_extension_for(uint32_t bytes)
{
    return bytes > 2 * 1024 * 1024 ? ".hdf" : ".adf";
}

static bool disc_insert(int drive, const char *path)
{
    return drive == DRIVE_IDE ? arc_hd_insert(path) : drive == DRIVE_SCSI ? arc_scsi_insert(path) :
           drive == DRIVE_CD ? arc_cd_insert(path) : arc_floppy_insert(drive, path);
}

static void disc_eject(int drive)
{
    if (drive == DRIVE_IDE) {
        arc_hd_eject();
    } else if (drive == DRIVE_SCSI) {
        arc_scsi_eject();
    } else if (drive == DRIVE_CD) {
        arc_cd_eject();
    } else {
        arc_floppy_eject(drive);
    }
}

static const char *disc_path(int drive)
{
    return drive == DRIVE_IDE ? arc_hd_path() : drive == DRIVE_SCSI ? arc_scsi_path() :
           drive == DRIVE_CD ? arc_cd_path() : arc_floppy_path(drive);
}

static bool disc_write_protected(int drive)
{
    return drive == DRIVE_CD ? true : drive == DRIVE_IDE || drive == DRIVE_SCSI ? false :
           arc_floppy_write_protected(drive);
}

static bool disc_create(const char *path, uint32_t bytes)
{
    return bytes > 2 * 1024 * 1024
               ? arc_hd_create_named(path, bytes, settings.model == ARC_MODEL_A540 ? "SCSIDisc4" : NULL)
               : arc_floppy_create(path, bytes);
}

static const disks_config_t disks = {
    .folder = "arc",
    .extensions = extensions,
    .description = "Disc images (.ADF, .ADL, .IMG; .HDF a hard disc: IDE or SCSI; .ISO a CD-ROM)",
    .title = "Discs",
    .button = "Discs",
    .nvs_namespace = "arcfloppy",
    .drives = DRIVES,
    .drive_names = drive_names,
    .new_prefix = "BLANK",
    .new_extension = ".adf",
    .sizes = sizes,
    .size_count = sizeof(sizes) / sizeof(sizes[0]),
    .max_upload = 700ull * 1024 * 1024,
    .insert = disc_insert,
    .eject = disc_eject,
    .path = disc_path,
    .write_protected = disc_write_protected,
    .create = disc_create,
    .accepts = disc_accepts,
    .takes_blank = disc_takes_blank,
    .default_size = disc_default_size,
    .extension_for = disc_extension_for,
};

/* ---- Status ---- */

/* The RISC OS modes a display's size and colours are (0-31; 7, teletext,
 * and the 768 x 288 ones left out)
 */
static int riscos_mode(int w, int h, int colours)
{
    static const struct { uint16_t w, h, colours; } modes[32] = {
        { 640, 256, 2 }, { 320, 256, 4 }, { 160, 256, 16 }, { 640, 250, 2 }, { 320, 256, 2 },
        { 160, 256, 4 }, { 320, 250, 2 }, { 0, 0, 0 }, { 640, 256, 4 }, { 320, 256, 16 },
        { 160, 256, 256 }, { 640, 250, 4 }, { 640, 256, 16 }, { 320, 256, 256 }, { 640, 250, 16 },
        { 640, 256, 256 }, { 1056, 256, 16 }, { 1056, 250, 16 }, { 640, 512, 2 }, { 640, 512, 4 },
        { 640, 512, 16 }, { 640, 512, 256 }, { 0, 0, 0 }, { 1152, 896, 2 }, { 1056, 256, 256 },
        { 640, 480, 2 }, { 640, 480, 4 }, { 640, 480, 16 }, { 640, 480, 256 }, { 800, 600, 2 },
        { 800, 600, 4 }, { 800, 600, 16 },
    };
    for (int m = 0; m < 32; m++) {
        if (modes[m].w == w && modes[m].h == h && modes[m].colours == colours) {
            return m;
        }
    }
    return -1;
}

/* MHz with its fraction's digits, if any ("8", "25.175") */
static const char *mhz(char *buf, size_t len, uint32_t khz)
{
    if (khz % 1000) {
        int n = snprintf(buf, len, "%u.%03u", (unsigned)(khz / 1000), (unsigned)(khz % 1000));
        while (n > 0 && buf[n - 1] == '0') {
            buf[--n] = '\0';
        }
    } else {
        snprintf(buf, len, "%u", (unsigned)(khz / 1000));
    }
    return buf;
}

/* A register's set bits by name, joined with ", " ("none": no bit) */
static void bit_names(char *buf, size_t len, uint8_t v, const char *const names[8])
{
    size_t n = 0;
    buf[0] = '\0';
    for (int b = 0; b < 8 && n < len; b++) {
        if ((v & (1u << b)) && names[b]) {
            n += (size_t)snprintf(buf + n, len - n, "%s%s", n ? ", " : "", names[b]);
        }
    }
    if (n == 0) {
        snprintf(buf, len, "none");
    }
}

/* The machine card's rows: the state now (the core's plain copies) */
static void status_rows(emu_json_t *j)
{
    char text[400], a[24];
    arc_status_t s;
    arc_get_status(&s);
    arc_chips_t c;
    arc_get_chips(&c);
    /* (the 82C711 and the IOEB: all but the A440 and A540) */
    bool arm250 = s_cfg.model != ARC_MODEL_A440 && s_cfg.model != ARC_MODEL_A540;
    bool a5000 = s_cfg.model == ARC_MODEL_A5000;
    bool a3010 = s_cfg.model == ARC_MODEL_A3010;
    bool a540 = s_cfg.model == ARC_MODEL_A540;
    int memcs = s_cfg.ram_size > 4u * 1024 * 1024 ? (int)(s_cfg.ram_size >> 22) : 1;
    char ram[16];
    if (s_cfg.ram_size >= 1024 * 1024) {
        snprintf(ram, sizeof(ram), "%u MB", (unsigned)(s_cfg.ram_size >> 20));
    } else {
        snprintf(ram, sizeof(ram), "%u KB", (unsigned)(s_cfg.ram_size >> 10));
    }
    if (a540) {
        snprintf(text, sizeof(text), "Acorn Archimedes A540: ARM3, %s RAM, %s MEMC1a%s, VIDC1a, IOC, WD1772", ram,
                 memcs == 4 ? "four" : memcs == 2 ? "two" : "a", memcs > 1 ? "s" : "");
    } else {
        snprintf(text, sizeof(text),
                 a5000 ? "Acorn A5000: ARM3, %s RAM, MEMC1a, VIDC1a, IOC, the 82C710, the IOEB" :
                 a3010 ? "Acorn A3010: the ARM250 (ARM2, MEMC, VIDC and IOC in one), %s RAM, the 82C711, the IOEB "
                         "with two joystick ports" :
                 arm250 ? "Acorn A3020 / A4000: the ARM250 (ARM2, MEMC, VIDC and IOC in one), %s RAM, the 82C711, "
                          "the IOEB"
                        : s_cfg.arm3 ? "Acorn Archimedes A440 with an ARM3: %s RAM, MEMC1a, VIDC1a, IOC, WD1772"
                                     : "Acorn Archimedes A440: ARM2, %s RAM, MEMC1a, VIDC1a, IOC, WD1772", ram);
    }
    emu_json_row(j, "System", text);
    static const char *const cpu_modes[4] = { "USR", "FIQ", "IRQ", "SVC" };
    if (s_cfg.arm3) {
        arc_arm3_t a3;
        arc_get_arm3(&a3);
        snprintf(text, sizeof(text), "ARM3 at %d MHz, the memory at %d MHz: %.2f million instructions a second; "
                 "%s mode now; its cache %s <span class=\"dim\">(%.1f%% of its reads hit)</span>",
                 a540 ? 26 : 25, a5000 || a540 ? 12 : 8, s.insns * (double)ARC_FRAME_HZ / 1e6, cpu_modes[s.psr & 3],
                 a3.cache_on ? "on" : "off", a3.hit_percent);
    } else {
        snprintf(text, sizeof(text), "%s at %d MHz: %.2f million instructions a second; %s mode now",
                 arm250 ? "ARM250" : "ARM2", arm250 ? 12 : 8, s.insns * (double)ARC_FRAME_HZ / 1e6,
                 cpu_modes[s.psr & 3]);
    }
    emu_json_row(j, "CPU", text);

    snprintf(text, sizeof(text), "%s, %u %s from %s at &amp;3800000 (%d ns access)%s", s_rom_name ? s_rom_name : "-",
             (unsigned)(s_cfg.rom_size >= 1024 * 1024 ? s_cfg.rom_size >> 20 : s_cfg.rom_size >> 10),
             s_cfg.rom_size >= 1024 * 1024 ? "MB" : "KB", rom_store_source() ? rom_store_source() : "-", c.rom_ns,
             c.rom_at_0 ? "; also at &amp;0000000 (after the reset)" : "");
    emu_json_row(j, "ROM", text);

    /* Memory: MEMC's pages, its DMA */
    snprintf(text, sizeof(text), "%s: %d pages of %d KB, %d mapped; OS mode %s; DMA: video %s, sound %s",
             arm250 && !a5000 ? "MEMC" : memcs == 4 ? "Four MEMC1a" : memcs == 2 ? "Two MEMC1a" : "MEMC1a", c.pages,
             c.page_kb, c.mapped, c.os_mode ? "on" : "off",
             c.video_dma ? "on" : "off", c.sound_dma ? "on" : "off");
    emu_json_row(j, "Memory", text);
    if (settings.os != ARC_OS_ARTHUR && s_cfg.ram_size) {
        uint32_t free = arc_ram_free();
        snprintf(text, sizeof(text), "%u KB of %s <span class=\"dim\">(for applications: the Task Manager's Free "
                 "and Next)</span>", (unsigned)(free >> 10), ram);
        emu_json_row_bar(j, "Free RAM", text, 100 - (int)((uint64_t)free * 100 / s_cfg.ram_size));
    }

    /* Screen: the VIDC's display, its pixel rate (the clock / 3, 2, 1.5, 1) */
    static const uint8_t mul[4] = { 1, 1, 2, 1 }, div[4] = { 3, 2, 3, 1 };
    int colours = 1 << s.bpp, mode = riscos_mode(s.width, s.height, colours);
    int n = mode >= 0 ? snprintf(text, sizeof(text), "Like mode %d: ", mode) : 0;
    n += snprintf(text + n, sizeof(text) - n, "%d × %d, %d colours%s, %d.%02d Hz <span class=\"dim\">(video %d%% "
                  "of the bus)</span>; pixels at %s MHz; %u KB of screen memory at physical &amp;%07X%s",
                  s.width, s.height, colours, (c.control & 0x40) ? ", interlaced" : "", s.hz100 / 100, s.hz100 % 100,
                  s.dma_percent, mhz(a, sizeof(a), c.clock_khz * mul[c.control & 3] / div[c.control & 3]),
                  (unsigned)((c.vend + 16 - c.vstart) >> 10), (unsigned)(0x2000000 + c.vstart),
                  c.pointer ? "; the pointer on" : "");
    emu_json_row(j, "Screen", text);

    /* Palette: the 16 registers, then the border (bits B 11-8, G 7-4, R
     * 3-0); compact swatches: the reply has 4 KB (esp32emu's STATUS_SIZE)
     */
    static char swatches[720];
    size_t len = (size_t)snprintf(swatches, sizeof(swatches), "16 of 4096 colours: ");
    for (int i = 0; i <= 16 && len < sizeof(swatches); i++) {
        uint16_t v = i < 16 ? c.palette[i] : c.border;
        len += (size_t)snprintf(swatches + len, sizeof(swatches) - len,
                                "%s<b style=background:#%x%x%x>\u00a0\u00a0\u00a0</b>", i == 16 ? "; border " :
                                i ? " " : "", (unsigned)(v & 15), (unsigned)((v >> 4) & 15), (unsigned)((v >> 8) & 15));
    }
    emu_json_row(j, "Palette", swatches);

    /* Sound: MEMC's DMA, the VIDC's rate and stereo images */
    if (c.sound_dma) {
        n = snprintf(text, sizeof(text), "On: %u bytes a second (SFR %u)", (unsigned)(1000000 / c.sound_us),
                     (unsigned)(c.sound_us - 2));
        if (c.sendn >= c.sstart) {
            n += snprintf(text + n, sizeof(text) - n, ", buffers of %u bytes", (unsigned)(c.sendn + 16 - c.sstart));
        }
        n += snprintf(text + n, sizeof(text) - n, "; stereo images");
        for (int ch = 0; ch < 8 && n < (int)sizeof(text); ch++) {
            n += snprintf(text + n, sizeof(text) - n, " %u", c.stereo[ch]);
        }
        if (n < (int)sizeof(text)) {
            snprintf(text + n, sizeof(text) - n, " (1 left, 4 centre, 7 right)");
        }
    } else {
        snprintf(text, sizeof(text), "Off (MEMC's sound DMA)");
    }
    emu_json_row(j, "Sound", text);

    snprintf(text, sizeof(text), "By position (UK); Windows keys Alt, End Copy, Pause Break; Caps Lock %s, "
             "Num Lock %s; Menu: the mouse's %s button", (c.leds & 1) ? "on" : "off", (c.leds & 2) ? "on" : "off",
             settings.menu_middle ? "middle" : "right");
    emu_json_row(j, "Keyboard", text);

    /* Interrupts: the IOC's masks (A latched, B levels, FIQ), timer 0 */
    /* (the A3020's floppy index on IRQ A 2, its IDE on IRQ B 3) */
    const char *const irqa[8] = { "printer busy", "ring", arm250 ? "floppy index" : "printer ack", "flyback",
                                  "power-on", "timer 0", "timer 1", NULL };
    const char *const irqb[8] = { "podule FIQ", "sound", "serial", arm250 ? "IDE" : "hard disc", "disc changed",
                                  "podule", "keyboard out", "keyboard in" };
    static const char *const fiq[8] = { "floppy data", "floppy", "Econet", NULL, NULL, NULL, "podule", NULL };
    char na[96], nb[120], nf[48];
    bit_names(na, sizeof(na), c.irqa_mask, irqa);
    bit_names(nb, sizeof(nb), c.irqb_mask, irqb);
    bit_names(nf, sizeof(nf), c.fiq_mask, fiq);
    n = snprintf(text, sizeof(text), "IRQ A: %s; IRQ B: %s; FIQ: %s", na, nb, nf);
    if (c.timer_latch[0]) {
        uint32_t period = c.timer_latch[0] + 1u;
        snprintf(text + n, sizeof(text) - n, "; timer 0 at %u Hz", (unsigned)((2000000u + period / 2) / period));
    }
    emu_json_row(j, "Interrupts", text);

    if (a3010) {
        /* the joysticks as the IOEB has them */
        static const char *const dirs[5] = { "up", "down", "left", "right", "fire" };
        int n2 = 0;
        for (int port = 0; port < 2; port++) {
            uint8_t bits = pad_joystick(port);
            n2 += snprintf(text + n2, sizeof(text) - n2, "%s%d:", port ? "; " : "", port);
            for (int b = 0; b < 5; b++) {
                if (bits >> b & 1) {
                    n2 += snprintf(text + n2, sizeof(text) - n2, " %s", dirs[b]);
                }
            }
            n2 += snprintf(text + n2, sizeof(text) - n2, "%s", bits ? "" : " -");
        }
        snprintf(text + n2, sizeof(text) - n2, " <span class=\"dim\">(the IOEB's; gamepads 0 and 2, 1 and 3)</span>");
        emu_json_row(j, "Joysticks", text);
    }

    emu_json_row(j, "Discs", a3010 ? "The 82C711: two drives (ADFS D, E, F; L, DOS 720 KB and 1.44 MB); no hard "
                                     "disc (the 82C711's IDE isn't wired)" :
                             arm250 ? (a5000 ? "The 82C710: two drives (ADFS D, E, F; L, DOS 720 KB and 1.44 MB); "
                                               "IDE: the hard disc (.hdf)"
                                             : "The 82C711: two drives (ADFS D, E, F; L, DOS 720 KB and 1.44 MB); IDE: "
                                               "the hard disc (.hdf)")
                                    : a540 ? (arc_scsi_fitted() ? "The WD1772: two drives (ADFS D and E 800 KB, L 640 KB, "
                                                                  "DOS 720 KB); SCSI: Acorn's SCSI expansion card in "
                                                                  "podule 0, hard disc (.hdf) at ID 0, CD-ROM (.iso) at ID 4"
                                                                : "The WD1772: two drives (ADFS D and E 800 KB, L 640 KB, "
                                                                  "DOS 720 KB); no hard disc (no SCSI card ROM, aka35.rom "
                                                                  "or aka31.rom, in the data folder)")
                                           : "The WD1772: two drives (ADFS D and E 800 KB, L 640 KB, DOS 720 KB); no "
                                             "hard disc");

    if (arc_net_fitted() && s_net) {
        usernet_stats_t ns;
        uint32_t sent = 0, recvd = 0;
        usernet_stats(s_net, &ns);
        arc_net_counts(&sent, &recvd);
        snprintf(text, sizeof(text), "%s in podule 1 (usernet): guest %u.%u.%u.%u%s, gateway %u.%u.%u.2, DNS "
                 "%u.%u.%u.3; %u sent, %u received; %u TCP, %u UDP",
                 s_eth_name ? s_eth_name : "EtherLan 500",
                 (ns.guest_ip >> 24) & 255, (ns.guest_ip >> 16) & 255, (ns.guest_ip >> 8) & 255, ns.guest_ip & 255,
                 ns.guest_seen ? "" : " (waiting)",
                 (ns.net >> 24) & 255, (ns.net >> 16) & 255, (ns.net >> 8) & 255,
                 (ns.net >> 24) & 255, (ns.net >> 16) & 255, (ns.net >> 8) & 255,
                 (unsigned)sent, (unsigned)recvd, (unsigned)ns.tcp_open, (unsigned)ns.udp_open);
        emu_json_row(j, "Network", text);
    } else {
        emu_json_row(j, "Network", settings.net ? "On, but usernet couldn't start (see log)" : "Off");
    }
}

static void status(emu_json_t *j, int section)
{
    char text[160];
    if (section == EMU_STATUS_ROWS) {
        status_rows(j);
        return;
    }
    arc_floppy_status_t fs;
    arc_floppy_status(&fs);
    for (int d = 0; d < ARC_FLOPPIES; d++) {
        const char *name = disks_name(d);
        snprintf(text, sizeof(text), "track %u", (unsigned)fs.track[d]);
        uint64_t free_bytes = 0, size = 0;
        arc_disc_space(d, &free_bytes, &size);
        emu_json_drive_space(j, drive_names[d], name, arc_floppy_write_protected(d), fs.light == d, fs.reads[d],
                             fs.writes[d], name ? text : NULL, free_bytes, size);
    }
    {
        const char *name = disks_name(DRIVE_IDE);
        uint32_t reads, writes;
        bool active;
        arc_hd_status(&reads, &writes, &active);
        snprintf(text, sizeof(text), "%u MB%s", (unsigned)(arc_hd_size() >> 20),
                 s_cfg.model == ARC_MODEL_A3020 || s_cfg.model == ARC_MODEL_A5000
                     ? "" : " <span class=\"dim\">(the A3020's and A5000's)</span>");
        uint64_t free_bytes = 0, size = 0;
        arc_disc_space(DRIVE_IDE, &free_bytes, &size);
        emu_json_drive_space(j, drive_names[DRIVE_IDE], name, false, active, reads, writes, name ? text : NULL,
                             free_bytes, size);
    }
    {
        const char *name = disks_name(DRIVE_SCSI);
        uint32_t reads, writes;
        bool active;
        arc_scsi_status(&reads, &writes, &active);
        snprintf(text, sizeof(text), "%u MB%s", (unsigned)(arc_scsi_size() >> 20),
                 arc_scsi_fitted() ? "" : " <span class=\"dim\">(the A540's SCSI card)</span>");
        uint64_t free_bytes = 0, size = 0;
        arc_disc_space(DRIVE_SCSI, &free_bytes, &size);
        emu_json_drive_space(j, drive_names[DRIVE_SCSI], name, false, active, reads, writes, name ? text : NULL,
                             free_bytes, size);
    }
    {
        const char *name = disks_name(DRIVE_CD);
        uint32_t reads;
        bool active;
        arc_cd_status(&reads, &active);
        snprintf(text, sizeof(text), "%u MB%s", (unsigned)((arc_cd_size() + (1u << 19)) >> 20),
                 arc_scsi_fitted() ? "" : " <span class=\"dim\">(the A540's SCSI card)</span>");
        emu_json_drive_space(j, drive_names[DRIVE_CD], name, true, active, reads, 0, name ? text : NULL, 0, 0);
    }
}

/* ---- Opt-in frame-call timing (outside ARM2, including interrupts/preemption) ---- */

typedef struct {
    bool running;
    uint32_t id, requested, frames, cpu_hz, min_cycles, max_cycles, invalid_frames;
    uint64_t cycles, wall_us, insns;
} frame_cycles_t;

/* The boards count the CPU's clock cycles; the Pi nanoseconds, as a 1 GHz
 * clock's cycles
 */
static emu_mutex_t s_cycles_lock = EMU_MUTEX_INIT;
static frame_cycles_t s_cycles;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static void run_frame(void)
{
    emu_mutex_lock(&s_cycles_lock);
    bool measure = s_cycles.running;
    uint32_t id = s_cycles.id, hz = s_cycles.cpu_hz;
    emu_mutex_unlock(&s_cycles_lock);
    if (!measure) {
        if (s_is_rpc) {
            riscpc_run_frame(&s_rpc);
        } else {
            arc_run_frame();
            net_poll();
        }
        return;
    }
    uint64_t start = now_ns();
    arc_run_frame();
    net_poll();
    uint64_t elapsed = now_ns() - start;
    uint32_t cycles = (uint32_t)elapsed;
    uint64_t wall_us = elapsed / 1000;
    arc_status_t status;
    arc_get_status(&status);
    emu_mutex_lock(&s_cycles_lock);
    if (s_cycles.running && s_cycles.id == id) {
        s_cycles.frames++;
        s_cycles.cycles += cycles;
        s_cycles.wall_us += wall_us;
        s_cycles.insns += status.insns;
        if (cycles < s_cycles.min_cycles) s_cycles.min_cycles = cycles;
        if (cycles > s_cycles.max_cycles) s_cycles.max_cycles = cycles;
        /* Unsigned subtraction handles a counter rollover; a whole counter
         * period within one call cannot be recovered, so flag that frame. */
        if (wall_us >= (UINT64_C(1) << 32) * 1000000 / hz) s_cycles.invalid_frames++;
        if (s_cycles.frames == s_cycles.requested) s_cycles.running = false;
    }
    emu_mutex_unlock(&s_cycles_lock);
}

static void cycle_command(const char *arg)
{
    while (*arg == ' ') arg++;
    unsigned frames = 0;
    char extra;
    bool stop = strcmp(arg, "stop") == 0;
    if (*arg && !stop && (sscanf(arg, "%u %c", &frames, &extra) != 1 || frames < 1 || frames > 1000)) {
        emu_console_printf("EMUCYCLES {\"error\":\"use C [1..1000|stop]\"}\n");
        return;
    }
    uint32_t hz = 1000000000;      /* nanoseconds */
    emu_mutex_lock(&s_cycles_lock);
    bool busy = frames && s_cycles.running;
    if (stop) s_cycles.running = false;
    if (frames && !busy) {
        uint32_t id = s_cycles.id + 1;
        s_cycles = (frame_cycles_t){ .running = true, .id = id, .requested = frames,
                                    .cpu_hz = hz, .min_cycles = UINT32_MAX };
    }
    frame_cycles_t result = s_cycles;
    emu_mutex_unlock(&s_cycles_lock);
    if (busy) {
        emu_console_printf("EMUCYCLES {\"error\":\"busy\"}\n");
        return;
    }
    const char *state = !result.requested ? "idle" : result.running ? "running" :
                        result.frames == result.requested ? "done" : "stopped";
    /* Compact keys keep even maximum-width counters within console printf's
     * 256-byte line buffer (at most 247 bytes including the newline). */
    emu_console_printf("EMUCYCLES {\"state\":\"%s\",\"id\":%lu,\"requested\":%lu,\"frames\":%lu,"
                       "\"hz\":%lu,\"now_hz\":%lu,\"cycles\":%llu,\"us\":%llu,"
                       "\"insns\":%llu,\"min\":%lu,\"max\":%lu,\"invalid\":%lu}\n",
                       state, (unsigned long)result.id, (unsigned long)result.requested,
                       (unsigned long)result.frames, (unsigned long)result.cpu_hz, (unsigned long)hz,
                       (unsigned long long)result.cycles, (unsigned long long)result.wall_us,
                       (unsigned long long)result.insns,
                       (unsigned long)(result.frames ? result.min_cycles : 0),
                       (unsigned long)result.max_cycles, (unsigned long)result.invalid_frames);
}

/* ---- Console ---- */

static void console_info(char *buf, size_t len)
{
    if (s_is_rpc) {
        int w, h, bpp;
        riscpc_screen_mode(&s_rpc, &w, &h, &bpp);
        snprintf(buf, len, "frames %lu PC &%08lX CPSR &%08lX CP15 &%04lX screen %dx%d %d bpp",
                 (unsigned long)s_rpc.frames, (unsigned long)s_rpc.cpu.r[15],
                 (unsigned long)s_rpc.cpu.cpsr, (unsigned long)s_rpc.cpu.cp15_ctrl, w, h, bpp);
        return;
    }
    arc_status_t s;
    arc_get_status(&s);
    static const char *const modes[4] = { "USR", "FIQ", "IRQ", "SVC" };
    snprintf(buf, len, "frames %lu PC &%07lX %s insns %lu screen %dx%d %d bpp", (unsigned long)s.frames,
             (unsigned long)s.pc, modes[s.psr & 3], (unsigned long)s.insns, s.width, s.height, s.bpp);
}

/*   C [frames|stop]    capture 1..1000 frame calls, query, or stop (developer timing)
 *   k <hex>            tap Archimedes key <hex> (e.g. 47 Return)
 *   K <hex> <0|1>      key down (1) or up (0)
 *   m <dx> <dy> <btn>  move the mouse; buttons 1 Select, 2 Menu, 4 Adjust
 *   P <x> <y> <btn>    the pointer to screen position x, y with those buttons
 *   T <text>           type text (\n Return)
 *   R <os> <KB> [model]  restart with OS 0 Arthur 1.20, 1 RISC OS 2.00, 2 RISC
 *                      OS 3.11, that RAM (512, 1024, 2048, 4096), as model 0 the
 *                      A440, 1 the A3020 (RISC OS 3.11, 2048 or 4096), 2 the
 *                      A5000 (the same), 3 the A3010 (RISC OS 3.11, 1024 up),
 *                      4 the A540 (4096, 8192, 16384: above 4096 RISC OS 3, or
 *                      2.01 and up)
 */
static void rpc_type_text(const char *text)
{
    for (; *text; text++) {
        unsigned char c = (unsigned char)*text;
        uint8_t usage = 0;
        bool shift = false;
        if (c >= 'a' && c <= 'z') usage = (uint8_t)(0x04 + (c - 'a'));
        else if (c >= 'A' && c <= 'Z') { usage = (uint8_t)(0x04 + (c - 'A')); shift = true; }
        else if (c >= '1' && c <= '9') usage = (uint8_t)(0x1E + (c - '1'));
        else if (c == '0') usage = 0x27;
        else {
            switch (c) {
            case '\r': case '\n': usage = 0x28; break;
            case 0x1B: usage = 0x29; break;
            case '\b': usage = 0x2A; break;
            case '\t': usage = 0x2B; break;
            case ' ':  usage = 0x2C; break;
            case '-':  usage = 0x2D; break;
            case '=':  usage = 0x2E; break;
            case '[':  usage = 0x2F; break;
            case ']':  usage = 0x30; break;
            case '\\': usage = 0x31; break;
            case ';':  usage = 0x33; break;
            case '\'': usage = 0x34; break;
            case '`':  usage = 0x35; break;
            case ',':  usage = 0x36; break;
            case '.':  usage = 0x37; break;
            case '/':  usage = 0x38; break;
            case '!':  usage = 0x1E; shift = true; break;
            case '"':  usage = 0x1F; shift = true; break; /* UK layout */
            case '$':  usage = 0x21; shift = true; break;
            case '%':  usage = 0x22; shift = true; break;
            case '^':  usage = 0x23; shift = true; break;
            case '&':  usage = 0x24; shift = true; break;
            case '*':  usage = 0x25; shift = true; break;
            case '(':  usage = 0x26; shift = true; break;
            case ')':  usage = 0x27; shift = true; break;
            case '_':  usage = 0x2D; shift = true; break;
            case '+':  usage = 0x2E; shift = true; break;
            case ':':  usage = 0x33; shift = true; break;
            case '@':  usage = 0x34; shift = true; break; /* UK layout */
            case '#':  usage = 0x31; break; /* UK hash */
            case '~':  usage = 0x31; shift = true; break;
            case '<':  usage = 0x36; shift = true; break;
            case '>':  usage = 0x37; shift = true; break;
            case '?':  usage = 0x38; shift = true; break;
            default: break;
            }
        }
        if (!usage) continue;
        if (shift) { hid_key(0xE1, true); usleep(30000); }
        hid_key(usage, true);
        usleep(30000);
        hid_key(usage, false);
        usleep(30000);
        if (shift) { hid_key(0xE1, false); usleep(30000); }
    }
}

static bool console_command(const char *line)
{
    switch (line[0]) {
    case 'C':
        cycle_command(line + 1);
        return true;
    case 'k': {
        unsigned code = strtoul(line + 1, NULL, 16);
        if (s_is_rpc) {
            hid_key((uint8_t)code, true);
            usleep((80) * 1000);
            hid_key((uint8_t)code, false);
        } else {
            arc_key(code, true);
            usleep((80) * 1000);
            arc_key(code, false);
        }
        return true;
    }
    case 'K': {
        unsigned code = 0, down = 0;
        if (sscanf(line + 1, "%x %u", &code, &down) == 2) {
            if (s_is_rpc) hid_key((uint8_t)code, down != 0);
            else arc_key(code, down);
        }
        return true;
    }
    case 'm': {
        int dx = 0, dy = 0, buttons = 0;
        sscanf(line + 1, "%d %d %d", &dx, &dy, &buttons);
        if (s_is_rpc) {
            riscpc_mouse(&s_rpc, dx, dy, (uint8_t)buttons);
        } else {
            arc_mouse(dx, dy);
            arc_mouse_buttons(buttons);
        }
        return true;
    }
    case 'P': {
        int x = 0, y = 0, buttons = 0;
        sscanf(line + 1, "%d %d %d", &x, &y, &buttons);
        arc_pointer(x, y, buttons);
        return true;
    }
    case 'T': {
        static char text[256];
        const char *p = line + 1;
        while (*p == ' ') {
            p++;
        }
        int n = 0;
        for (; *p && n < (int)sizeof(text) - 1; p++) {
            if (p[0] == '\\' && p[1] == 'n') {
                text[n++] = '\n';
                p++;
            } else {
                text[n++] = *p;
            }
        }
        text[n] = 0;
        if (s_is_rpc) rpc_type_text(text);
        else arc_type(text);
        return true;
    }
    case 'R': {
        int os = 0, kb = 0, model = 0;
        int n = sscanf(line + 1, "%d %d %d", &os, &kb, &model);
        if (n >= 2 && os >= ARC_OS_ARTHUR && os <= ARC_OS_RISCOS3 && model >= 0 && model <= ARC_MODEL_A540 &&
            (!settings_riscos3_only(model) || os == ARC_OS_RISCOS3) && kb >= settings_min_kb(model) &&
            kb <= settings_max_kb(model) && (kb <= 4096 || os_takes_memcs(os)) && !(kb & (kb - 1))) {
            settings.model = model;
            settings.os = os;
            settings.ram_kb = kb;
            settings_save();
            emu_restart();
        }
        return true;
    }
    default:
        return false;
    }
}

/* ---- The machine ---- */

static int audio_render(int16_t *dst, int frames)
{
    if (!s_is_rpc) {
        return arc_audio_render(dst, frames);
    }
    return riscpc_audio_read(&s_rpc, dst, frames);
}

static int audio_pending(void)
{
    if (!s_is_rpc) {
        return arc_audio_pending();
    }
    return (int)((s_rpc.audio_head - s_rpc.audio_tail) & 4095u);
}

static const emu_machine_t machine = {
    .name = "Acorn Archimedes",
    .short_name = "Archimedes",
    .view_width = 800,          /* 4:3 for every mode (640 x 256 TV ones too): 960 x 720 on the Tab5 */
    .scale = EMU_SCALE_SMOOTH,
    .reserve_memory = reserve_memory,
    .start = start,
    .reset = on_reset,
    .run_frame = run_frame,
    .screen_mode = screen_mode,
    .screen_signature = screen_signature,
    .render_line = render_line,
    .audio_hz = ARC_AUDIO_HZ,
    .audio_enable = arc_audio_enable,
    .audio_render = audio_render,
    .audio_pending = audio_pending,
    .hid_key = hid_key,
    .hid_mouse = hid_mouse,
    .touchpad = touchpad,
    .gamepad = gamepad,
    .gamepad_keys = pad_start_back,
    .choices = choices,
    .choice_count = CHOICES,
    .choice_names = choice_names,
    .disks = &disks,
    .status = status,
    .console_info = console_info,
    .console_command = console_command,
    .typing = arc_typing,
    .every_second = every_second,
    .shutdown = shutdown,
};

int main(int argc, char **argv)
{
    return emu_main(&machine, argc, argv);
}
