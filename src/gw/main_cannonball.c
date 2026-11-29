/*
 * Cannonball (OutRun engine) — Retro-Go SD GWHB homebrew for the Game & Watch.
 *
 * Firmware side: start-up, ROM conversion, input, frame pacing, audio, pause menu.
 * The game itself is Cannonball (external/cannonball), driven through gw_engine.hpp.
 *
 * SD card:
 *   /homebrews/Cannonball.bin       this program
 *   /homebrews/cannonball/          the OutRun rev. B ROM files (unzipped outrun.zip), and:
 *   /homebrews/cannonball/outrun.dat     built from them on the first launch (~2.3 MB)
 *   /homebrews/cannonball/hiscores*.bin  high scores
 *
 * Controls: D-pad left/right steer, A accelerate, B brake, up/down gear high/low,
 * GAME start, TIME coin. Starts on Cannonball's menu (play, settings, exit).
 * PAUSE/SET opens the Retro-Go menu ("Cannonball menu" goes back to the game's menu).
 *
 * Entry (run_gwhb_homebrew):
 *   void app_main(uint8_t load_state, uint8_t start_paused, int8_t save_slot)
 */
#include <odroid_system.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdbool.h>

#include "gw_lcd.h"
#include "gw_malloc.h"
#include "gw_audio.h"
#include "common.h"
#include "appid.h"
#include "odroid_overlay.h"
#include "rg_storage.h"

#include "gw_engine.hpp"
#include "gw_port.hpp"

#include "gw_core_bridge.h"
#include "gw_core_i18n.h"
#include "gw_firmware_abi.h"

static odroid_gamepad_state_t joystick;
static int16_t g_mix[CB_SAMPLES];

// ------------------------------------------------------------------------------------------------
// Messages before the game runs
// ------------------------------------------------------------------------------------------------
static void show_error(const char *line1, const char *line2, const char *line3)
{
    odroid_dialog_choice_t choices[] = {
        {0, line1, "", -1, NULL},
        {0, line2 ? line2 : "", "", -1, NULL},
        {0, line3 ? line3 : "", "", -1, NULL},
        ODROID_DIALOG_CHOICE_SEPARATOR,
        {1, "OK", "", 1, NULL},
        ODROID_DIALOG_CHOICE_LAST,
    };
    lcd_clear_buffers();
    odroid_overlay_dialog("Cannonball", choices, 4, NULL, 0);
}

static void convert_progress(const char *what, int percent)
{
    wdog_refresh();
    if (lcd_is_swap_pending())
        return;
    odroid_overlay_draw_progress_bar(what, (uint8_t)(percent < 0 ? 0 : percent > 100 ? 100 : percent));
    lcd_swap();
}

// Size of outrun.dat on the SD card, and whether its header is valid
static bool dat_file_ok(void)
{
    FILE *f = fopen(CB_DATA_FILE, "rb");
    if (!f)
        return false;
    cb_dat_header_t h;
    bool ok = fread(&h, 1, sizeof h, f) == sizeof h;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fclose(f);
    return ok && size > 0 && cb_dat_header_ok(&h, (uint32_t)size);
}

// outrun.dat mapped in external flash, building it first if needed. NULL if the game cannot run.
static const uint8_t *prepare_data(void)
{
    rg_storage_mkdir(CB_DIR);

    if (!dat_file_ok())
    {
        if (!cb_roms_present())
        {
            show_error("OutRun ROMs not found.", "Unzip outrun.zip (rev. B)", "into /homebrews/cannonball/");
            return NULL;
        }
        size_t scratch_size;
        uint8_t *scratch = cb_engine_scratch(&scratch_size);
        lcd_clear_buffers();
        const char *err = cb_convert_roms(scratch, scratch_size, convert_progress);
        if (err)
        {
            show_error(err, "Needs the OutRun rev. B set", "in /homebrews/cannonball/");
            return NULL;
        }
    }

    const uint8_t *dat = NULL;
    for (int attempt = 0; attempt < 2 && !dat; attempt++)
    {
        uint32_t size = 0;   // in/out: 0 = take the file's size
        dat = odroid_overlay_cache_file_in_flash(CB_DATA_FILE, &size, false);
        if (dat && !cb_dat_header_ok((const cb_dat_header_t *)dat, size))
        {
            // The firmware keeps its flash-cache index on the SD card, keyed by path, date and
            // size. If the flash no longer holds what the index says (external flash erased or
            // rewritten), it serves stale data. Rewriting the header unchanged gives the file a
            // new date, hence a new key, so the next call copies it to flash again.
            printf("Cannonball: stale flash copy of outrun.dat, re-caching\n");
            dat = NULL;
            FILE *f = fopen(CB_DATA_FILE, "r+b");
            cb_dat_header_t h;
            if (f && fread(&h, 1, sizeof h, f) == sizeof h)
            {
                fseek(f, 0, SEEK_SET);
                fwrite(&h, 1, sizeof h, f);
            }
            if (f)
                fclose(f);
        }
    }
    if (!dat)
    {
        show_error("Cannot load outrun.dat", "Delete it to rebuild it", "from the ROMs.");
        return NULL;
    }
    return dat;
}

