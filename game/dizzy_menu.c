/*
 * dizzy_menu.c — the port's own screens, drawn in the game's look, and the run
 * statistics they show (timer, deaths, loads, items found).
 *
 * Every page is the game's inventory screen ($52C0) in a "page" mode: the same
 * fade, parchment ($53EE, image $705BC), font ($54A0), HUD and room restore on
 * close. Hooks replace only its content:
 *   $56D2  inventory sprite set: before it, our tiles are reserved and the page drawn
 *   $57BA  item plate texts, $5532 room description, $5772 item icons: skipped
 *   $5398  the pad check: a page reads the pad and keeps the screen open
 *   $53B6  the inventory closes: the page ends
 * The item boxes and gold plates are part of the parchment image (plane B); a
 * page repaints that area with plain parchment from the rows above it.
 *
 * Text is the game's font (base tile $8058, glyph table $5626: a glyph is two
 * tiles, top and top+40, glyphs past 39 skip 40 tiles). The font has no 0, 2,
 * 4-8 or colon, so this file draws its own digits and signs in the same style
 * (colour 3 stroke, colour 4 soft edge). The selected line is drawn with
 * recoloured copies (palette line 1 colours 14/15, unused by the parchment, set
 * in the game's palette buffer $9F6C so fades handle them).
 *
 * Pages: Start opens the pause page (replacing the game's pause, $1231E: the
 * diary, options, leaving; in co-op it pauses everyone, the others see "Paused"
 * until it closes); B in the inventory opens the item list (no hint line is shown;
 * C = warp home in the randomizer only); the new-game page (while start_menu = 1)
 * opens before the title ($14506) with Options and Randomizer options under it;
 * reaching the ending ($98BA) shows the result.
 */
#include "dizzy_menu.h"
#include "dizzy_enh.h"
#include "dizzy_rando.h"
#include "dizzy_coop.h"

#include "genesis_runtime.h"
#include "genesis_host_mem.h"
#include "video/genesis_machine.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <SDL2/SDL.h>
#include "audio.h"
#include "app_config.h"

extern int runner_save_state_file(const char *path);
extern int runner_load_state_file(const char *path);
extern int runner_ws_set_user(int on);
extern int g_ws_target_margin;

/* ---- RAM ---- */
#define R_PAD        0xFFFF800Eu   /* bit 7 Start, 6 A, 5 C, 4 B, 3 Right, 2 Left, 1 Down, 0 Up */
#define R_REGION     0xFFFF8014u   /* $3C = 60 Hz */
#define R_TILE_NEXT  0xFFFF8050u   /* next free VRAM tile */
#define R_FONT_BASE  0xFFFF8058u   /* the inventory font's first tile */
#define R_DYING      0xFFFF80B6u
#define R_SLOTS      0xFFFF82A2u   /* incoming item, slots 1-3 */
#define R_PAUSE_DEB  0xFFFF90B8u   /* pause debounce ($1231E) */
#define R_PAL_LINE1  0xFFFF9F6Cu   /* palette buffer, line 1 (fade target) */
#define R_STARS_LEFT 0xFFFF8112u
#define GLYPH_TABLE  0x005626u

#define PAD_START 0x80u
#define PAD_A     0x40u
#define PAD_C     0x20u
#define PAD_B     0x10u
#define PAD_RIGHT 0x08u
#define PAD_LEFT  0x04u
#define PAD_DOWN  0x02u
#define PAD_UP    0x01u

#define PLANE_A   0xC000u
#define PLANE_B   0xE000u
#define COLS      40
#define HL_STROKE 14                 /* palette line 1 colours for the selected line */
#define HL_EDGE   15
#define HL_STROKE_RGB 0x000Au        /* red 5 */
#define HL_EDGE_RGB   0x004Eu        /* red 7, green 2 */

/* ---- run statistics (save state) ---- */
typedef struct {
    uint32_t frames;        /* game time: frames played, pages and the pause not counted */
    uint32_t final_frames;  /* time when the ending started */
    uint16_t deaths, loads;
    uint8_t  running;       /* a game is in progress */
    uint8_t  finished;      /* the ending was reached */
    uint8_t  was_dying, spare;
    uint32_t found[2];      /* item records 0-63 picked up at least once */
} RunState;
_Static_assert(sizeof(RunState) == 24, "RunState is part of the save-state layout");
static RunState run;

/* ---- items (record, short name; own wording) ---- */
static const struct { uint8_t rec; const char *name; } k_items[] = {
    {0, "Dizzy's key"}, {4, "Denzil's key"}, {5, "Daisy's key"}, {7, "Dozy's key"},
    {9, "G. Dizzy's key"}, {14, "Dora's key"}, {15, "Dylan's key"}, {44, "Skull key"},
    {2, "Ground lift key"}, {13, "Denzil lift key"}, {16, "G.Dizzy lift key"}, {17, "Dylan lift key"},
    {1, "Plank"}, {3, "Weed killer"}, {6, "Cage"}, {8, "Rope"}, {10, "Mushroom"}, {11, "Wrench"},
    {12, "Chest"}, {18, "Barrel of rum"}, {19, "Pickaxe"}, {20, "Aqualung"}, {21, "Bag of salt"},
    {22, "Large gold coin"}, {23, "Flippers"}, {24, "Umbrella"}, {25, "Frog"}, {26, "Crossbow"},
    {28, "Gold coins"}, {61, "More gold coins"}, {29, "Cooked ham"}, {30, "Straw"}, {31, "Star plant"},
    {32, "Dry match"}, {33, "Gold shamrock"}, {34, "Cymbals"}, {35, "Axe"}, {37, "Crowbar"},
    {38, "Dynamite"}, {39, "Winch wheel"}, {40, "Winch handle"}, {41, "One ton weight"},
    {42, "Empty bottle"}, {43, "Spade"}, {46, "Recipe"}, {47, "Medicine"}, {48, "Dragon egg"},
    {49, "Magic bean"}, {50, "Trampet"}, {51, "Rope bridge kit"}, {52, "Pigmy cow"},
    {53, "Caged Pogie"}, {54, "Empty bucket"}, {55, "Bucket of water"}, {56, "Rug"},
    {45, "Magic scroll 1"}, {27, "Magic scroll 2"}, {36, "Magic scroll 3"}, {57, "Magic scroll 4"},
    {59, "Magic scroll 5"},
};
#define N_ITEMS ((int)(sizeof k_items / sizeof k_items[0]))
static int found(int rec) { return rec < 64 && (run.found[rec >> 5] >> (rec & 31) & 1u); }
static int found_count(void) { int n = 0; for (int i = 0; i < N_ITEMS; i++) n += found(k_items[i].rec); return n; }

