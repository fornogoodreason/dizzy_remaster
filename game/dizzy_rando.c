/*
 * dizzy_rando.c — item randomizer v2.
 *
 * A new game generates its placement here (dizzy_rando_gen.c: tools/rando/gen.py's assumed
 * fill, beatable and no-trap checks, on the world model that tools/rando/emit_world.py writes
 * to dizzy_rando_world.h). A seed is any number 1..4294967295; the same seed and start mode
 * always give the same game (in Python too: tools/rando/parity.py). seed = 0 draws a new one
 * per game from host entropy, which feedback recordings keep (dizzy_rando_feedback_context).
 *
 * Hooks (game.toml sites):
 *   $2A2A  item records copied to RAM at a new game: move the shuffled records to their
 *          spots ($FFAC62 + 16 * record: room, x, y).
 *   $4C0   new game, after $4BA set the start room: start position, locked hut (door 0),
 *          stars: none (`$82FA` all collected, stars left 0, star pickups hidden), or the
 *          ones picked for the seed (the stars option; see pick_stars).
 *   $9C70  Dizzy's door key handler: also opens the hut from outside (room 1, door 0's
 *          rectangle $276A), which the original never needs.
 *   $1F32  room sprite-set loader end: in room 1, also load the door frames (room 2's set).
 *   $5E72  room 1's routine: draws the hut door object (closed, opening) outside.
 *   $5930  a message box opens (d0 = message id): noted for $58CC.
 *   $58CC  the message's text is drawn: the randomizer's own text replaces it (rando_text).
 * RETURN HOME (options panel) teleports Dizzy to the seed's start point; the generator
 * counts on it (no one-way drop can strand the player). The timed controls tip (message 21)
 * is switched off ($8309) in randomizer games.
 *
 *   [enhancements]
 *   randomizer = 1
 *   seed = 0          ; 0 = a new random seed every new game; 1..4294967295 = that seed
 *   random_start = 0  ; 1 = start at a random place (fixed per seed)
 *   progression = 0   ; 0 random, 1 quick, 2 deep (how far the needed items are spread)
 */
#include "dizzy_rando.h"
#include "dizzy_menu.h"

#include "genesis_runtime.h"
#include "genesis_host_mem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dizzy_coop.h"
#include "dizzy_rando_gen.h"

#include <time.h>

void dizzy_enh_teleport(int r, int x, int y);

static int      s_enabled, s_random_start, s_mode, s_stars_cfg;   /* stars: 0..5 = off, 50..250 */
static uint32_t s_seed_cfg;
static int      s_home_req;

/* Saved with the game state (dizzy_spec.c): what the running game was started with. */
static struct {
    uint16_t seed16;        /* the 2026-11-30 layout's seed (table index); now the low 16 bits */
    uint8_t  random_start;
    uint8_t  start;         /* k_rw_start index */
    uint8_t  door_def;      /* room 1: first sprite def of the appended hut door frames, 0 = none */
    uint8_t  mode;          /* progression mode, RANDO_* (0 in older saves = random) */
    uint8_t  stars;         /* stars in the game, in fifties: 0 = none (older saves), 5 = all 250 */
    uint8_t  pad[1];
    uint32_t seed;          /* 1..4294967295; 0 = the running game is not randomized */
} st;
static RandoResult s_res;   /* the last generated seed (spoiler) */

/* Random seeds: host entropy, drawn once per process; a feedback recording stores it, so its
 * playback draws the same seeds. */
static uint64_t s_entropy;
static int      s_entropy_set;
static uint32_t s_new_games;