// ------------------------------------------------------------------------------------------------
// Pause menu
// ------------------------------------------------------------------------------------------------
static const gw_i18n_entry_t i18n_game_menu[] = {
    { "en", "Cannonball menu" }, { "es", "Menú de Cannonball" }, { "pt", "Menu do Cannonball" },
    { "fr", "Menu de Cannonball" }, { "de", "Cannonball-Menü" }, { "it", "Menu di Cannonball" },
    { "no", "Cannonball-meny" },
    GW_I18N_END
};

// "Cannonball menu" in the pause menu: back to the game's front-end menu
static bool game_menu_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)option; (void)repeat;
    if (event == ODROID_DIALOG_ENTER) {
        cb_engine_go_menu();
        return true;                       // close the pause menu
    }
    return false;
}

// ------------------------------------------------------------------------------------------------
// Settings: kept by the firmware with the homebrew's other settings (app_int32 keys)
// ------------------------------------------------------------------------------------------------
int32_t odroid_settings_app_int32_get(const char *key, int32_t default_value);
void    odroid_settings_app_int32_set(const char *key, int32_t value);

static void settings_load(void)
{
    cb_engine_set_settings(odroid_settings_app_int32_get("cb_autogear", 0),
                           odroid_settings_app_int32_get("cb_time", 0),
                           odroid_settings_app_int32_get("cb_traffic", 1),
                           odroid_settings_app_int32_get("cb_steer", 8));
    cb_engine_set_mode_settings(odroid_settings_app_int32_get("cb_cont_traffic", 3),
                                odroid_settings_app_int32_get("cb_tt_laps", 5),
                                odroid_settings_app_int32_get("cb_tt_traffic", 3));
}

static void settings_store_if_changed(void)
{
    int gears, time, traffic, steer;
    if (cb_engine_take_mode_settings(&gears, &time, &traffic)) {        /* cont traffic, laps, tt traffic */
        odroid_settings_app_int32_set("cb_cont_traffic", gears);
        odroid_settings_app_int32_set("cb_tt_laps", time);
        odroid_settings_app_int32_set("cb_tt_traffic", traffic);
    }
    if (!cb_engine_take_settings(&gears, &time, &traffic, &steer))
        return;
    odroid_settings_app_int32_set("cb_autogear", gears);
    odroid_settings_app_int32_set("cb_time", time);
    odroid_settings_app_int32_set("cb_traffic", traffic);
    odroid_settings_app_int32_set("cb_steer", steer);
}

static void repaint(void)
{
    cb_engine_redraw(lcd_get_active_buffer());
}

static void *screenshot(void)
{
    lcd_wait_for_vblank();
    cb_engine_redraw(lcd_get_active_buffer());
    return lcd_get_active_buffer();
}