/* ---- own glyphs: digits and signs the font lacks, same weight and colours ---- */
static const char k_own_chars[] = "0123456789:/-<>";
static const char *const k_own_rows[][8] = {
    {"..4334..", ".43..34.", ".33..33.", ".33..33.", ".33..33.", ".33..33.", ".43..34.", "..4334.."},
    {"...43...", "..333...", "..433...", "...33...", "...33...", "...33...", "...33...", "..4334.."},
    {".43334..", ".4..433.", ".....33.", "....433.", "...433..", "..433...", ".433..4.", ".333333."},
    {".43334..", ".4..433.", ".....33.", "...4334.", ".....433", ".....33.", ".4..433.", ".43334.."},
    {"....433.", "...4333.", "..43.33.", ".43..33.", ".333333.", ".....33.", ".....33.", "....4334"},
    {".333333.", ".33.....", ".33.....", ".33334..", ".....433", ".....33.", ".4..433.", ".43334.."},
    {"...4334.", "..43....", ".43.....", ".333334.", ".33..433", ".33...33", ".43..434", "..43334."},
    {".3333333", ".4....33", ".....433", "....433.", "....33..", "...433..", "...33...", "...33..."},
    {"..43334.", ".33...33", ".43...34", "..43334.", ".43...34", ".33...33", ".43...34", "..43334."},
    {".433334.", "43..433.", "33...33.", "43..433.", ".433333.", ".....33.", "....433.", "..4334.."},
    {"........", "...33...", "...33...", "........", "........", "...33...", "...33...", "........"},
    {"......33", ".....33.", "....33..", "...33...", "..33....", ".33.....", "33......", "........"},
    {"........", "........", "........", ".433334.", ".433334.", "........", "........", "........"},
    {"....43..", "...43...", "..43....", ".43.....", "..43....", "...43...", "....43..", "........"},
    {"..34....", "...34...", "....34..", ".....34.", "....34..", "...34...", "..34....", "........"},
};
#define N_OWN ((int)sizeof k_own_chars - 1)
#define HL_CELLS 36
#define TILES_RESERVED (N_OWN + 1 + 2 * HL_CELLS)   /* own glyphs, a blank, the highlight cells */
static int s_own_base = -1;          /* first reserved tile this inventory opening */

static uint8_t *vram(void) { return g_machine.vdp.vram; }
static void put_entry(uint32_t plane, int col, int row, uint16_t e)
{
    uint32_t a = plane + (uint32_t)(row * 64 + col) * 2u;
    vram()[a] = (uint8_t)(e >> 8); vram()[a + 1] = (uint8_t)e;
}
static uint16_t get_entry(uint32_t plane, int col, int row)
{
    uint32_t a = plane + (uint32_t)(row * 64 + col) * 2u;
    return (uint16_t)(vram()[a] << 8 | vram()[a + 1]);
}
static void tile_from_rows(int tile, const char *const rows[8])
{
    uint8_t *t = vram() + (uint32_t)tile * 32u;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x += 2) {
            int a = rows[y][x] == '.' ? 0 : rows[y][x] - '0', b = rows[y][x + 1] == '.' ? 0 : rows[y][x + 1] - '0';
            t[y * 4 + x / 2] = (uint8_t)(a << 4 | b);
        }
}
static void tile_recolour(int dst, int src)
{
    uint8_t *d = vram() + (uint32_t)dst * 32u; const uint8_t *s = vram() + (uint32_t)src * 32u;
    for (int i = 0; i < 32; i++) {
        int a = s[i] >> 4, b = s[i] & 15;
        a = a == 3 ? HL_STROKE : a == 4 ? HL_EDGE : a;
        b = b == 3 ? HL_STROKE : b == 4 ? HL_EDGE : b;
        d[i] = (uint8_t)(a << 4 | b);
    }
}
static void reserve_tiles(void)
{
    s_own_base = glue_peek16(R_TILE_NEXT);
    glue_poke16(R_TILE_NEXT, (uint16_t)(s_own_base + TILES_RESERVED));
    for (int i = 0; i < N_OWN; i++) tile_from_rows(s_own_base + i, k_own_rows[i]);
    memset(vram() + (uint32_t)(s_own_base + N_OWN) * 32u, 0, 32);
    glue_poke16(R_PAL_LINE1 + 2u * HL_STROKE, HL_STROKE_RGB);
    glue_poke16(R_PAL_LINE1 + 2u * HL_EDGE, HL_EDGE_RGB);
}

/* (top, bottom) tiles of a character; 0 = blank */
static void char_tiles(char ch, int *top, int *bot)
{
    *top = *bot = 0;
    const char *own = ch ? strchr(k_own_chars, ch) : NULL;
    if (own) { *top = s_own_base + (int)(own - k_own_chars); *bot = s_own_base + N_OWN; return; }
    unsigned c = (unsigned char)ch;                       /* $80-$AD: the font's accented letters */
    if (c <= ' ' || c == 0x7F || c > 0xAD) return;
    int g = glue_peek8(GLYPH_TABLE + (uint32_t)(c - 0x20));
    if (g == 30 || (c >= 0x80 && g == 0)) return;         /* no glyph: blank */
    int base = glue_peek16(R_FONT_BASE);
    *top = base + (g <= 39 ? g : g + 40);
    *bot = *top + 40;
}
static int s_hl_next;                /* next free highlight cell (reset per selected line) */
static void draw_text(int col, int row, const char *text, int hl)
{
    int n = (int)strlen(text);
    if (col < 0) col = (COLS - n) / 2;
    for (int i = 0; i < n && col + i < COLS; i++) {
        int top, bot;
        char_tiles(text[i], &top, &bot);
        if (hl && s_hl_next < HL_CELLS && top) {
            int t = s_own_base + N_OWN + 1 + 2 * s_hl_next++;
            tile_recolour(t, top); tile_recolour(t + 1, bot);
            top = t; bot = t + 1;
        }
        put_entry(PLANE_A, col + i, row, top ? (uint16_t)(0x2000u | (unsigned)top) : 0);
        put_entry(PLANE_A, col + i, row + 1, bot ? (uint16_t)(0x2000u | (unsigned)bot) : 0);
    }
}
static void clear_text(void)
{
    for (int r = 0; r < 28; r++) for (int c = 0; c < 64; c++) put_entry(PLANE_A, c, r, 0);
}
/* The item boxes and plates (rows 7-22, columns 5-35 of the parchment image)
 * become plain parchment: each cell takes one of the plain tiles of rows 2-6 (no
 * dark pixel), picked by a fixed scatter so no pattern repeats. */
static int plain_tile(uint16_t e)
{
    if ((e >> 13 & 3) != 1) return 0;
    const uint8_t *t = vram() + (uint32_t)(e & 0x7FF) * 32u;
    for (int i = 0; i < 32; i++) {
        int a = t[i] >> 4, b = t[i] & 15;
        if ((a >= 1 && a <= 6) || (b >= 1 && b <= 6)) return 0;
    }
    return 1;
}
/* The inventory scrolls by 8-line rows (VDP register 11) but sets only the first
 * row; the room's own row offsets stay, so a page lines every row up with the first. */
static void level_scroll(void)
{
    const uint8_t *reg = g_machine.vdp.reg;
    uint32_t hs = (uint32_t)(reg[13] & 0x3F) << 10;
    int mode = reg[11] & 3, step = mode == 3 ? 4 : mode == 2 ? 32 : 0;
    if (getenv("DIZZY_MENU_TRACE")) fprintf(stderr, "[menu] hscroll table $%04X mode %d\n", hs, mode);
    if (!step) return;
    for (int line = 1; line < 224; line++) {
        uint32_t a = hs + (uint32_t)line * (uint32_t)step;
        if (a + 4 > 0x10000u || (mode == 2 && line >= 28)) break;
        memcpy(vram() + a, vram() + hs, 4);
    }
}
static void plain_parchment(void)
{
    level_scroll();
    uint16_t pool[5 * 32]; int n = 0;
    for (int r = 2; r <= 6; r++)
        for (int c = 4; c <= 35; c++) { uint16_t e = get_entry(PLANE_B, c, r); if (plain_tile(e)) pool[n++] = e; }
    if (!n) return;
    for (int r = 7; r <= 22; r++)
        for (int c = 4; c <= 36; c++) {
            uint32_t h = (uint32_t)(r * 73856093u) ^ (uint32_t)(c * 19349663u);
            h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
            put_entry(PLANE_B, c, r, pool[h % (uint32_t)n]);
        }
}