static uint64_t mix64(uint64_t z)
{
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static uint64_t entropy(void)
{
    if (!s_entropy_set) {
        struct timespec ts;
        timespec_get(&ts, TIME_UTC);
        s_entropy = mix64((uint64_t)ts.tv_sec * 1000000007ull ^ (uint64_t)ts.tv_nsec ^
                          (uint64_t)(uintptr_t)&ts);
        s_entropy_set = 1;
    }
    return s_entropy;
}
uint32_t dizzy_rando_random_seed(void)
{
    uint32_t v;
    /* six digits, so the seed is easy to write down and to set on the randomizer page */
    do v = (uint32_t)(mix64(entropy() + 0x9E3779B97F4A7C15ull * ++s_new_games) % 1000000u); while (!v);
    return v;
}
size_t dizzy_rando_feedback_context(void *data, size_t size, int load)
{
    if (!data) return sizeof s_entropy;
    if (size != sizeof s_entropy) return 0;
    if (load) { memcpy(&s_entropy, data, sizeof s_entropy); s_entropy_set = 1; s_new_games = 0; }
    else { uint64_t e = entropy(); memcpy(data, &e, sizeof e); }
    return sizeof s_entropy;
}

#define R_ROOM      0xFFFF80C2u
#define R_X         0xFFFF8086u
#define R_Y         0xFFFF808Au
#define R_LOCKS     0xFFFF9F3Cu        /* door lock bits, bit 7 of byte 0 = door 0 */
#define R_DOOR0_OBJ 0xFFFF9EACu        /* Dizzy's hut door picture: 2 = open */
#define R_HUT_OPEN  0xFFFF82FCu        /* hut door opened (also ends the hut intro) */
#define R_ALLSTARS  0xFFFF82FAu        /* all stars collected: removes the room 49 barrier */
#define R_STARSLEFT 0xFFFF8112u
#define R_SCORE     0xFFFF8144u
#define R_PICKUPS   0xFFFFA31Au        /* collected-pickup bitmap: bit id&7 of byte id>>3 */
#define RECORDS     0xFFFFAC62u
#define R_TIP_OFF   0xFFFF8309u        /* stops the timed controls tip ($59B0, message 21) */
#define R_MSG_ENTRY 0xFFFF829Au        /* current message's table entry ($5930) */
#define MSG_BANK    0xFFFF6000u        /* the unpacked text bank of the open message */

/* ---- message text ----
 * A message's text block in the bank: x0, x1, y (words), then ASCII to a 0 byte; a second 0
 * ends the message. $FF ends a line; a longer line is cut at x1 - x0 characters ($55BE), and
 * each line is centred. The game does not wrap words, so message_text does, at the
 * original block's width. Plain ASCII only (the font is char - $20); '\n' forces a break. */
static int s_msg_id;

/* ---- hints ----
 * Ten per seed, two per character: Grand Dizzy, Dylan, Dozy, Denzil (one before their
 * problem is solved, one when it is solved and after), Dora (as the frog, and after the
 * kiss). Kinds: where a needed item is (deeper ones first), an area with nothing needed,
 * an area that holds something needed. Fixed by the seed; rebuilt from it after a load and
 * in co-op partners (ensure_result). */
enum { H_LOC, H_BARREN, H_WAY };
typedef struct { uint8_t kind, item, area; } Hint;
#define N_HINTS 10
static Hint     s_hint[N_HINTS];
static int      s_nhint;
static uint32_t s_res_seed;
static int      s_res_rs = -1, s_res_mode = -1;

/* The stars of the running game: which of the 250 stay (by the seed, only where the finished
 * game can collect them; the sub-games' own stars are in the draw like any other) and so how
 * many the goal asks for. */
static uint8_t s_star_keep[RW_STAR_IDS];
static int     s_star_total, s_star_sub, s_res_stars = -1;
static void pick_stars(void)
{
    s_star_total = s_star_sub = 0;
    s_res_stars = st.stars;
    if (!st.stars) { rando_set_star_goal(NULL); return; }
    s_star_total = rando_pick_stars(&s_res, st.seed, st.stars >= 5 ? RW_STAR_IDS : st.stars * 50, s_star_keep);
    for (int i = 0; i < RW_STAR_IDS; i++) if (s_star_keep[i] && k_rw_star_id[i] >= 994) s_star_sub++;   /* (sub-game ids) */
    rando_set_star_goal(s_star_keep);
}
static int ensure_result(void)
{
    if (!st.seed) return 0;
    if (s_res_seed == st.seed && s_res_rs == st.random_start && s_res_mode == st.mode && s_res_stars == st.stars) return 1;
    if (!rando_generate(st.seed, st.random_start, st.mode, &s_res)) return 0;
    s_res_seed = st.seed;
    s_res_rs = st.random_start;
    s_res_mode = st.mode;
    pick_stars();
    s_nhint = -1;
    return 1;
}

static uint64_t s_hrng;
static uint32_t hrng_below(uint32_t n) { s_hrng += 0x9E3779B97F4A7C15ull; return (uint32_t)(mix64(s_hrng) % n); }
static void hshuffle(uint8_t *a, int n)
{
    for (int i = n - 1; i > 0; i--) { int j = (int)hrng_below((uint32_t)i + 1); uint8_t t = a[i]; a[i] = a[j]; a[j] = t; }
}

static void make_hints(void)
{
    if (s_nhint >= 0) return;
    s_nhint = 0;
    s_hrng = mix64(((uint64_t)st.seed << 3 | (uint64_t)st.mode << 1 | st.random_start) ^ 0x48494E5453ull);
    uint8_t needed[RW_POOL], nlist[RW_POOL], used_area[RW_AREAS] = {0};
    int nn = 0, need_in[RW_AREAS] = {0}, spots_in[RW_AREAS] = {0};
    rando_needed_flags(&s_res, needed);
    for (int i = 0; i < RW_POOL; i++) {
        spots_in[k_rw_spot_area[i]]++;
        if (needed[i]) { nlist[nn++] = (uint8_t)i; need_in[k_rw_spot_area[i]]++; }
    }
    hshuffle(nlist, nn);
    Hint h[N_HINTS];
    int n = 0;
    /* where needed items are: each time one of the 3 deepest left */
    for (int k = 0; k < 5 && nn; k++) {
        for (int a = 1; a < nn; a++)                   /* insertion sort, deepest first */
            for (int b = a; b > 0 && s_res.sphere[nlist[b]] > s_res.sphere[nlist[b - 1]]; b--) {
                uint8_t t = nlist[b]; nlist[b] = nlist[b - 1]; nlist[b - 1] = t;
            }
        int j = (int)hrng_below((uint32_t)(nn < 3 ? nn : 3));
        int sp = nlist[j];
        h[n++] = (Hint){H_LOC, s_res.item[sp], k_rw_spot_area[sp]};
        used_area[k_rw_spot_area[sp]] = 1;
        memmove(nlist + j, nlist + j + 1, (size_t)(nn - j - 1));
        nn--;
    }
    uint8_t areas[RW_AREAS];
    int na = 0;
    for (int a = 0; a < RW_AREAS; a++)
        if (spots_in[a] && !need_in[a] && a != RW_GOAL_AREA) areas[na++] = (uint8_t)a;
    hshuffle(areas, na);
    for (int k = 0; k < 3 && k < na; k++) h[n++] = (Hint){H_BARREN, 0, areas[k]};
    na = 0;
    for (int a = 0; a < RW_AREAS; a++) if (need_in[a] && !used_area[a]) areas[na++] = (uint8_t)a;
    hshuffle(areas, na);
    for (int k = 0; k < 2 && k < na; k++) h[n++] = (Hint){H_WAY, 0, areas[k]};
    while (n < N_HINTS && nn) {                        /* not enough areas: more item hints */
        int j = (int)hrng_below((uint32_t)nn), sp = nlist[j];
        h[n++] = (Hint){H_LOC, s_res.item[sp], k_rw_spot_area[sp]};
        memmove(nlist + j, nlist + j + 1, (size_t)(nn - j - 1));
        nn--;
    }
    uint8_t order[N_HINTS];
    for (int i = 0; i < n; i++) order[i] = (uint8_t)i;
    hshuffle(order, n);
    for (int i = 0; i < n; i++) s_hint[i] = h[order[i]];
    s_nhint = n;
}

#include "dizzy_lang_rando.h"
/* the game's language for our texts: 0 = English, 1-4 = k_tr_* index + 1 */
static int text_lang(void) { unsigned l = glue_peek16(0xFFFF801Eu); return l >= 1 && l <= 4 ? (int)l : 0; }
static void hint_core(const Hint *h, char *out, size_t size)
{
    int lang = text_lang();
    if (lang && (h->kind != H_LOC || k_tr_item[lang - 1][h->item])) {
        const char *ar = k_tr_area[lang - 1][h->area];
        if (h->kind == H_LOC) snprintf(out, size, k_tr_hint[lang - 1][0], k_tr_item[lang - 1][h->item], ar);
        else snprintf(out, size, k_tr_hint[lang - 1][h->kind == H_BARREN ? 1 : 2], ar);
        return;
    }
    /* the font has no '"' or ':' (they draw as an apostrophe and a blank) */
    const char *area = k_rw_area_name[h->area], *prep = k_rw_area_prep[h->area];
    switch (h->kind) {
    case H_LOC:    snprintf(out, size, "I heard %s %s somewhere %s %s.", k_rw_hint_name[h->item],
                            k_rw_hint_plural[h->item] ? "are" : "is", prep, area); break;
    case H_BARREN: snprintf(out, size, "Don't waste your time %s %s. Nothing you need is there.", prep, area); break;
    default:       snprintf(out, size, "Something you really need is hidden %s %s.", prep, area); break;
    }
}

/* message id -> (hint slot, the line in full, the short line when the full one does not fit) */
static const struct { uint8_t id, slot; const char *full, *brief; } k_lines[] = {
    { 1, 0, "Grand Dizzy wheezes from his sickbed.", "" },
    { 2, 1, "The medicine works! Grand Dizzy gives you the golden egg.", "You get the golden egg." },
    { 3, 1, "Grand Dizzy strokes his beard.", "" },
    { 4, 2, "Dylan sighs, still chasing Pogie.", "" },
    { 5, 3, "Groovy! Dylan gives you the pigmy cow.", "You get the pigmy cow." },
    { 6, 3, "Dylan smiles peacefully.", "" },
    { 7, 4, "Dozy mumbles in his sleep.", "" },
    { 8, 5, "The cymbals wake Dozy! He gives you his rug.", "You get the rug." },
    { 9, 5, "Dozy yawns.", "" },
    { 10, 6, "Denzil shivers inside the ice.", "" },
    { 11, 7, "Denzil is free! He gives you his flippers.", "You get the flippers." },
    { 12, 7, "Denzil grins.", "" },
    { 15, 8, "The frog croaks. It's Dora!", "" },
    { 16, 9, "Dora is herself again! The prince gives you his crossbow.", "You get the crossbow." },
};

/* variant 0 = the full line, 1 = the short one; NULL = keep the game's own text */
static const char *rando_text(int id, int variant)
{
    static char buf[600];
    int lang = text_lang();
    if (id == 17 && lang) {
        if (variant) return NULL;
        dizzy_menu_encode(k_tr_story[lang - 1], buf, sizeof buf);
        return buf;
    }
    if (id == 17)       /* the opening story */
        return variant ? NULL :
               "Zaks has cast his most mischievous spell yet! With a crack of purple lightning, "
               "everything in the land was scattered and jumbled up. Nothing is where it ought "
               "to be, and even Dizzy's own door key has vanished. Dizzy must search every corner "
               "of the world to find what he needs and rescue Daisy!";
    for (size_t k = 0; k < sizeof k_lines / sizeof k_lines[0]; k++) {
        if (k_lines[k].id != id) continue;
        if (variant > 1 || !ensure_result()) return NULL;
        make_hints();
        if (k_lines[k].slot >= s_nhint) return NULL;
        char core[200];
        hint_core(&s_hint[k_lines[k].slot], core, sizeof core);
        const char *intro = lang ? k_tr_line[lang - 1][k][variant ? 1 : 0] : variant ? k_lines[k].brief : k_lines[k].full;
        char utf[500];
        snprintf(utf, sizeof utf, "%s%s%s", intro, *intro ? " " : "", core);
        dizzy_menu_encode(utf, buf, sizeof buf);
        return buf;
    }
    return NULL;
}

/* Greedy word wrap at `width` columns: writes to out (if not NULL), returns the line count. */
static int wrap(const char *t, int width, uint8_t *out, size_t size)
{
    size_t a = 0;
    int col = 0, lines = 1;
#define PUT(c) do { if (out && a + 2 < size) out[a] = (uint8_t)(c); a++; } while (0)
    while (*t) {
        if (*t == '\n') { PUT(0xFF); col = 0; lines++; t++; continue; }
        if (*t == ' ') { t++; continue; }
        int n = 0;
        while (t[n] && t[n] != ' ' && t[n] != '\n') n++;
        if (col && col + 1 + n > width) { PUT(0xFF); col = 0; lines++; }
        if (col) { PUT(' '); col++; }
        for (int i = 0; i < n; i++) PUT(t[i]);
        col += n;
        t += n;
    }
    PUT(0); PUT(0);
#undef PUT
    return lines;
}

#define MSG_MAX_LINES 9           /* the character boxes hold 9 lines next to the portrait */
static void message_text(void)
{
    uint32_t entry = glue_peek32(R_MSG_ENTRY);
    uint16_t idx = glue_peek16(entry + 8);
    uint32_t blk = MSG_BANK + glue_peek16(MSG_BANK + 2u * idx);
    int width = (int16_t)glue_peek16(blk + 2) - (int16_t)glue_peek16(blk);
    if (width < 8) width = 8;
    const char *t = NULL;
    for (int v = 0; v < 2; v++) {
        const char *c = rando_text(s_msg_id, v);
        if (!c) break;
        t = c;
        if (wrap(c, width, NULL, 0) <= MSG_MAX_LINES) break;
    }
    if (!t) return;
    static uint8_t out[512];
    wrap(t, width, out, sizeof out);
    for (size_t i = 0; i < sizeof out; i++) {   /* keep x0, x1, y; text ends with two 0s */
        glue_poke8(blk + 6 + (uint32_t)i, out[i]);
        if (i && !out[i] && !out[i - 1]) break;
    }
}

static const char *mode_name(int mode)
{
    return mode == RANDO_QUICK ? "quick" : mode == RANDO_DEEP ? "deep" : "random";
}

static void write_spoiler(void)
{
    extern const char *exe_relative(const char *);
    FILE *f = fopen(exe_relative("rando_spoiler.txt"), "w");
    if (!f) return;
    const uint8_t *items = s_res.item;
    const int8_t *sph = s_res.sphere;
    char goal_stars[96] = "no stars";
    if (s_star_total > 0) {
        snprintf(goal_stars, sizeof goal_stars, "with %d stars: %d in the rooms, %d in the mine cart and bubbles sub-games", s_star_total, s_star_total - s_star_sub, s_star_sub);
    }
    { char code[8]; dizzy_rando_running_code(code); if (code[0]) fprintf(f, "Share code: %s\n", code); }
    fprintf(f, "Fantastic Dizzy randomizer, seed %u%s, %s progression\nStart: %s\n"
               "Goal: the end of Zaks' castle (%s). Dizzy's hut is locked: his door key is\n"
               "somewhere in the world and opens it from outside.\n"
               "Dragon: carry the golden egg in and leave it there; carrying either egg out makes\n"
               "the dragon attack.\n"
               "RETURN HOME (options) is in logic: a one-way drop may be the way on, and\n"
               "RETURN HOME the way back.\n\n"
               "Sphere = how many rounds of collecting it takes to reach the item (0 = at once).\n\n",
            st.seed, st.random_start ? " (random start)" : "", mode_name(st.mode), k_rw_start[st.start].name, goal_stars);
    int maxs = 0;
    for (int i = 0; i < RW_POOL; i++) if (sph[i] > maxs) maxs = sph[i];
    for (int s = -1; s <= maxs; s++) {
        int any = 0;
        for (int i = 0; i < RW_POOL; i++) {
            if (sph[i] != s) continue;
            if (!any) { fprintf(f, s < 0 ? "Not needed, not reachable:\n" : "Sphere %d:\n", s); any = 1; }
            fprintf(f, "  %-28s at %s\n", k_rw_item_name[items[i]], k_rw_spot_where[i]);
        }
    }
    make_hints();
    fprintf(f, "\nHints (who gives them):\n");
    static const char *const who[N_HINTS] = {
        "Grand Dizzy, before the medicine", "Grand Dizzy, after", "Dylan, before Pogie", "Dylan, after",
        "Dozy, asleep", "Dozy, awake", "Denzil, frozen", "Denzil, free", "Dora, as the frog",
        "Dora, after the kiss" };
    for (int i = 0; i < s_nhint; i++) {
        char core[200];
        hint_core(&s_hint[i], core, sizeof core);
        fprintf(f, "  %-34s %s\n", who[i], core);
    }
    fclose(f);
}

void dizzy_rando_configure(int enabled, uint32_t seed, int random_start, int mode, int stars)
{
    s_stars_cfg = stars < 0 ? 0 : stars > 250 ? 5 : stars / 50;
    s_enabled = enabled;
    s_seed_cfg = seed;
    s_random_start = random_start;
    s_mode = mode >= 0 && mode < RANDO_MODES ? mode : RANDO_RANDOM;
}

uint32_t dizzy_rando_seed(void) { return st.seed; }

static void set_from_host(uint32_t seed, int rs, int mode, int start)
{
    st.seed = seed;
    st.seed16 = (uint16_t)seed;
    st.random_start = (uint8_t)(rs != 0);
    int stars = mode >> 4 & 7;                /* (published with the mode: see dizzy_coop_rando_publish) */
    mode &= 15;
    st.mode = (uint8_t)(mode >= 0 && mode < RANDO_MODES ? mode : RANDO_RANDOM);
    st.stars = (uint8_t)(stars > 5 ? 5 : stars);
    st.start = (uint8_t)(start >= 0 && start < RW_STARTS ? start : 0);
}
int      dizzy_rando_active(void) { return st.seed != 0; }
/* Where record rec starts in this game: the seed's spot, else the ROM's record table
 * ($2B68, copied to $AC62 at a new game). Event rewards start off the map (X -16). */
void dizzy_rando_spawn(int rec, uint8_t out[6])
{
    uint16_t v[3];
    for (int k = 0; k < 3; k++) v[k] = glue_peek16(0x002B68u + 16u * (uint32_t)rec + 2u * (uint32_t)k);
    if (st.seed && ensure_result())
        for (int i = 0; i < RW_POOL; i++)
            if (s_res.item[i] == rec) for (int k = 0; k < 3; k++) v[k] = (uint16_t)k_rw_spot_pos[i][k];
    for (int k = 0; k < 3; k++) { out[2 * k] = (uint8_t)(v[k] >> 8); out[2 * k + 1] = (uint8_t)v[k]; }
}
void     dizzy_rando_request_home(void) { if (st.seed) s_home_req = 1; }

/* ---- RETURN HOME from the inventory screen (each player's own, pad only) ----
 * The inventory loop ($5370) closes on A, B or C ($5398 tests $800E). In a
 * randomizer game C first asks: the room description (3 lines) becomes the question,
 * C again (after letting go) warps home as the inventory closes; A or B close it
 * as usual. Text: the inventory's own font ($561C glyph, $54EC draws a 2-row
 * character on plane A at column d0, row d1; A6 = the VDP port). */
#define R_PAD     0xFFFF800Eu
#define R_ROOMREC 0xFFFF8030u
static int s_inv_ask, s_inv_held;
int dizzy_rando_inv_asking(void) { return s_inv_ask; }
static void inv_text_row(int row, const char *text)
{
    uint32_t D[8], A[8];
    memcpy(D, g_cpu.D, sizeof D); memcpy(A, g_cpu.A, sizeof A);
    const int x0 = 3, x1 = 0x25;                /* $5532's columns */
    int n = (int)strlen(text), start = x0 + ((x1 - x0) - n) / 2;
    for (int col = x0; col < x1; col++) {
        int i = col - start;
        char ch = i >= 0 && i < n ? text[i] : ' ';
        g_cpu.D[0] = (uint32_t)col; g_cpu.D[1] = (uint32_t)row; g_cpu.D[2] = (uint32_t)(uint8_t)(ch - 0x20);
        g_cpu.A[6] = A[6];
        recomp_call_addr(0x00561Cu);
        recomp_call_addr(0x0054ECu);
    }
    memcpy(g_cpu.D, D, sizeof D); memcpy(g_cpu.A, A, sizeof A);
}
static int inv_desc_row(void)
{
    /* as $5532: the room record's description (+$32) in the text bank at $FFFF6000; its first byte is the row */
    uint32_t rec = glue_peek32(R_ROOMREC);
    uint16_t id = glue_peek16(rec + 0x32);
    uint32_t text = 0xFFFF6000u + glue_peek16(0xFFFF6000u + 2u * id);
    return glue_peek8(text);
}
static void inventory_pad(void)
{
    uint8_t pad = glue_peek8(R_PAD);
    int c = (pad & 0x20) != 0, ab = (pad & 0x50) != 0;
    if (!st.seed) { s_inv_ask = 0; return; }
    if (!s_inv_ask) {
        if (!c || ab) return;
        s_inv_ask = 1; s_inv_held = 1;
        int row = inv_desc_row();                       /* the description: up to 3 lines */
        inv_text_row(row, "");
        inv_text_row(row + 2, dizzy_menu_tr("Warp home?"));
        inv_text_row(row + 4, dizzy_menu_tr("Press C again."));
        glue_poke8(R_PAD, (uint8_t)(pad & ~0x20));      /* stay in the inventory */
        return;
    }
    if (s_inv_held) {                                   /* the first press, still held */
        if (c) glue_poke8(R_PAD, (uint8_t)(pad & ~0x20)); else s_inv_held = 0;
        if (!ab) return;
    }
    if (c && !ab) {
        fprintf(stderr, "[rando] return home (inventory, player %d)\n", dizzy_coop_slot() + 1);
        dizzy_rando_request_home();                     /* at the next gameplay frame */
    }
    if (c || ab) s_inv_ask = 0;                         /* the inventory closes */
}

static int rect_hit(int rx, int ry, int rw, int rh)
{
    /* $24BE: Dizzy's 20x20 box (from $8086/$808A) overlaps the rectangle */
    int x = (int16_t)glue_peek16(R_X), y = (int16_t)glue_peek16(R_Y);
    return rx < x + 20 && rx + rw > x && ry < y + 20 && ry + rh > y;
}

int dizzy_rando_hook(uint32_t pc)
{
    switch (pc) {
    case 0x002A2Au: {                         /* $2A12 done: records copied */
        memset(&st, 0, sizeof st);
        s_home_req = 0;
        if (dizzy_coop_role() == 2) {         /* co-op partner: the host's game; the records
                                                 come with the shared world */
            uint32_t seed; int rs, mode, start;
            if (dizzy_coop_rando_host(&seed, &rs, &mode, &start)) set_from_host(seed, rs, mode, start);
            return 0;
        }
        if (!s_enabled) { dizzy_coop_rando_publish(0, 0, 0, 0); return 0; }
        uint32_t seed = s_seed_cfg ? s_seed_cfg : dizzy_rando_random_seed();
        int rs = s_random_start != 0;
        struct timespec t0, t1;
        timespec_get(&t0, TIME_UTC);
        if (!rando_generate(seed, rs, s_mode, &s_res)) {
            /* never seen */
            fprintf(stderr, "[rando] seed %u: no placement in %d attempts; the game is not randomized\n",
                    seed, s_res.attempts);
            dizzy_coop_rando_publish(0, 0, 0, 0);
            return 0;
        }
        timespec_get(&t1, TIME_UTC);
        s_res_seed = seed;
        s_res_rs = rs;
        s_res_mode = s_mode;
        s_nhint = -1;
        st.seed = seed;
        st.seed16 = (uint16_t)seed;
        st.random_start = (uint8_t)rs;
        st.mode = (uint8_t)s_mode;
        st.stars = (uint8_t)s_stars_cfg;
        st.start = s_res.start;
        pick_stars();
        for (int i = 0; i < RW_POOL; i++) {
            uint32_t rec = RECORDS + 16u * s_res.item[i];
            glue_poke16(rec + 0, (uint16_t)k_rw_spot_pos[i][0]);
            glue_poke16(rec + 2, (uint16_t)k_rw_spot_pos[i][1]);
            glue_poke16(rec + 4, (uint16_t)k_rw_spot_pos[i][2]);
        }
        write_spoiler();
        dizzy_coop_rando_publish(st.seed, st.random_start, st.mode | st.stars << 4, st.start);
        fprintf(stderr, "[rando] seed %u%s, %s, applied (%d attempt%s, %.0f ms), start: %s; spoiler in rando_spoiler.txt\n",
                st.seed, st.random_start ? " (random start)" : "", mode_name(st.mode), s_res.attempts, s_res.attempts == 1 ? "" : "s",
                (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6,
                k_rw_start[st.start].name);
        return 0;
    }
    case 0x0004C0u: {                         /* new game: $4BA set room 21; $4C0.. copy the
                                                 position to the restart point, then load the room */
        if (!st.seed) return 0;
        const RwStart *p = &k_rw_start[st.start];
        glue_poke16(R_ROOM, (uint16_t)p->room);
        glue_poke32(R_X, (uint32_t)(uint16_t)p->x << 16);
        glue_poke32(R_Y, (uint32_t)(uint16_t)p->y << 16);
        glue_poke8(R_LOCKS, (uint8_t)(glue_peek8(R_LOCKS) | 0x80u));       /* hut locked from outside */
        glue_poke8(R_TIP_OFF, 0xFF);          /* no timed controls tip */
        /* stars: none (the "all collected" flag set, every star marked taken, the sub-games'
           too), or the ones picked for this seed, with the counter at their number */
        int stars_on = st.stars && ensure_result() && s_star_total > 0;
        if (!stars_on) glue_poke8(R_ALLSTARS, 0xFF);
        glue_poke16(R_STARSLEFT, (uint16_t)(stars_on ? s_star_total : 0));
        for (int i = 0; i < RW_STAR_IDS; i++) {
            if (stars_on && s_star_keep[i]) continue;
            uint32_t a = R_PICKUPS + (k_rw_star_id[i] >> 3);
            glue_poke8(a, (uint8_t)(glue_peek8(a) | (1u << (k_rw_star_id[i] & 7))));
        }
        if (stars_on) fprintf(stderr, "[rando] stars: %d (%d in the rooms, %d in the sub-games)\n", s_star_total, s_star_total - s_star_sub, s_star_sub);
        return 0;
    }
    case 0x005930u:                           /* message d0 opens */
        s_msg_id = (int)(g_cpu.D[0] & 0xFFFF);
        return 0;
    case 0x0058CCu:                           /* its text is drawn next */
        /* the opening story plays before $2A2A sets the seed: go by the option */
        if (st.seed || (s_msg_id == 17 && s_enabled && dizzy_coop_role() != 2)) message_text();
        return 0;
    case 0x009C70u:                           /* door key (record 0) used; a0 = its record */
        if (!st.seed || glue_peek16(R_ROOM) != 1 || !rect_hit(710, 150, 16, 32)) return 0;
        /* As the original handler ($9C84): the key is used up and the door object starts its
         * opening animation. Room 1 draws it ($5E72 below, d6 = 0), so when it ends $9932
         * clears lock bit 0, adds 100 points and sets $82FC, like the door inside the hut. */
        glue_poke16(g_cpu.A[0], 100);
        glue_poke16(R_DOOR0_OBJ, 1);
        glue_poke8(R_LOCKS, (uint8_t)(glue_peek8(R_LOCKS) & ~0x40u));      /* door 1 (inside) */
        fprintf(stderr, "[rando] hut door opening from outside\n");
        return 1;                             /* replaces the handler (rts) */
    case 0x001F32u: {                         /* room sprite set loaded ($1EE2): room 1 has no
                                                 door picture, so append room 2's object set
                                                 (exactly the 4 door frames: sheet $40EC4, defs
                                                 $3F302) after room 1's own sprites */
        if (glue_peek16(R_ROOM) != 1) { st.door_def = 0; return 0; }
        if (!st.seed) return 0;
        uint32_t D[8], A[8];
        memcpy(D, g_cpu.D, sizeof D); memcpy(A, g_cpu.A, sizeof A);
        st.door_def = (uint8_t)((glue_peek32(0xFFFF802Cu) - 0xFFFFBCCAu) / 16u);
        g_cpu.A[7] -= 8;                      /* the loader's 8-byte entry, on the guest stack */
        glue_poke32(g_cpu.A[7], 0x00040EC4u);
        glue_poke32(g_cpu.A[7] + 4, 0x0003F302u);
        g_cpu.A[0] = g_cpu.A[7];
        recomp_call_addr(0x001F38u);
        memcpy(g_cpu.D, D, sizeof D); memcpy(g_cpu.A, A, sizeof A);
        return 0;
    }
    case 0x005E72u: {                         /* room 1 routine end: draw Dizzy's door like the
                                                 other huts' doors (Daisy's: $619E) */
        if (!st.seed || !st.door_def || glue_peek16(R_DOOR0_OBJ) == 2) return 0;
        uint32_t D[8], A[8];
        memcpy(D, g_cpu.D, sizeof D); memcpy(A, g_cpu.A, sizeof A);
        uint16_t base = glue_peek16(0xFFFF805Au);
        glue_poke16(0xFFFF805Au, st.door_def); /* $9932 draws def $805A + frame */
        g_cpu.A[4] = R_DOOR0_OBJ;
        g_cpu.D[6] = 0;                       /* door 0: room 1 -> hut (lock bit cleared at the end) */
        g_cpu.D[0] = 709; g_cpu.D[1] = 149;   /* door 0's rectangle (710,150) - 1, as Daisy's */
        recomp_call_addr(0x009932u);
        glue_poke16(0xFFFF805Au, base);
        memcpy(g_cpu.D, D, sizeof D); memcpy(g_cpu.A, A, sizeof A);
        return 0;
    }
    case 0x005398u:                           /* inventory: the pad check (closes on A/B/C) */
        inventory_pad();
        return 0;
    case 0x00050Au: {                         /* gameplay frame: RETURN HOME */
        static long home_at = -2, frames;     /* dev: DIZZY_RANDO_HOME_AT=N requests it at the
                                                 Nth gameplay frame of this process */
        if (home_at == -2) { const char *e = getenv("DIZZY_RANDO_HOME_AT"); home_at = e ? atol(e) : -1; }
        if (dizzy_coop_role() == 1) dizzy_coop_rando_publish(st.seed, st.random_start, st.mode | st.stars << 4, st.start);
        else if (dizzy_coop_role() == 2) {    /* follow the host's game (after its loads too) */
            uint32_t seed; int rs, mode, start;
            if (dizzy_coop_rando_host(&seed, &rs, &mode, &start) &&
                (seed != st.seed || rs != st.random_start || mode != (st.mode | st.stars << 4) || start != st.start))
                set_from_host(seed, rs, mode, start);
        }
        if (home_at >= 0 && ++frames == home_at) { fprintf(stderr, "[rando] dev: return home (seed %u, %s)\n", st.seed, k_rw_start[st.start].name); dizzy_rando_request_home(); }
        if (s_home_req) {
            s_home_req = 0;
            if (st.seed) {
                const RwStart *p = &k_rw_start[st.start];
                dizzy_enh_teleport(p->room, p->x, p->y);
            }
        }
        return 0;
    }
    }
    return 0;
}

/* Saved block, 12 bytes. Older blocks still load: 4 bytes (seed16, table, start: the
 * 2026-11-30 R4 layout) and 6 (+ door_def; the door shows from the next room-1 entry). Their
 * seed numbers were seed-table indices; the records in RAM are what count, so the game goes
 * on unchanged and only the seed shown differs from the old table's placement. */
size_t dizzy_rando_state_size(void) { return sizeof st; }
int    dizzy_rando_state_size_ok(size_t n) { return n == 4 || n == 6 || n == sizeof st; }
void   dizzy_rando_state_save(void *dst) { memcpy(dst, &st, sizeof st); }
void   dizzy_rando_state_load(const void *src, size_t size)
{
    memset(&st, 0, sizeof st);
    memcpy(&st, src, size < sizeof st ? size : sizeof st);
    if (size < sizeof st) st.seed = st.seed16;
    if (st.start >= RW_STARTS) st.start = 0;
    s_home_req = 0;
}
void   dizzy_rando_state_reset(void) { memset(&st, 0, sizeof st); s_home_req = 0; }

/* ---- share code ----
 * Seven letters for a whole randomizer set-up: the seed (1-999999), the progression mode, random
 * start and the stars setting, 26 bits scrambled so near seeds look unrelated, as six letters
 * (base 26) plus a check letter. */
#define CODE_BITS 26
#define CODE_MASK ((1u << CODE_BITS) - 1u)
#define CODE_MUL  0x2545F49u          /* odd: invertible modulo 2^26 */
#define CODE_ADD  0x01B873u
static char code_check(const char *six)
{
    unsigned s = 7;
    for (int i = 0; i < 6; i++) s += (unsigned)(i + 1) * (unsigned)(six[i] - 'A');
    return (char)('A' + s % 26u);
}
int dizzy_rando_code_make(uint32_t seed, int mode, int random_start, int stars, char out[8])
{
    out[0] = 0;
    if (seed < 1 || seed > 999999u || mode < 0 || mode >= RANDO_MODES || stars < 0 || stars > 5) return 0;
    uint32_t v = seed | (uint32_t)mode << 20 | (uint32_t)(random_start != 0) << 22 | (uint32_t)stars << 23;
    v = (v * CODE_MUL + CODE_ADD) & CODE_MASK;
    for (int i = 5; i >= 0; i--) { out[i] = (char)('A' + v % 26u); v /= 26u; }
    out[6] = code_check(out); out[7] = 0;
    return 1;
}
int dizzy_rando_code_read(const char *code, uint32_t *seed, int *mode, int *random_start, int *stars)
{
    if (!code || strlen(code) != 7) return 0;
    uint32_t v = 0;
    for (int i = 0; i < 7; i++) if (code[i] < 'A' || code[i] > 'Z') return 0;
    if (code_check(code) != code[6]) return 0;
    for (int i = 0; i < 6; i++) v = v * 26u + (uint32_t)(code[i] - 'A');
    if (v > CODE_MASK) return 0;
    uint32_t inv = CODE_MUL;                       /* Newton: the inverse of CODE_MUL modulo 2^32 */
    for (int i = 0; i < 5; i++) inv *= 2u - CODE_MUL * inv;
    v = ((v - CODE_ADD) * inv) & CODE_MASK;
    uint32_t sd = v & 0xFFFFFu; int md = (int)(v >> 20 & 3u), st5 = (int)(v >> 23 & 7u);
    if (sd < 1 || sd > 999999u || md >= RANDO_MODES || st5 > 5) return 0;
    *seed = sd; *mode = md; *random_start = (int)(v >> 22 & 1u); *stars = st5;
    return 1;
}
/* The running game's own code ("" when it is not randomized or the seed is over six digits). */
void dizzy_rando_running_code(char out[8])
{
    out[0] = 0;
    if (st.seed) dizzy_rando_code_make(st.seed, st.mode, st.random_start, st.stars, out);
}