// ------------------------------------------------------------------------------------------------
// Save states: a copy of the game's memory
// ------------------------------------------------------------------------------------------------
// Cannonball keeps its state in hundreds of variables spread over the engine, the two sound
// chips and the video hardware; there is no "save game" to build on. But all of it lives in
// memory this program owns: the engine's .data/.bss (cannonball.ld puts the port's own
// variables apart) and what it allocated, which never moves and is never freed (operator new
// is a bump allocator: DTCM first, then RAM_EMU). The firmware asks for a state between two
// frames, when nothing is half done. So a state is those four spans, as they are.
//
// Such a copy holds addresses: of code and of the ROM data in external flash. It is only
// valid for this exact program, with outrun.dat at the same place in flash, and with memory
// laid out the same way. The header records all of that and a state that does not match is
// refused, with the game left as it was. Nothing of the firmware's is saved or restored, and
// its allocators are only ever asked for more memory, never rewound.
extern uint8_t __CB_SAVE_DATA_START__[], __CB_SAVE_DATA_END__[];
extern uint8_t __CB_SAVE_BSS_START__[], __CB_SAVE_BSS_END__[];
extern uint8_t __RAM_EMU_START__[], __RAM_EMU_END__[], __CORE_INIT_ARRAY_END__[];

#define CB_STATE_MAGIC   0x54534243u     /* "CBST" */
#define CB_STATE_VERSION 2u

typedef struct {
    uint32_t magic, version;
    uint32_t build_id;                   /* hash of this program's code and constants */
    uint32_t dat;                        /* where outrun.dat is mapped */
    uint32_t ram_base, ram_init_top;     /* RAM_EMU bump: its start, its top once the engine is up */
    uint32_t dtc_base, dtc_init_top;     /* DTCM bump: the same */
    uint32_t ram_top, dtc_top;           /* their tops when the state was saved */
    uint32_t data_len, bss_len;
    uint32_t checksum;                   /* of everything after the header */
} cb_state_header_t;

static struct {
    bool     ok;                         /* false: this session cannot save or load states */
    uint32_t build_id, dat;
    uint32_t ram_base, ram_init_top;
    uint32_t dtc_base, dtc_free0, dtc_init_top;
} g_st;
/* Every read and write goes through a small buffer of the port's (the SD driver is not handed
 * DTCM or engine memory). It is the audio mix buffer, idle while the firmware's menu is up and
 * cleared afterwards: RAM_EMU has only a few KB to spare once the engine is up, and a buffer
 * of its own was enough to leave the 143 KB frame buffer without room. */
#define g_st_io      ((uint8_t *)g_mix)
#define ST_IO_SIZE   1024u
_Static_assert(sizeof(g_mix) >= ST_IO_SIZE, "g_mix too small to be the state I/O buffer");

static uint32_t st_hash(uint32_t h, const uint8_t *p, uint32_t n)       /* FNV-1a */
{
    while (n--)
        h = (h ^ *p++) * 16777619u;
    return h;
}
static uint32_t st_ram_top(void) { return (uint32_t)(uintptr_t)__RAM_EMU_END__ - (uint32_t)ram_get_free_size(); }
static uint32_t st_dtc_top(void) { return g_st.dtc_base + 4u + (g_st.dtc_free0 - (uint32_t)dtc_get_free_size()); }

// Before the engine allocates anything: where the two bump pools start in this session.
// That is before the C++ global constructors, which already allocate (Video's renderer with the
// colour table, the sprite and tile layers, Outrun's outputs): a state that began after them
// left all of that out. Priority 101 puts this ahead of every other constructor.
__attribute__((constructor(101))) static void st_begin(void)
{
    g_st.ram_base = st_ram_top();
    uint8_t *mark = (uint8_t *)dtc_malloc(4);
    g_st.dtc_base = (uint32_t)(uintptr_t)mark;
    g_st.dtc_free0 = (uint32_t)dtc_get_free_size();
    g_st.ok = mark != NULL;
}

// Once the engine is up. ahb_before: the firmware heap's free size before cb_engine_init().
static void st_engine_ready(const uint8_t *dat, size_t ahb_before)
{
    g_st.dat = (uint32_t)(uintptr_t)dat;
    g_st.ram_init_top = st_ram_top();
    g_st.dtc_init_top = st_dtc_top();
    uint32_t h = 2166136261u;
    for (const uint8_t *p = __RAM_EMU_START__; p < __CORE_INIT_ARRAY_END__; p += 4096) {
        uint32_t n = (uint32_t)(__CORE_INIT_ARRAY_END__ - p);
        h = st_hash(h, p, n > 4096 ? 4096 : n);
        wdog_refresh();
    }
    g_st.build_id = h;
    // If both pools were full the allocator would have gone to the firmware's heap, which a
    // state does not cover: no states then. (A buffer that did not fit is a big one; the
    // firmware's own use of its heap while files are read moves this by far less.)
    if (ahb_get_free_size() + 4096u < ahb_before) {
        printf("Cannonball: engine memory in the firmware heap, save states off\n");
        g_st.ok = false;
    }
}