/* ---- time text ---- */
static int fps(void) { return glue_peek16(R_REGION) == 0x3C ? 60 : 50; }
static void time_text(uint32_t frames, char *buf, size_t cap)
{
    uint32_t s = frames / (uint32_t)fps();
    snprintf(buf, cap, "%u:%02u:%02u", s / 3600u, s / 60u % 60u, s % 60u);
}
static uint32_t shown_frames(void)
{
    uint32_t f = run.finished ? run.final_frames : run.frames;
    return dizzy_coop_run_frames(f);      /* co-op: player 1's clock */
}

/* ---- pages ---- */
/* Controls on every page: Up/Down pick a line, C selects it (or changes its value),
 * Left/Right change a value, B goes back (closes the top page). A does nothing. */
enum { PG_NONE, PG_PAUSE, PG_ITEMS, PG_DIARY, PG_OPTIONS, PG_NEWGAME, PG_END, PG_RANDO, PG_HELD, PG_VIDEO };
enum { L_RESUME = 1, L_ITEMS, L_DIARY, L_OPTIONS, L_HOME, L_LEAVE, L_QUIT,
       L_SLOT1, L_SLOT2, L_SLOT3, L_DWRITE, L_DREAD,
       L_RUN, L_WS, L_PLAYERS, L_LIVES, L_DMODE, L_DRES, L_DSCALE, L_DCOLOUR, L_DCURVED, L_VIDEO,
       L_START, L_CONTINUE, L_RANDO_PAGE, L_RANDO, L_SEED, L_PROG, L_RSTART, L_STARS, L_DIFF, L_LAYOUT, L_VOLUME, L_CODE };
#define LIVES_UNLIMITED 7           /* the lives option past 6 (dizzy_enh.c) */
#define SEED_DIGITS 6
#define SEED_ZERO   1000000ul       /* the stored seed for 000000 (0 = a random seed each game) */
#define MAX_LINES 24
/* "label\tvalue": the label at column 6, the value ending at column 34 */
#define LABEL_COL 6
#define VALUE_END 34
typedef struct { int row, col, id; char text[40]; } Line;
static Line s_lines[MAX_LINES]; static int s_nlines;
static int s_page, s_parent;        /* current page; page to go back to (0 = close) */
static int s_grand;                 /* on the Video page (under Options): the page Options goes back to */
static int s_sel;                   /* selected line id */
static int s_items_page;            /* item list page */
static int s_dslot = -1;            /* diary: the page picked, choosing write or read */
static int s_diary_read_only;       /* opened from the new-game page: read only */
static int s_seed_edit = -1;        /* randomizer page: digit being set, -1 = none */
static unsigned long s_seed_edit_val;
static int s_code_edit = -1;        /* randomizer page: letter of the share code being set, -1 = none */
static char s_code_val[8];
static int s_code_bad;              /* the last code entered was not a valid one */
static uint8_t s_prev_pad; static int s_hold, s_hold_dir;
static int s_close;                 /* close the screen at the next pad check */
static int s_page_on;               /* the inventory screen is showing a page */
static int s_ws_shown = -1;         /* wide screen as last set here (the engine applies it next frame) */
static int s_pregame;               /* the page opened before the title (no game yet) */
/* Before a game there is no status bar under the parchment: the page is shown 16 lines
 * lower, centred. Called as the page is set up (before it fades in) and every frame of it. */
static void pregame_centre(void)
{
    static uint16_t base[2]; static int have;
    if (s_pregame != 1) return;
    uint16_t *vs = g_machine.vdp.vsram;
    if (!have || vs[0] != (uint16_t)((base[0] - 16) & 0x3FF)) { base[0] = vs[0]; base[1] = vs[1]; have = 1; }
    vs[0] = (uint16_t)((base[0] - 16) & 0x3FF); vs[1] = (uint16_t)((base[1] - 16) & 0x3FF);
}

static int s_page_seen;             /* open_page: the page came up */
/* "Quit game" (pause and new-game pages): the same as closing the window. A pad-only
 * setup (a console front end) has no other way out. */
static void quit_game(void)
{
    SDL_Event e; memset(&e, 0, sizeof e); e.type = SDL_QUIT;
    fprintf(stderr, "[menu] quit game\n");
    SDL_PushEvent(&e);
}
static int s_pending_save = -1, s_pending_load = -1;
static int s_quit_ask;               /* "Quit game" was picked once: the next C quits, anything else calls it off */

/* ---- language: our texts follow the game's own choice (dizzy_lang.h) ---- */
#include "dizzy_lang.h"
#define R_LANGUAGE 0xFFFF801Eu       /* 0 English, 1 French, 2 German, 3 Spanish, 4 Italian */
/* UTF-8 (the source) to the font's own codes (code page 437); an unknown letter becomes '?' */
void dizzy_menu_encode(const char *u, char *out, size_t cap)
{
    static const struct { const char *u; unsigned char c; } map[] = {
        {"ü", 0x81}, {"é", 0x82}, {"â", 0x83}, {"ä", 0x84}, {"à", 0x85}, {"ç", 0x87}, {"ê", 0x88}, {"è", 0x8A},
        {"ô", 0x93}, {"ö", 0x94}, {"ù", 0x97}, {"á", 0xA0}, {"í", 0xA1}, {"ó", 0xA2}, {"ú", 0xA3}, {"ñ", 0xA5},
        {"¿", 0xA8}, {"¡", 0xAD} };
    char *o = out;
    if (!cap) return;
    while (*u && (size_t)(o - out) + 1 < cap) {
        if (!((unsigned char)*u & 0x80)) { *o++ = *u++; continue; }
        size_t k = 0;
        for (; k < sizeof map / sizeof map[0]; k++) { size_t l = strlen(map[k].u); if (!strncmp(u, map[k].u, l)) { *o++ = (char)map[k].c; u += l; break; } }
        if (k == sizeof map / sizeof map[0]) { *o++ = '?'; u++; while (((unsigned char)*u & 0xC0) == 0x80) u++; }
    }
    *o = 0;
}
static char *lang_encode(const char *u)
{
    size_t cap = strlen(u) + 1;
    char *out = malloc(cap);
    if (out) dizzy_menu_encode(u, out, cap);
    return out;
}
const char *dizzy_menu_tr(const char *en)
{
    static char *enc[N_TR][5];
    unsigned lang = glue_peek16(R_LANGUAGE);
    if (!en || lang < 1 || lang > 4) return en;
    for (int i = 0; i < N_TR; i++)
        if (!strcmp(k_tr[i][0], en)) {
            if (!enc[i][lang]) enc[i][lang] = lang_encode(k_tr[i][lang]);
            return enc[i][lang] ? enc[i][lang] : en;
        }
    return en;
}
#define T(s) dizzy_menu_tr(s)