static void st_header(cb_state_header_t *h)
{
    memset(h, 0, sizeof *h);
    h->magic = CB_STATE_MAGIC;            h->version = CB_STATE_VERSION;
    h->build_id = g_st.build_id;          h->dat = g_st.dat;
    h->ram_base = g_st.ram_base;          h->ram_init_top = g_st.ram_init_top;
    h->dtc_base = g_st.dtc_base;          h->dtc_init_top = g_st.dtc_init_top;
    h->ram_top = st_ram_top();            h->dtc_top = st_dtc_top();
    h->data_len = (uint32_t)(__CB_SAVE_DATA_END__ - __CB_SAVE_DATA_START__);
    h->bss_len = (uint32_t)(__CB_SAVE_BSS_END__ - __CB_SAVE_BSS_START__);
}

// The spans of a state, in file order
static int st_spans(const cb_state_header_t *h, uint8_t *at[4], uint32_t len[4])
{
    at[0] = __CB_SAVE_DATA_START__;                  len[0] = h->data_len;
    at[1] = __CB_SAVE_BSS_START__;                   len[1] = h->bss_len;
    at[2] = (uint8_t *)(uintptr_t)h->ram_base;       len[2] = h->ram_top - h->ram_base;
    at[3] = (uint8_t *)(uintptr_t)(h->dtc_base + 4); len[3] = h->dtc_top - (h->dtc_base + 4);
    return 4;
}

static bool SaveState(const char *path)
{
    if (!g_st.ok)
        return false;
    cb_state_header_t h;
    st_header(&h);
    // (with both pools nearly full, something allocated since start-up could have spilled
    // over into the firmware's heap, which the state would miss)
    if ((ram_get_free_size() < 2048 && dtc_get_free_size() < 2048)
        || h.ram_top < h.ram_base || h.dtc_top < h.dtc_base + 4)
        return false;
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    uint8_t *at[4]; uint32_t len[4];
    int spans = st_spans(&h, at, len);
    uint32_t sum = 2166136261u;
    bool ok = fwrite(&h, 1, sizeof h, f) == sizeof h;
    for (int i = 0; ok && i < spans; i++) {
        for (uint32_t done = 0; ok && done < len[i]; ) {
            uint32_t n = len[i] - done;
            if (n > ST_IO_SIZE) n = ST_IO_SIZE;
            memcpy(g_st_io, at[i] + done, n);
            sum = st_hash(sum, g_st_io, n);
            ok = fwrite(g_st_io, 1, n, f) == n;
            done += n;
            wdog_refresh();
        }
    }
    if (ok) {                                         // the header again, with the checksum
        h.checksum = sum;
        ok = fseek(f, 0, SEEK_SET) == 0 && fwrite(&h, 1, sizeof h, f) == sizeof h;
    }
    ok = (fclose(f) == 0) && ok;
    memset(g_mix, 0, sizeof g_mix);
    printf("Cannonball: state %s, %u bytes%s\n", path,
           (unsigned)(sizeof h + len[0] + len[1] + len[2] + len[3]), ok ? "" : " (FAILED)");
    return ok;
}

static bool LoadState(const char *path)
{
    if (!g_st.ok)
        return false;
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    cb_state_header_t h, now;
    st_header(&now);
    bool ok = fread(&h, 1, sizeof h, f) == sizeof h
        && h.magic == CB_STATE_MAGIC && h.version == CB_STATE_VERSION
        && h.build_id == now.build_id                 // this exact program
        && h.dat == now.dat                           // outrun.dat at the same place in flash
        && h.ram_base == now.ram_base && h.ram_init_top == now.ram_init_top
        && h.dtc_base == now.dtc_base && h.dtc_init_top == now.dtc_init_top
        && h.data_len == now.data_len && h.bss_len == now.bss_len
        && h.ram_top >= h.ram_init_top && h.ram_top <= (uint32_t)(uintptr_t)__RAM_EMU_END__
        && h.dtc_top >= h.dtc_init_top && h.dtc_top <= now.dtc_top + (uint32_t)dtc_get_free_size();
    uint8_t *at[4]; uint32_t len[4];
    int spans = st_spans(&h, at, len);
    if (ok) {
        // First pass: the whole file is read and checked before a byte of the game changes.
        uint32_t sum = 2166136261u, total = len[0] + len[1] + len[2] + len[3];
        for (uint32_t done = 0; ok && done < total; ) {
            uint32_t n = total - done;
            if (n > ST_IO_SIZE) n = ST_IO_SIZE;
            ok = fread(g_st_io, 1, n, f) == n;
            sum = st_hash(sum, g_st_io, n);
            done += n;
            wdog_refresh();
        }
        ok = ok && sum == h.checksum && fseek(f, (long)sizeof h, SEEK_SET) == 0;
    }
    if (ok) {
        // The state may reach further up the pools than this session has (something allocated
        // after start-up, before it was saved): ask for that much more. Never the other way:
        // memory this session allocated beyond the state's top is simply no longer referred to.
        if (h.ram_top > now.ram_top) {
            void *p = ram_malloc(h.ram_top - now.ram_top);
            ok = p && (uint32_t)(uintptr_t)p == now.ram_top;
        }
        if (ok && h.dtc_top > now.dtc_top) {
            void *p = dtc_malloc(h.dtc_top - now.dtc_top);
            ok = p && (uint32_t)(uintptr_t)p == now.dtc_top;
        }
    }
    if (!ok) {
        fclose(f);
        memset(g_mix, 0, sizeof g_mix);
        printf("Cannonball: state %s not loaded (other version, other memory layout, or damaged)\n", path);
        return false;
    }
    // Second pass: into place. From here on a read error leaves the game half restored, so
    // it cannot go on: back to Retro-Go.
    for (int i = 0; ok && i < spans; i++) {
        for (uint32_t done = 0; ok && done < len[i]; ) {
            uint32_t n = len[i] - done;
            if (n > ST_IO_SIZE) n = ST_IO_SIZE;
            ok = fread(g_st_io, 1, n, f) == n;
            if (ok)
                memcpy(at[i] + done, g_st_io, n);
            done += n;
            wdog_refresh();
        }
    }
    fclose(f);
    if (!ok) {
        printf("Cannonball: state %s: read error while restoring\n", path);
        odroid_system_switch_app(0);
        return false;
    }
    // What belongs to the session, not to the state
    cb_engine_set_lang(gw_firmware_abi()->i18n_lang_code());
    memset(g_mix, 0, sizeof g_mix);
    return true;
}

// ------------------------------------------------------------------------------------------------
// Frame
// ------------------------------------------------------------------------------------------------
static uint32_t read_buttons(const odroid_gamepad_state_t *j)
{
    // While PAUSE/SET is held the firmware uses the other buttons for its shortcuts
    if (j->values[ODROID_INPUT_VOLUME])
        return 0;
    uint32_t b = 0;
    if (j->values[ODROID_INPUT_LEFT])   b |= CB_BTN_LEFT;
    if (j->values[ODROID_INPUT_RIGHT])  b |= CB_BTN_RIGHT;
    if (j->values[ODROID_INPUT_UP])     b |= CB_BTN_UP | CB_BTN_GEAR_HIGH;
    if (j->values[ODROID_INPUT_DOWN])   b |= CB_BTN_DOWN | CB_BTN_GEAR_LOW;
    if (j->values[ODROID_INPUT_A])      b |= CB_BTN_ACCEL;
    if (j->values[ODROID_INPUT_B])      b |= CB_BTN_BRAKE;
    if (j->values[ODROID_INPUT_START] || j->values[ODROID_INPUT_X]) b |= CB_BTN_START;   // GAME
    if (j->values[ODROID_INPUT_SELECT] || j->values[ODROID_INPUT_Y]) b |= CB_BTN_COIN;   // TIME
    return b;
}