static void add(int row, int col, int id, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void add(int row, int col, int id, const char *fmt, ...)
{
    if (s_nlines >= MAX_LINES) return;
    Line *l = &s_lines[s_nlines++];
    if (s_pregame == 1 && row >= 19) row -= 2;   /* (shown 16 lines lower: the last rows would be cut) */
    l->row = row; l->col = col; l->id = id;
    va_list ap; va_start(ap, fmt); vsnprintf(l->text, sizeof l->text, T(fmt), ap); va_end(ap);
}

static const char *k_prog_names[] = {"Random", "Quick", "Deep"};
static const char *on_off(int v) { return T(v ? "On" : "Off"); }
static void seed_text(unsigned long v, char *buf, size_t cap)
{
    if (v == SEED_ZERO) snprintf(buf, cap, "000000");
    else if (v < SEED_ZERO) snprintf(buf, cap, "%06lu", v);
    else snprintf(buf, cap, "%lu", v);          /* an older, longer seed from the ini */
}

static void diary_path(int slot, char *buf, size_t cap) { snprintf(buf, cap, "native_save_%d.bin", slot + 1); }
static void diary_meta_path(int slot, char *buf, size_t cap)
{
    char name[32]; snprintf(name, sizeof name, "diary_%d.txt", slot + 1);
    dizzy_enh_user_path(name, buf, cap);
}
static int diary_meta(int slot, uint32_t *frames, int *items, int *seeded)
{
    char p[1100]; diary_meta_path(slot, p, sizeof p);
    FILE *f = fopen(p, "r"); if (!f) return 0;
    unsigned fr = 0; int it = 0, sd = 0;
    int ok = fscanf(f, "%u %d %d", &fr, &it, &sd) >= 2;
    fclose(f);
    *frames = fr; *items = it; *seeded = sd;
    return ok;
}
static int diary_has(int slot) { uint32_t f; int i, s; return diary_meta(slot, &f, &i, &s); }
static int diary_any(void) { for (int k = 0; k < 3; k++) if (diary_has(k)) return 1; return 0; }

static int ws_on(void) { return s_ws_shown >= 0 ? s_ws_shown : g_ws_target_margin != 0; }
/* players in the game: 1 + partners in, joining, waiting to join or out of lives */
static int players_in(void) { int n = 1; for (int p = 2; p <= 4; p++) n += dizzy_coop_player_state(p) != 0; return n; }
static void players_set(int n)                 /* players 2..n in, the rest out */
{
    for (int p = 2; p <= 4; p++) {
        int in = dizzy_coop_player_state(p) != 0, want = p <= n;
        if (in != want) dizzy_enh_set(ENH_P2 + p - 2, want);   /* from solo: starts hosting */
    }
}

static void build(void)
{
    s_nlines = 0;
    char t[40], sd[16];
    int host = dizzy_coop_role() != 2;
    switch (s_page) {
    case PG_PAUSE: {
        int r = 5;
        add(1, -1, 0, "Paused");
        if (host) { add(r, -1, L_DIARY, "Dizzy's diary"); r += 3; }
        add(r, -1, L_OPTIONS, "Options"); r += 3;
        if (!host) { add(r, -1, L_LEAVE, "Leave the game"); r += 3; }
        else { add(r, -1, L_QUIT, s_quit_ask ? "Quit? Press C again." : "Quit game"); r += 3; }
        time_text(shown_frames(), t, sizeof t);
        if (dizzy_rando_active()) { seed_text(dizzy_rando_seed(), sd, sizeof sd); add(20, -1, 0, "Time %s   Seed %s", t, sd); }
        if (dizzy_rando_active()) { char code[8]; dizzy_rando_running_code(code); if (code[0]) add(18, -1, 0, "Code %s", code); }
        else add(20, -1, 0, "Time %s", t);
        break;
    }
    case PG_ITEMS: {
        int pages = (N_ITEMS + 15) / 16;
        if (s_items_page >= pages) s_items_page = pages - 1;
        {   /* the stars still to find go on the same line, while there are any */
            unsigned left = glue_peek16(R_STARS_LEFT);
            if (left && left <= 250 && !glue_peek8(0xFFFF82FAu)) add(1, -1, 0, "Items %d of %d   Stars left %d", found_count(), N_ITEMS, (int)left);
            else add(1, -1, 0, "Items found %d of %d", found_count(), N_ITEMS);
        }
        for (int i = 0; i < 16; i++) {
            int k = s_items_page * 16 + i;
            if (k >= N_ITEMS) break;
            add(4 + 2 * (i % 8), i < 8 ? 5 : 21, 0, "%s", found(k_items[k].rec) ? T(k_items[k].name) : "?");
        }
        add(21, -1, 0, "<  Page %d of %d  >", s_items_page + 1, pages);
        break;
    }
    case PG_DIARY: {
        add(1, -1, 0, "Dizzy's diary");
        for (int k = 0; k < 3; k++) {
            uint32_t fr; int it, s;
            int id = s_dslot < 0 ? L_SLOT1 + k : 0;     /* choosing: only the two actions */
            if (diary_meta(k, &fr, &it, &s)) { time_text(fr, t, sizeof t); add(5 + 3 * k, -1, id, "Page %d\t%s   %d items", k + 1, t, it); }
            else add(5 + 3 * k, -1, id, "Page %d\tempty", k + 1);
        }
        if (s_dslot >= 0) {
            int has = diary_has(s_dslot);
            add(14, -1, 0, "Page %d:", s_dslot + 1);
            if (!s_diary_read_only) add(16, -1, L_DWRITE, has ? "Write over it" : "Write on it");
            if (has) add(18, -1, L_DREAD, "Read it");
        }
        add(21, -1, 0, s_dslot < 0 ? "C picks a page. B goes back." : "B goes back.");
        break;
    }
    case PG_OPTIONS: {
        int r = 3;
        add(1, -1, 0, "Options");
        add(r, -1, L_RUN, "Run\t%s", on_off(dizzy_enh_get(ENH_RUN)));
        add(r + 2, LABEL_COL + 1, 0, "Double tap left or right.");
        r += 4;
        if (host) { add(r, -1, L_PLAYERS, "Players\t%d", players_in()); r += 2; }
        if (s_parent == PG_NEWGAME) {                 /* before a game: the lives it starts with */
            int l = dizzy_enh_get(ENH_LIVES);
            if (l >= LIVES_UNLIMITED) add(r, -1, L_LIVES, "Lives\tUnlimited");
            else add(r, -1, L_LIVES, "Lives\t%d", l);
            r += 2;
        }
        {
            static const char *const k_diff_names[] = {"Easy", "Normal", "Hard"};
            add(r, -1, L_DIFF, "Difficulty\t%s", T(k_diff_names[dizzy_enh_get(ENH_DIFF) % 3])); r += 2;
            add(r, -1, L_LAYOUT, "Buttons\t%s", T(dizzy_enh_get(ENH_LAYOUT) ? "Modern" : "Mega Drive")); r += 2;
            if (host) { add(r, -1, L_VOLUME, "Volume\t%d", g_app_config.volume); r += 2; }
        }
        add(r, -1, L_VIDEO, "Video settings");        /* the screen and the picture: their own page */
        add(21, -1, 0, "B goes back.");
        break;
    }
    case PG_VIDEO: {
        /* the screen and the picture (engine settings, saved in settings.ini; applied at the
         * next frame) */
        int r = 4;
        add(1, -1, 0, "Video settings");
        add(r, -1, L_WS, "Wide screen\t%s", on_off(ws_on())); r += 2;
        add(r, -1, L_DMODE, "Display\t%s", T(runner_display_label(0, runner_display_get(0)))); r += 2;
        add(r, -1, L_DRES, "Resolution\t%s", T(runner_display_label(1, runner_display_get(1)))); r += 3;
        add(r, -1, L_DSCALE, "Picture\t%s", T(runner_display_label(2, runner_display_get(2)))); r += 2;
        add(r, -1, L_DCOLOUR, "Colour\t%s", T(runner_display_label(3, runner_display_get(3)))); r += 2;
        /* Curved screen only does something for the CRT looks (Picture 2 and up): shown then */
        if (runner_display_get(2) >= 2) { add(r, -1, L_DCURVED, "Curved screen\t%s", T(runner_display_label(4, runner_display_get(4)))); r += 2; }
        add(21, -1, 0, "B goes back.");
        break;
    }
    case PG_NEWGAME: {
        int r = 6;
        add(1, -1, 0, "A new adventure");
        add(r, -1, L_START, "Start"); r += 3;
        if (diary_any()) { add(r, -1, L_CONTINUE, "Read the diary"); r += 3; }
        add(r, -1, L_OPTIONS, "Options"); r += 3;
        add(r, -1, L_RANDO_PAGE, "Randomizer options"); r += 3;
        add(r, -1, L_QUIT, s_quit_ask ? "Quit? Press C again." : "Quit game"); r += 3;
        break;
    }
    case PG_RANDO: {
        int r = 4, on = dizzy_enh_get(ENH_RANDO);
        add(1, -1, 0, "Randomizer options");
        add(r, -1, L_RANDO, "Randomizer\t%s", on_off(on)); r += 3;
        if (on) {
            if (s_seed_edit >= 0) { snprintf(sd, sizeof sd, "%06lu", s_seed_edit_val); add(r, -1, L_SEED, "Seed\t%s", sd); }
            else if (dizzy_enh_seed()) { seed_text(dizzy_enh_seed(), sd, sizeof sd); add(r, -1, L_SEED, "Seed\t%s", sd); }
            else add(r, -1, L_SEED, "Seed\tRandom");
            r += 2;
            add(r, -1, L_PROG, "Progression\t%s", T(k_prog_names[dizzy_enh_get(ENH_PROG) % 3])); r += 2;
            add(r, -1, L_RSTART, "Random start\t%s", on_off(dizzy_enh_get(ENH_RSTART))); r += 2;
            if (dizzy_enh_get(ENH_STARS)) add(r, -1, L_STARS, "Stars\t%d", dizzy_enh_get(ENH_STARS) * 50);
            else add(r, -1, L_STARS, "Stars\t%s", on_off(0));
            r += 2;
            {   /* the share code of this set-up (a fixed seed of up to six digits has one) */
                char code[8] = "";
                unsigned long sv = dizzy_enh_seed();
                if (s_code_edit >= 0) snprintf(code, sizeof code, "%s", s_code_val);
                else if (sv) dizzy_rando_code_make((uint32_t)(sv == SEED_ZERO ? 0 : sv), dizzy_enh_get(ENH_PROG), dizzy_enh_get(ENH_RSTART), dizzy_enh_get(ENH_STARS), code);
                add(r, -1, L_CODE, "Code\t%s", code[0] ? code : "-"); r += 2;
            }
        }
        if (s_code_edit >= 0) { add(19, -1, 0, "Left and right pick a letter,"); add(21, -1, 0, "up and down change it. C is done."); }
        else if (s_sel == L_CODE) { add(19, -1, 0, s_code_bad ? "Not a valid code." : "One code for all of the above."); add(21, -1, 0, "C enters a code to play it."); }
        else if (s_seed_edit >= 0) { add(19, -1, 0, "Left and right pick a digit,"); add(21, -1, 0, "up and down change it. C is done."); }
        else if (s_sel == L_SEED) { add(19, -1, 0, "C sets the seed digit by digit."); add(21, -1, 0, "Left or right: random or set."); }
        else add(21, -1, 0, "B goes back.");
        break;
    }
    case PG_HELD:                                 /* co-op: someone else has the pause page */
        add(1, -1, 0, "Paused");
        add(9, -1, 0, "Player %d is in the menu.", dizzy_coop_paused_by());
        break;
    case PG_END: {
        time_text(run.final_frames, t, sizeof t);
        add(2, -1, 0, "Well done!");
        add(6, -1, 0, "Time\t%s", t);
        add(9, -1, 0, "Lives lost\t%u", run.deaths);
        add(12, -1, 0, "Loads\t%u", run.loads);
        add(15, -1, 0, "Items found\t%d of %d", found_count(), N_ITEMS);
        if (dizzy_rando_active()) { seed_text(dizzy_rando_seed(), sd, sizeof sd); add(18, -1, 0, "Seed\t%s %s", sd, T(k_prog_names[dizzy_enh_get(ENH_PROG) % 3])); }
        add(21, -1, L_RESUME, "Carry on");
        break;
    }
    }
}
static int line_index(int id) { for (int i = 0; i < s_nlines; i++) if (s_lines[i].id == id) return i; return -1; }
static void select_first(void) { s_sel = 0; for (int i = 0; i < s_nlines; i++) if (s_lines[i].id) { s_sel = s_lines[i].id; break; } }
static void draw_line(const Line *l, int hl)
{
    if (hl) s_hl_next = 0;
    const char *tab = strchr(l->text, '\t');
    if (!tab) { draw_text(l->col, l->row, l->text, hl); return; }
    char label[40]; snprintf(label, sizeof label, "%.*s", (int)(tab - l->text), l->text);
    draw_text(LABEL_COL, l->row, label, hl);
    draw_text(VALUE_END - (int)strlen(tab + 1), l->row, tab + 1, hl);
}
static int value_col(const Line *l)    /* first column of the value (or of the text) */
{
    const char *tab = strchr(l->text, '\t');
    if (tab) return VALUE_END - (int)strlen(tab + 1);
    int n = (int)strlen(l->text);
    return l->col < 0 ? (COLS - n) / 2 : l->col;
}
static void render(void)
{
    build();
    if (line_index(s_sel) < 0 || !s_sel) { select_first(); build(); }   /* (the hints follow the selection) */
    clear_text();
    for (int i = 0; i < s_nlines; i++) draw_line(&s_lines[i], s_lines[i].id && s_lines[i].id == s_sel);
    /* setting the seed: the line in the normal colour, the digit being set in red */
    int i = line_index(L_SEED);
    int ci = line_index(L_CODE);
    if (s_page == PG_RANDO && s_code_edit >= 0 && ci >= 0) {      /* the same for the code's letter */
        Line *l = &s_lines[ci];
        draw_line(l, 0);
        char one[2] = { s_code_val[s_code_edit], 0 };
        s_hl_next = 0;
        draw_text(value_col(l) + s_code_edit, l->row, one, 1);
    }
    if (s_page == PG_RANDO && s_seed_edit >= 0 && i >= 0) {
        Line *l = &s_lines[i];
        int n = (int)strlen(l->text);
        draw_line(l, 0);
        char one[2] = { l->text[n - SEED_DIGITS + s_seed_edit], 0 };
        s_hl_next = 0;
        draw_text(value_col(l) + s_seed_edit, l->row, one, 1);
    }
}
static void move_sel(int d)
{
    s_quit_ask = 0;
    int i = line_index(s_sel);
    for (int n = 0; n < s_nlines; n++) {
        i = (i + d + s_nlines) % s_nlines;
        if (s_lines[i].id) { s_sel = s_lines[i].id; return; }
    }
}
static void go(int page, int parent)
{
    s_page = page; s_parent = parent; s_dslot = -1; s_seed_edit = -1; s_quit_ask = 0; s_code_edit = -1; s_code_bad = 0;
    s_sel = page == PG_DIARY ? L_SLOT1 : 0;
    render();
}

/* ---- actions ---- */
static void write_meta(int slot)
{
    char p[1100]; diary_meta_path(slot, p, sizeof p);
    FILE *f = fopen(p, "w");
    if (f) { fprintf(f, "%u %d %u\n", shown_frames(), found_count(), dizzy_rando_seed()); fclose(f); }
}
static void back(void)
{
    if (s_page == PG_DIARY && s_dslot >= 0) {  /* stop choosing: back to the pages */
        s_sel = L_SLOT1 + s_dslot; s_dslot = -1;
        render();
        return;
    }
    if (s_page == PG_NEWGAME) return;          /* only Start leaves it */
    if (s_page == PG_VIDEO) {                  /* under Options, which goes back to its own parent */
        go(PG_OPTIONS, s_grand);
        s_sel = L_VIDEO;
        render();
        return;
    }
    if (s_parent) {                            /* sub-pages are one level deep */
        int from = s_page, p = s_parent;
        go(p, 0);
        s_sel = from == PG_ITEMS ? L_ITEMS : from == PG_DIARY ? (p == PG_NEWGAME ? L_CONTINUE : L_DIARY)
              : from == PG_RANDO ? L_RANDO_PAGE : L_OPTIONS;
        render();
    } else s_close = 1;
}
static void newgame_start(void)                /* the title, the story and the set-up follow */
{
    dizzy_enh_save_ini();
    s_close = 1;
}
static void activate(int id, int how)          /* how: 'C', 'L', 'R' */
{
    if (id != L_QUIT || how != 'C') s_quit_ask = 0;
    int lr = how == 'L' ? -1 : how == 'R' ? 1 : 0, d = lr ? lr : 1;
    switch (s_page) {
    case PG_PAUSE:
        if (lr) return;
        switch (id) {
        case L_RESUME:  s_close = 1; break;
        case L_DIARY:   s_diary_read_only = 0; go(PG_DIARY, PG_PAUSE); break;
        case L_OPTIONS: go(PG_OPTIONS, PG_PAUSE); break;
        case L_LEAVE:   fprintf(stderr, "[menu] player %d leaves\n", dizzy_coop_slot() + 1);
                        dizzy_coop_leave_self(); s_close = 1; break;
        case L_QUIT:    if (s_quit_ask) quit_game(); else { s_quit_ask = 1; render(); } break;
        }
        break;
    case PG_NEWGAME:
        if (lr) return;
        switch (id) {
        case L_START:      newgame_start(); break;
        case L_CONTINUE:   s_diary_read_only = 1; go(PG_DIARY, PG_NEWGAME); break;
        case L_OPTIONS:    go(PG_OPTIONS, PG_NEWGAME); break;
        case L_RANDO_PAGE: go(PG_RANDO, PG_NEWGAME); break;
        case L_QUIT:       if (s_quit_ask) quit_game(); else { s_quit_ask = 1; render(); } break;
        }
        break;
    case PG_OPTIONS:
        if (id == L_VIDEO) { if (!lr) { s_grand = s_parent; go(PG_VIDEO, PG_OPTIONS); } return; }
        switch (id) {
        case L_RUN:     dizzy_enh_set(ENH_RUN, !dizzy_enh_get(ENH_RUN)); break;
        case L_PLAYERS: players_set((players_in() - 1 + 4 + d) % 4 + 1); break;
        case L_LIVES:   dizzy_enh_set(ENH_LIVES, (dizzy_enh_get(ENH_LIVES) + LIVES_UNLIMITED + 1 + d) % (LIVES_UNLIMITED + 1)); break;
        case L_DIFF:    dizzy_enh_set(ENH_DIFF, (dizzy_enh_get(ENH_DIFF) + 3 + d) % 3); break;
        case L_LAYOUT:  dizzy_enh_set(ENH_LAYOUT, !dizzy_enh_get(ENH_LAYOUT)); break;
        case L_VOLUME: {
            extern const char *exe_relative(const char *);
            int v = g_app_config.volume + 10 * d;
            g_app_config.volume = v < 0 ? 0 : v > 100 ? 100 : v;
            audio_set_master_volume(g_app_config.volume);
            app_config_save(exe_relative("settings.ini"));
            break;
        }
        }
        dizzy_enh_save_ini();
        render();
        break;
    case PG_VIDEO:
        switch (id) {
        case L_WS:      s_ws_shown = runner_ws_set_user(!ws_on()); break;
        case L_DMODE: case L_DRES: case L_DSCALE: case L_DCOLOUR: case L_DCURVED: {
            int item = id - L_DMODE;
            runner_display_set(item, runner_display_get(item) + d);
            break;
        }
        }
        dizzy_enh_save_ini();
        render();
        break;
    case PG_RANDO:
        switch (id) {
        case L_RANDO:  dizzy_enh_set(ENH_RANDO, !dizzy_enh_get(ENH_RANDO)); break;
        case L_SEED:
            if (!lr) {                              /* set it digit by digit */
                unsigned long v = dizzy_enh_seed();
                s_seed_edit_val = v == SEED_ZERO ? 0 : v ? v % SEED_ZERO : dizzy_rando_random_seed() % SEED_ZERO;
                s_seed_edit = 0;
            } else dizzy_enh_set_seed(dizzy_enh_seed() ? 0 : dizzy_rando_random_seed());   /* random <-> set */
            break;
        case L_PROG:   dizzy_enh_set(ENH_PROG, (dizzy_enh_get(ENH_PROG) + 3 + d) % 3); break;
        case L_RSTART: dizzy_enh_set(ENH_RSTART, !dizzy_enh_get(ENH_RSTART)); break;
        case L_STARS:  dizzy_enh_set(ENH_STARS, (dizzy_enh_get(ENH_STARS) + 6 + d) % 6); break;
        case L_CODE:
            if (how == 'C') {             /* enter a code: start from this set-up's, or AAAAAAA */
                unsigned long sv = dizzy_enh_seed();
                if (!sv || !dizzy_rando_code_make((uint32_t)(sv == SEED_ZERO ? 0 : sv), dizzy_enh_get(ENH_PROG), dizzy_enh_get(ENH_RSTART), dizzy_enh_get(ENH_STARS), s_code_val))
                    snprintf(s_code_val, sizeof s_code_val, "AAAAAAA");
                s_code_edit = 0; s_code_bad = 0;
            }
            break;
        }
        dizzy_enh_save_ini();
        render();
        break;
    case PG_DIARY:
        if (lr) return;
        if (id >= L_SLOT1 && id <= L_SLOT3) {
            int slot = id - L_SLOT1;
            if (s_diary_read_only && !diary_has(slot)) return;
            s_dslot = slot; s_sel = 0;
            render();
        } else if (id == L_DWRITE) {
            s_pending_save = s_dslot; write_meta(s_dslot);
            fprintf(stderr, "[menu] diary: write page %d\n", s_dslot + 1);
            s_dslot = -1; s_close = 1;
        } else if (id == L_DREAD) {
            s_pending_load = s_dslot;
            fprintf(stderr, "[menu] diary: read page %d\n", s_dslot + 1);
            s_dslot = -1; s_close = 1;
        }
        break;
    case PG_END:
        if (!lr) s_close = 1;
        break;
    }
}
/* the share code being entered: Left/Right pick a letter, Up/Down change it, C applies it (when
 * it is a valid one), B gives up */
static int code_edit_input(uint8_t e)
{
    if (s_code_edit < 0) return 0;
    if (e & PAD_LEFT && s_code_edit > 0) s_code_edit--;
    if (e & PAD_RIGHT && s_code_edit < 6) s_code_edit++;
    if (e & PAD_UP)   s_code_val[s_code_edit] = (char)('A' + (s_code_val[s_code_edit] - 'A' + 1) % 26);
    if (e & PAD_DOWN) s_code_val[s_code_edit] = (char)('A' + (s_code_val[s_code_edit] - 'A' + 25) % 26);
    if (e & PAD_C) {
        uint32_t seed; int mode, rs, stars;
        if (dizzy_rando_code_read(s_code_val, &seed, &mode, &rs, &stars)) {
            dizzy_enh_set(ENH_RANDO, 1);
            dizzy_enh_set(ENH_PROG, mode);
            dizzy_enh_set(ENH_RSTART, rs);
            dizzy_enh_set(ENH_STARS, stars);
            dizzy_enh_set_seed(seed);
            dizzy_enh_save_ini();
            s_code_bad = 0;
        } else s_code_bad = 1;
        s_code_edit = -1;
    } else if (e & PAD_B) s_code_edit = -1;
    render();
    return 1;
}
/* the seed being set: Left/Right pick a digit, Up/Down change it, C or B is done */
static int seed_edit_input(uint8_t e)
{
    if (s_seed_edit < 0) return 0;
    unsigned long p = 1; for (int i = 0; i < SEED_DIGITS - 1 - s_seed_edit; i++) p *= 10;
    int dgt = (int)(s_seed_edit_val / p % 10);
    if (e & PAD_LEFT && s_seed_edit > 0) s_seed_edit--;
    if (e & PAD_RIGHT && s_seed_edit < SEED_DIGITS - 1) s_seed_edit++;
    if (e & (PAD_UP | PAD_DOWN))
        s_seed_edit_val = s_seed_edit_val - (unsigned long)dgt * p + (unsigned long)((dgt + (e & PAD_UP ? 1 : 9)) % 10) * p;
    if (e & (PAD_C | PAD_B)) {
        dizzy_enh_set_seed(s_seed_edit_val ? s_seed_edit_val : SEED_ZERO);
        dizzy_enh_save_ini();
        s_seed_edit = -1;
    }
    render();
    return 1;
}

/* Start: in the pause menu (any page under it) it unpauses; on the new-game
 * page it starts; elsewhere it goes back. */
static void start_pressed(void)
{
    if (s_page == PG_PAUSE || s_parent == PG_PAUSE || (s_page == PG_VIDEO && s_grand == PG_PAUSE)) s_close = 1;
    else if (s_page == PG_NEWGAME) newgame_start();
    else back();
}

/* Pad on a page, once per frame ($5398). Returns the pad value the game sees. */
static uint8_t page_pad(uint8_t pad)
{
    uint8_t e = (uint8_t)(pad & ~s_prev_pad);
    s_prev_pad = pad;
    if (e && getenv("DIZZY_MENU_TRACE")) fprintf(stderr, "[menu] f%llu page %d press %02X sel %d\n", (unsigned long long)g_frame_count, s_page, e, s_sel);
    /* Up/Down repeat while held */
    int dir = pad & (PAD_UP | PAD_DOWN);
    if (dir && dir == s_hold_dir) { if (++s_hold > 20 && s_hold % 6 == 0) e |= (uint8_t)dir; }
    else { s_hold = 0; s_hold_dir = dir; }
    if (s_close) { s_close = 0; s_page_on = 0; return PAD_A; }
    if (code_edit_input(e)) return 0;
    if (seed_edit_input(e)) return 0;
    if (s_page == PG_HELD) {                       /* until the player in the menu closes it */
        if (!dizzy_coop_paused_by()) s_close = 1;
    } else if (s_page == PG_ITEMS) {
        int pages = (N_ITEMS + 15) / 16;
        if (e & PAD_LEFT)  { s_items_page = (s_items_page + pages - 1) % pages; render(); }
        if (e & PAD_RIGHT) { s_items_page = (s_items_page + 1) % pages; render(); }
        if (e & PAD_B) back();
        if (e & PAD_START) start_pressed();
    } else {
        if (e & PAD_UP)    { move_sel(-1); render(); }
        if (e & PAD_DOWN)  { move_sel(1); render(); }
        if (e & PAD_LEFT)  activate(s_sel, 'L');
        if (e & PAD_RIGHT) activate(s_sel, 'R');
        if (e & PAD_C)     activate(s_sel, 'C');
        if (e & PAD_B)     back();
        if (e & PAD_START) start_pressed();
    }
    if (s_close) { s_close = 0; s_page_on = 0; return PAD_A; }
    return 0;
}

/* Open a page from the game fiber: the inventory screen in page mode. */
static void open_page(int page)
{
    s_page = page; s_parent = 0; s_dslot = -1; s_seed_edit = -1; s_close = 0; s_ws_shown = -1; s_quit_ask = 0; s_code_edit = -1; s_code_bad = 0;
    uint8_t pad = glue_peek8(R_PAD);
    s_prev_pad = 0xFF;                       /* buttons held now are not presses */
    glue_poke8(R_PAD, PAD_A);                /* $52C0 opens on A */
    int shown_before = s_page_on;
    recomp_call_addr(0x0052C0u);
    glue_poke8(R_PAD, pad);
    if (getenv("DIZZY_MENU_TRACE")) fprintf(stderr, "[menu] f%llu page %d %s (dying %d busy %d %d %d %d)\n", (unsigned long long)g_frame_count, page,
        s_page_seen ? "shown" : "refused", glue_peek16(R_DYING), glue_peek8(0xFFFF82C2u), glue_peek16(0xFFFF80CEu),
        glue_peek16(0xFFFF80D0u), glue_peek16(0xFFFF80ACu));
    (void)shown_before; s_page_seen = 0;
    s_page = PG_NONE; s_page_on = 0;
}

int dizzy_menu_page_open(void) { return s_page_on; }

/* dev/tests: DIZZY_PAGES=0 keeps the original flow (no new-game page, the game's own pause) */
static int pages_on(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("DIZZY_PAGES"); on = !(e && *e == '0'); }
    return on;
}