static void clear_borders(uint16_t *lcd)
{
    // Rows above and below the 224-line picture (the in-game overlay may have drawn there)
    memset(lcd, 0, CB_LCD_YOFF * GW_LCD_WIDTH * sizeof(uint16_t));
    memset(lcd + (CB_LCD_YOFF + 224) * GW_LCD_WIDTH, 0,
           (GW_LCD_HEIGHT - CB_LCD_YOFF - 224) * GW_LCD_WIDTH * sizeof(uint16_t));
}

static void submit_audio(void)
{
    if (common_emu_sound_loop_is_muted())
        return;
    int16_t *buf = audio_get_active_buffer();
    int n = audio_get_buffer_length();
    if (n > CB_SAMPLES)
        n = CB_SAMPLES;
    memcpy(buf, g_mix, n * sizeof(int16_t));
}

void app_main(uint8_t load_state, uint8_t start_paused, int8_t save_slot)
{
    // The launcher seeds ram_start past code+bss; keep the bump allocator past our BSS.
    ram_start = (uint32_t)(uintptr_t)&__CORE_BSS_END__;

    odroid_system_init(APPID_HOMEBREW, CB_SAMPLE_RATE);
    odroid_system_emu_init(&LoadState, &SaveState, &screenshot, NULL, NULL, NULL, NULL);
    lcd_clear_buffers();

    const uint8_t *dat = prepare_data();
    size_t ahb_before = ahb_get_free_size();
    bool up = dat && cb_engine_init(dat);
    if (up)
        st_engine_ready(dat, ahb_before);
    if (!up)
    {
        if (dat)
            show_error("Cannonball could not start", "(not enough memory?)", NULL);
        odroid_system_switch_app(0);
        return;
    }

    settings_load();
#ifdef CB_TEST_LANG     /* emulator tests: force a menu language, e.g. -DCB_TEST_LANG=\"es_es\" */
    cb_engine_set_lang(CB_TEST_LANG);
#else
    cb_engine_set_lang(gw_firmware_abi()->i18n_lang_code());
#endif

    printf("Cannonball: running, RAM_EMU free %u, DTCM free %u\n",
           (unsigned)ram_get_free_size(), (unsigned)dtc_get_free_size());

    if (start_paused)
    {
        common_emu_state.pause_after_frames = 2;
        odroid_audio_mute(true);
    }
    else
        common_emu_state.pause_after_frames = 0;
    common_emu_state.frame_time_10us = (uint16_t)(100000 / CB_FPS);

    lcd_clear_buffers();
    memset(g_mix, 0, sizeof g_mix);
    if (load_state)
        odroid_system_emu_load_state(save_slot);    // "Resume": LoadState() above
    lcd_wait_for_vblank();
    audio_start_playing(CB_SAMPLES);

    while (true)
    {
        wdog_refresh();
        odroid_input_read_gamepad(&joystick);

        odroid_dialog_choice_t options[] = {
            {300, gw_i18n(i18n_game_menu), "", 1, &game_menu_cb},
            ODROID_DIALOG_CHOICE_LAST
        };
        common_emu_input_loop(&joystick, options, &repaint);

        cb_engine_set_buttons(read_buttons(&joystick));

        bool draw = common_emu_frame_loop();

        cb_engine_tick();
        settings_store_if_changed();
        if (cb_engine_exit_requested())
            odroid_system_switch_app(0);    // EXIT in the game's menu: back to Retro-Go
        cb_engine_audio(g_mix, CB_SAMPLES, common_emu_sound_get_volume());

        if (draw)
        {
            uint16_t *lcd = lcd_get_active_buffer();
            cb_engine_render(lcd);
            clear_borders(lcd);
            common_ingame_overlay();
            lcd_swap();
        }

        submit_audio();
        common_emu_sound_sync(false);
#ifdef CB_MEMLOG    /* emulator tests: free memory every 2 s into /cannonball/mem.log */
        static uint32_t memlog_n;
        if (++memlog_n % 60 == 0) {
            FILE *mf = fopen(CB_DIR "/mem.log", memlog_n == 60 ? "w" : "a");
            if (mf) {
                fprintf(mf, "%lu ram %u dtc %u ahb %u\n", (unsigned long)memlog_n, (unsigned)ram_get_free_size(),
                        (unsigned)dtc_get_free_size(), (unsigned)ahb_get_free_size());
                fclose(mf);
            }
        }
#endif
    }
}