/* ---- hooks ---- */
static int s_pause_mine;            /* co-op: this player has the shared pause page */
static int s_inv_prev;              /* inventory (no page): last pad, for B presses */
int dizzy_menu_hook(uint32_t pc)
{
    switch (pc) {
    case 0x01231Eu: {                         /* pause: Start opens the pause page instead */
        if (!pages_on()) return 0;
        if (dizzy_coop_paused_by()) { open_page(PG_HELD); return 1; }   /* co-op: paused by someone else */
        int need = glue_peek16(R_REGION) == 0x3C ? 0x5A : 0x4B;
        int deb = glue_peek16(R_PAUSE_DEB);
        if (deb < need) { glue_poke16(R_PAUSE_DEB, (uint16_t)(deb + 1)); return 1; }
        if (!(glue_peek8(R_PAD) & PAD_START)) return 1;
        if (dizzy_coop_pause_claim()) { s_pause_mine = 1; open_page(PG_PAUSE); s_pause_mine = 0; dizzy_coop_pause_release(); }
        else open_page(PG_HELD);
        glue_poke16(R_PAUSE_DEB, 0);
        return 1;
    }
    case 0x0056D2u:                           /* inventory: font loaded; sprite set next */
        reserve_tiles();
        s_inv_prev = 0xFF;
        if (getenv("DIZZY_MENU_TRACE")) fprintf(stderr, "[menu] f%llu inventory opens, page %d\n", (unsigned long long)g_frame_count, s_page);
        if (s_page) {
            s_page_on = 1; s_page_seen = 1;
            plain_parchment();
            pregame_centre();
            int p = s_page; s_page = PG_NONE; go(p, 0);
        }
        return 0;
    case 0x005772u:                           /* item icons (no hint line on the inventory: it
                                                 overlapped the picture, removed 2026-12-07) */
        if (s_page_on) return 1;
        return 0;
    case 0x0057BAu: case 0x005532u:           /* plates, description */
        return s_page_on;
    case 0x005398u: {                         /* inventory pad check */
        pregame_centre();
        uint8_t pad = glue_peek8(R_PAD);
        if (s_page_on) { glue_poke8(R_PAD, page_pad(pad)); return 0; }
        uint8_t e = (uint8_t)(pad & ~s_inv_prev);
        s_inv_prev = pad;
        if ((e & PAD_B) && !(pad & (PAD_A | PAD_C)) && !dizzy_rando_inv_asking()) {
            s_page_on = 1; s_items_page = 0; s_prev_pad = pad;
            plain_parchment(); go(PG_ITEMS, 0);
            glue_poke8(R_PAD, 0);
        }
        return 0;
    }
    case 0x0053B6u:                           /* the inventory closes */
        if (getenv("DIZZY_MENU_TRACE")) fprintf(stderr, "[menu] f%llu inventory closes\n", (unsigned long long)g_frame_count);
        s_page_on = 0; s_page = PG_NONE;
        if (s_pause_mine) { s_pause_mine = 0; dizzy_coop_pause_release(); }   /* the others go on as this fades out */
        if (s_pregame) s_pregame = 2;   /* before a game: no room to rebuild (see $FBE below) */
        return 0;
    case 0x000DB6u:                           /* new game */
        if (getenv("DIZZY_MENU_TRACE")) fprintf(stderr, "[menu] new game (page %d)\n", dizzy_enh_get(ENH_MENU));
        memset(&run, 0, sizeof run);
        run.running = 1;
        if (dizzy_coop_role() == 1) dizzy_coop_run_reset(run.found);
        return 0;
    case 0x000FBEu: case 0x000E78u: case 0x00335Au: case 0x001EACu:
        /* the close rebuilds the room ($53D8-$53E4: load, draw, objects, first frame). Before a
           game the room number is whatever the boot left (the load hangs) and the title draws
           its own screen next, so the rebuild is skipped */
        return s_pregame == 2;
    case 0x00480Eu:                           /* HUD sprites (the inventory loop draws them): none
                                                 before a game */
        return s_pregame != 0;
    case 0x00088Au:                           /* fade in: not after a page closed before a game
                                                 (that would show the rebuilt room before the title) */
        if (s_pregame != 2) return 0;
        s_pregame = 0;
        return 1;
    case 0x014506u:                           /* the title (after the language choice at boot, or a
                                                 game over): the new-game page comes first, so its
                                                 settings apply to the set-up that follows */
        if (dizzy_enh_get(ENH_MENU) && dizzy_coop_role() != 2 && pages_on()) {
            /* $52C0 refuses while these "busy" words are set; before the first game they
               hold whatever the boot left (the new game clears them at $C0A) */
            static const uint32_t busy[] = { 0xFFFF80B6u, 0xFFFF80CEu, 0xFFFF80D0u, 0xFFFF80ACu };
            uint16_t keep[4]; uint8_t keep_b = glue_peek8(0xFFFF82C2u);
            for (int k = 0; k < 4; k++) { keep[k] = glue_peek16(busy[k]); glue_poke16(busy[k], 0); }
            glue_poke8(0xFFFF82C2u, 0);
            s_pregame = 1; open_page(PG_NEWGAME); s_pregame = 0;   /* (the close's fade in clears it first) */
            for (int k = 0; k < 4; k++) glue_poke16(busy[k], keep[k]);
            glue_poke8(0xFFFF82C2u, keep_b);
        }
        return 0;
    case 0x0098BAu:                           /* the ending starts */
        if (run.running && !run.finished) {
            run.final_frames = shown_frames(); run.finished = 1;
            char t[32]; time_text(run.final_frames, t, sizeof t);
            fprintf(stderr, "[menu] the end: time %s, lives lost %u, loads %u, items %d\n", t, run.deaths, run.loads, found_count());
            char p[1100]; dizzy_enh_user_path("runs.txt", p, sizeof p);
            FILE *f = fopen(p, "a");
            if (f) {
                time_t now = time(NULL); char d[32]; strftime(d, sizeof d, "%Y-%m-%d %H:%M", localtime(&now));
                fprintf(f, "%s  time %s  lives lost %u  loads %u  items %d/%d  seed %u  progression %s  players %d\n",
                        d, t, run.deaths, run.loads, found_count(), N_ITEMS, dizzy_rando_seed(),
                        T(k_prog_names[dizzy_enh_get(ENH_PROG) % 3]), 1 + (dizzy_coop_player_state(2) == 1) +
                        (dizzy_coop_player_state(3) == 1) + (dizzy_coop_player_state(4) == 1));
                fclose(f);
            }
            open_page(PG_END);
        }
        return 0;
    }
    return 0;
}

/* ---- between ticks ---- */
void dizzy_menu_frame_pre(void)
{
    if (s_pending_save >= 0 && !s_page_on) {
        char p[64]; diary_path(s_pending_save, p, sizeof p);
        runner_save_state_file(p);
        s_pending_save = -1;
    }
    if (s_pending_load >= 0 && !s_page_on) {
        char p[64]; diary_path(s_pending_load, p, sizeof p);
        s_pending_load = -1;
        runner_load_state_file(p);
        return;
    }
    if (!run.running) return;
    if (!run.finished && !s_page_on) run.frames++;
    if (dizzy_coop_role() == 1) dizzy_coop_run_frames(run.finished ? run.final_frames : run.frames);   /* for the partners */
    int dying = glue_peek16(R_DYING) != 0;
    if (dying && !run.was_dying) run.deaths++;
    run.was_dying = (uint8_t)dying;
    for (int i = 0; i < 4; i++) {
        uint16_t r = glue_peek16(R_SLOTS + 2u * (uint32_t)i);
        if (r < 64) run.found[r >> 5] |= 1u << (r & 31);
    }
    dizzy_coop_share_found(run.found);
}

/* ---- save state ---- */
size_t dizzy_menu_state_size(void) { return sizeof run; }
void dizzy_menu_state_save(void *dst) { memcpy(dst, &run, sizeof run); }
void dizzy_menu_state_load(const void *src, int count_load)
{
    memcpy(&run, src, sizeof run);
    if (count_load && run.running && !run.finished) run.loads++;
    if (dizzy_coop_role() == 1) dizzy_coop_run_reset(run.found);   /* the loaded timeline's finds */
}
void dizzy_menu_state_reset(void) { memset(&run, 0, sizeof run); }
