/*
 * dizzy_enh.c — optional gameplay enhancements for Fantastic Dizzy.
 * Every option is off unless enhancements.ini (next
 * to the executable) turns it on, so a vanilla session runs the original code
 * path untouched (the hooks below only observe).
 *
 *   [enhancements]
 *   run_button  = 1   ; walk 1.5x faster (not while jumping/falling): double-tap
 *                     ; Left/Right and keep holding (3-button pad), or hold Z
 *
 * Z only reaches the adapter on a 6-button pad, so the run option switches
 * player 1 to 6-button (the game's single-TH-pulse read is unaffected).
 * (Item select, X/Y over the inventory slots, was retired on 2026-12-01.)
 * Buttons are read from the sealed per-tick pad (genesis_sim_pad), so replays,
 * rewind and save states stay deterministic.
 */
#include "dizzy_enh.h"
#include "dizzy_rando.h"
#include "dizzy_coop.h"
#include "dizzy_menu.h"

#include "genesis_runtime.h"
#include "genesis_host_mem.h"
#include "sim_step.h"
#include "input_map.h"
#include "video/genesis_machine.h"
#include "game_spec.h"

#include <SDL2/SDL.h>
#include "app_config.h"
#include "video/genesis_vdp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAD_LEFT  0x04u
#define PAD_RIGHT 0x08u
#define PAD_Z 0x400u
#define PAD_X 0x100u
#define RUN_TAP_FRAMES 15                /* second tap within this many frames = run */

/* RAM (word addresses, $FFxxxx) */
#define R_JUMP      0xFFFF80A2u  /* jump state: 0 none, 1 up, 2/3 arc */
#define R_ACTION    0xFFFF80ACu  /* B action phase */
#define R_ANIM_IDX  0xFFFF80C6u  /* index into the current animation script */

#define WALK_LEFT_SCRIPT  0x0017E0u
#define WALK_RIGHT_SCRIPT 0x0017F6u

static int s_opt_run, s_trace, s_opt_rando, s_opt_rstart, s_opt_prog;
static int s_opt_diff = 1;            /* damage taken: 0 easy (half), 1 normal, 2 hard (half as much again) */
static int s_opt_layout;              /* pad face buttons: 0 as on the Mega Drive pad, 1 modern (jump on the bottom button) */
static void pad_layout_apply(void);
static int s_opt_stars;               /* randomizer: stars in the game, in fifties (0 = none, 5 = all 250) */
static int s_opt_lives = 2;              /* spare lives at a new game (original: 2); 7 = unlimited */
#define LIVES_UNLIMITED 7
static int s_opt_coop, s_opt_menu = 1;   /* start-menu co-op choice; show the start menu */
static unsigned long s_opt_seed;
static char s_ini_path[1024];
#define TRACE(...) do { if (s_trace) { fprintf(stderr, "[enh] f%llu ", (unsigned long long)g_frame_count); fprintf(stderr, __VA_ARGS__); } } while (0)

/* ---- deterministic state (goes into save states) ---- */
typedef struct {             /* layout kept from the item-select days: old saves load */
    uint8_t  tap_timer;      /* frames left for a second tap */
    uint8_t  prev_dir;       /* Left/Right held last frame (pad bits) */
    uint8_t  run_phase;      /* alternates extra walk-animation steps */
    uint8_t  tap_dir;        /* direction of the first tap */
    uint8_t  tap_run;        /* double-tapped: running while that direction is held */
    uint8_t  spare1;
    uint8_t  walking;        /* this frame's step comes from Left/Right on the ground */
    uint16_t spare[4];
} EnhState;
_Static_assert(sizeof(EnhState) == 16, "EnhState is part of the save-state layout");
static EnhState s;

/* ---- dev test input: DIZZY_TEST_XYZ=file of "frame mask" lines ---- */
static struct { uint64_t frame; uint16_t mask; } *s_test; static int s_test_n = -1;
static uint64_t s_host_frame;           /* frames since process start (= input-script frames) */
/* dev: DIZZY_DUMP_VIDEO=frame:path writes VRAM (64 KB) then CRAM (64 words) at that frame */
static void dump_video_poll(void)
{
    static long long at = -2; static char path[512];
    if (at == -2) {
        const char *e = getenv("DIZZY_DUMP_VIDEO"); at = -1;
        if (e && sscanf(e, "%lld:%511s", &at, path) != 2) at = -1;
    }
    if (at < 0 || (long long)s_host_frame != at) return;
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(g_machine.vdp.vram, 1, 0x10000, f);
        fwrite(g_machine.vdp.cram, 2, 64, f);
        fclose(f);
        fprintf(stderr, "[enh] video dumped to %s\n", path);
    }
}
extern int runner_ws_set_user(int on);
extern int runner_ws_saved(void);
/* ---- the host-sprite hook: co-op's part, then the running lean ---- */
extern uint32_t dizzy_owner_wait_pc(void);
/* Running lean (experiment; DIZZY_RUN_LEAN=<pixels>, 0 = off, default 3): while Dizzy runs, his
 * sprite is drawn tilted forward by that many pixels at the top (dizzy_coop_lean). */
static uint64_t s_lean_frame = ~0ull;      /* the last frame he ran on */
static int s_lean_dir, s_lean_px = -1;
/* the lean other players should draw this Dizzy with, now (signed pixels; 0 = not running) */
int dizzy_enh_lean(void) { return s_lean_px > 0 && s_host_frame - s_lean_frame <= 3 ? s_lean_dir * s_lean_px : 0; }
static void hud_sprites(void *user, const struct GVDP *v, const GVDPSpriteLayer *layer)
{
    dizzy_coop_sprites(user, v, layer);
    if (s_lean_px > 0 && s_host_frame - s_lean_frame <= 3) dizzy_coop_lean(v, layer, s_lean_dir, s_lean_px);   /* running */
}

void dizzy_enh_frame_pre(uint64_t frame)
{
    (void)frame; s_host_frame++;
    if (s_host_frame == 1) gvdp_set_host_sprites(hud_sprites, NULL);
    /* the saved Wide screen choice (the engine starts it off for games with their own video
     * layer; the Options page switches and saves it) */
    if (s_host_frame == 1) runner_ws_set_user(runner_ws_saved());
    dump_video_poll();
    dizzy_coop_frame_pre(); dizzy_menu_frame_pre();
}
static uint16_t test_mask(void)
{
    if (s_test_n < 0) {
        s_test_n = 0;
        const char *p = getenv("DIZZY_TEST_XYZ");
        FILE *f = p ? fopen(p, "r") : NULL;
        if (f) {
            unsigned long long fr; unsigned m; int cap = 0;
            while (fscanf(f, "%llu %x", &fr, &m) == 2) {
                if (s_test_n == cap) { cap = cap ? cap * 2 : 16; s_test = realloc(s_test, cap * sizeof *s_test); }
                s_test[s_test_n].frame = fr; s_test[s_test_n].mask = (uint16_t)m; s_test_n++;
            }
            fclose(f);
        }
    }
    uint16_t m = 0;
    for (int i = 0; i < s_test_n && s_test[i].frame <= s_host_frame; i++) m = s_test[i].mask;
    return m;
}
static uint16_t pad(void) { return dizzy_coop_pad(genesis_sim_pad(0)) | test_mask(); }


/* ---- dev teleport: DIZZY_TELEPORT=file of "frame room x y" (input-script frames) ----
 * Co-op: DIZZY_TELEPORT_P<n> (n = 1-4) applies to player n only, and takes precedence.
 * Runs the game's own door sequence ($2522-$2572): fade out, place Dizzy, load
 * the room ($FBE), redraw ($E78, $335A), first frame ($1EAC), fade in ($88A). */
static struct { uint64_t frame; int room, x, y; } *s_tp; static int s_tp_n = -1, s_tp_next;
static void teleport_poll(void)
{
    if (s_tp_n < 0) {
        s_tp_n = 0;
        char pn[32];
        snprintf(pn, sizeof pn, "DIZZY_TELEPORT_P%d", dizzy_coop_slot() + 1);
        const char *p = getenv(pn);
        if (!p) p = getenv("DIZZY_TELEPORT");
        FILE *f = p ? fopen(p, "r") : NULL;
        if (f) {
            unsigned long long fr; int r, x, y, cap = 0;
            while (fscanf(f, "%llu %d %d %d", &fr, &r, &x, &y) == 4) {
                if (s_tp_n == cap) { cap = cap ? cap * 2 : 16; s_tp = realloc(s_tp, cap * sizeof *s_tp); }
                s_tp[s_tp_n].frame = fr; s_tp[s_tp_n].room = r; s_tp[s_tp_n].x = x; s_tp[s_tp_n].y = y; s_tp_n++;
            }
            fclose(f);
        }
    }
    if (s_tp_next >= s_tp_n || s_tp[s_tp_next].frame > s_host_frame) return;
    int r = s_tp[s_tp_next].room, x = s_tp[s_tp_next].x, y = s_tp[s_tp_next].y;
    s_tp_next++;
    fprintf(stderr, "[enh] teleport room %d x %d y %d\n", r, x, y);
    dizzy_enh_teleport(r, x, y);
}

/* Put Dizzy at (room, x, y) with the game's own door sequence (fade out, room
 * load, fade in). Game fiber only (a hook such as $50A). Also used by co-op
 * to place a joining player next to player 1. */
void dizzy_enh_teleport(int r, int x, int y)
{
    recomp_call_addr(0x0008BEu);
    glue_poke32(0xFFFF8086u, (uint32_t)x << 16);
    glue_poke32(0xFFFF808Au, (uint32_t)y << 16);
    glue_poke16(0xFFFF80C2u, (uint16_t)r);
    glue_poke16(0xFFFF80BAu, (uint16_t)x);
    glue_poke16(0xFFFF80BCu, (uint16_t)y);
    glue_poke16(0xFFFF80BEu, (uint16_t)r);
    glue_poke16(R_ACTION, 0);
    glue_poke32(0xFFFF809Eu, 0x0000180Cu);
    recomp_call_addr(0x00178Au);
    recomp_call_addr(0x000FBEu);
    recomp_call_addr(0x000E78u);
    recomp_call_addr(0x00335Au);
    recomp_call_addr(0x001EACu);
    recomp_call_addr(0x00088Au);
}

/* ---- settings ---- */
void dizzy_enh_load_settings(const char *settings_path)
{
    char path[1024];
    snprintf(path, sizeof path, "%s", settings_path ? settings_path : "settings.ini");
    char *slash = strrchr(path, '/');
    snprintf(slash ? slash + 1 : path, sizeof path - (size_t)(slash ? slash + 1 - path : 0), "enhancements.ini");
    snprintf(s_ini_path, sizeof s_ini_path, "%s", path);
    /* No rewind in this game: saving and loading is the diary (and the save-state browser).
     * Off here whatever settings.ini says, so no history is kept and F8 does nothing. */
    g_app_config.rewind_enabled = 0;
#ifdef _WIN32
    /* The CRT looks and the TV pixel shape are OpenGL passes: ask SDL for its OpenGL renderer
     * (the engine would pick Direct3D 11, where every look falls back to plain scaling).
     * SDL_RENDER_DRIVER in the environment still wins. */
    if (!getenv("SDL_RENDER_DRIVER")) SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
#endif
    FILE *f = fopen(path, "r");
    if (f) {
        char line[256]; int in = 0;
        while (fgets(line, sizeof line, f)) {
            char *p = line; while (*p == ' ' || *p == '\t') p++;
            if (*p == '[') { in = !strncmp(p, "[enhancements]", 14); continue; }
            if (!in) continue;
            char key[64]; unsigned long v;
            if (sscanf(p, "%63[a-z_] = %lu", key, &v) == 2) {
                if (!strcmp(key, "randomizer")) s_opt_rando = v != 0;
                if (!strcmp(key, "seed"))       s_opt_seed = v > 0xFFFFFFFFul ? 0 : v;
                if (!strcmp(key, "random_start")) s_opt_rstart = v != 0;
                if (!strcmp(key, "progression")) s_opt_prog = v > 2 ? 0 : (int)v;
                if (!strcmp(key, "stars"))       s_opt_stars = v >= 250 ? 5 : (int)(v / 50);
                if (!strcmp(key, "difficulty"))  s_opt_diff = v > 2 ? 1 : (int)v;
                if (!strcmp(key, "pad_layout"))  s_opt_layout = v != 0;
                if (!strcmp(key, "run_button"))  s_opt_run = v != 0;
                if (!strcmp(key, "lives"))       s_opt_lives = v > LIVES_UNLIMITED ? 2 : (int)v;
                if (!strcmp(key, "coop"))        s_opt_coop = v != 0;
                if (!strcmp(key, "start_menu"))  s_opt_menu = v != 0;
            }
        }
        fclose(f);
    }
    const char *e;
    if ((e = getenv("DIZZY_RUN_BUTTON")))  s_opt_run = *e == '1';
    if ((e = getenv("DIZZY_RANDOMIZER")))  s_opt_rando = *e == '1';
    if ((e = getenv("DIZZY_SEED")))        { s_opt_seed = strtoul(e, NULL, 0); if (s_opt_seed > 0xFFFFFFFFul) s_opt_seed = 0; }
    if ((e = getenv("DIZZY_RANDOM_START"))) s_opt_rstart = *e == '1';
    if ((e = getenv("DIZZY_PROGRESSION"))) /* random|quick|deep or 0..2 */
        s_opt_prog = *e == 'q' || *e == '1' ? 1 : *e == 'd' || *e == '2' ? 2 : 0;
    if ((e = getenv("DIZZY_STARS")))       { int v = atoi(e); s_opt_stars = v >= 250 ? 5 : v < 0 ? 0 : v / 50; }
    if ((e = getenv("DIZZY_LIVES")))       { s_opt_lives = atoi(e); if (s_opt_lives < 0) s_opt_lives = 0; if (s_opt_lives > LIVES_UNLIMITED) s_opt_lives = LIVES_UNLIMITED; }
    dizzy_rando_configure(s_opt_rando, (uint32_t)s_opt_seed, s_opt_rstart, s_opt_prog, s_opt_stars * 50);
    if ((e = getenv("DIZZY_DIFFICULTY"))) { int v = atoi(e); s_opt_diff = v < 0 ? 0 : v > 2 ? 2 : v; }
    pad_layout_apply();
    s_trace = (e = getenv("DIZZY_ENH_TRACE")) && *e == '1';
    dizzy_coop_set_start_lives(s_opt_lives);
    dizzy_coop_init();                   /* DIZZY_COOP=host/guest (scripted tests, partners) */
    if (!dizzy_coop_role() && (s_opt_coop || ((e = getenv("DIZZY_COOP")) && !strcmp(e, "dropin")))) {
        s_opt_coop = 1;
        dizzy_coop_host_start(s_ini_path);   /* main instance; partners drop in with Start */
    }
    if (s_opt_run) g_input_map.p[0].pad_type = PAD_6BUTTON;
    fprintf(stderr, "[enh] run_button=%d randomizer=%d seed=%lu random_start=%d progression=%d lives=%d\n",
            s_opt_run, s_opt_rando, s_opt_seed, s_opt_rstart, s_opt_prog, s_opt_lives);
}

/* ---- options panel (F10 / pad Back+X) and start menu (runner GameSpec.options) ----
 * The runner adds WIDESCREEN (its own setting) above these and START GAME below
 * them in the start menu. CO-OP is a launch-time choice: start menu only. */
/* The face buttons of every controller (players 1-4). Mega Drive: as on its pad, left to right
 * A (items), B (action), C (jump) = left, bottom, right button. Modern: jump on the bottom
 * button, action on the left, items on the right. */
static void pad_layout_apply(void)
{
    static const int k_btn[2][3] = {            /* A, B, C */
        { SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B },
        { SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_A } };
    static const GenesisButton k_gb[3] = { GB_A, GB_B, GB_C };
    for (int p = 0; p < 4 && p < INPUT_MAX_PLAYERS; p++)
        for (int b = 0; b < 3; b++) {
            g_input_map.p[p].pad[k_gb[b]].kind = GP_BIND_BUTTON;
            g_input_map.p[p].pad[k_gb[b]].code = k_btn[s_opt_layout ? 1 : 0][b];
            g_input_map.p[p].pad[k_gb[b]].axis_dir = 0;
        }
}
static const char *const k_off_on[] = {"OFF", "ON"};
enum { OPT_COOP, OPT_P2, OPT_P3, OPT_P4, OPT_RANDO, OPT_SEED, OPT_RSTART, OPT_PROG, OPT_HOME, OPT_RUN,
       OPT_LIVES, OPT_MENU, OPT_STARS, OPT_DIFF, OPT_LAYOUT };
static const char *const k_home[] = {"-", "GO"};
static const char *const k_out_in[] = {"OUT", "IN"};
static const char *const k_prog[] = {"RANDOM", "QUICK", "DEEP"};   /* RANDO_* */
static const char *const k_diff[] = {"EASY", "NORMAL", "HARD"};
static const char *const k_layout[] = {"MEGA DRIVE", "MODERN"};
static const char *const k_stars[] = {"OFF", "50", "100", "150", "200", "250"};
static const GameOption k_options[] = {
    [OPT_COOP]   = {"CO-OP DROP-IN",  "ON: PLAYERS 2-4 JOIN ANY TIME WITH START ON THEIR PAD (PLAYER 2: RIGHT SHIFT TOO) AND LEAVE HERE. SHARED WORLD, SPLIT SCREEN.",
                    0, 1, k_off_on, 0},
    [OPT_P2]     = {"PLAYER 2",       "IN: JOIN NEXT TO PLAYER 1. OUT: LEAVE; CARRIED ITEMS ARE DROPPED WHERE PLAYER 2 LAST STOOD.",
                    0, 1, k_out_in, 0},
    [OPT_P3]     = {"PLAYER 3",       "IN: JOIN NEXT TO PLAYER 1 (THIRD PAD). OUT: LEAVE; CARRIED ITEMS ARE DROPPED WHERE PLAYER 3 LAST STOOD.",
                    0, 1, k_out_in, 0},
    [OPT_P4]     = {"PLAYER 4",       "IN: JOIN NEXT TO PLAYER 1 (FOURTH PAD). OUT: LEAVE; CARRIED ITEMS ARE DROPPED WHERE PLAYER 4 LAST STOOD.",
                    0, 1, k_out_in, 0},
    [OPT_RANDO]  = {"RANDOMIZER",     "SHUFFLES WHERE THE ITEMS ARE. DIZZY STARTS OUTSIDE HIS LOCKED HUT. STARS: SEE THE STARS OPTION. APPLIES WHEN A NEW GAME STARTS.",
                    0, 1, k_off_on, 0},
    [OPT_SEED]   = {"RANDOMIZER SEED", "RANDOM: A NEW SHUFFLE EACH GAME. FIXED: REPLAY ONE SEED (THIS GAME'S, OR SEED = N IN ENHANCEMENTS.INI). SHARE THE NUMBER TO PLAY THE SAME SEED.",
                    0, 1, NULL, 0},
    [OPT_RSTART] = {"RANDOM START",   "RANDOMIZER: START SOMEWHERE ELSE IN THE WORLD (FIXED PER SEED). APPLIES WHEN A NEW GAME STARTS.",
                    0, 1, k_off_on, 0},
    [OPT_PROG]   = {"PROGRESSION",    "RANDOMIZER: HOW MUCH OF THE WORLD THE ITEMS YOU NEED ARE SPREAD OVER. QUICK: FEWER ITEMS, NEARER. DEEP: MOST OF THEM, IN FAR PLACES. RANDOM: IN BETWEEN. APPLIES WHEN A NEW GAME STARTS.",
                    0, 2, k_prog, 0},
    [OPT_HOME]   = {"RETURN HOME",    "RANDOMIZER: GO BACK TO WHERE THIS GAME STARTED, KEEPING ITEMS AND WORLD. AFTER A ONE-WAY DROP IT MAY BE THE WAY BACK.",
                    0, 1, k_home, 0},
    [OPT_RUN]    = {"RUN",            "WALK 1.5X FASTER: DOUBLE-TAP LEFT OR RIGHT AND KEEP HOLDING, OR HOLD THE TOP BUTTON OR R1 (KEYBOARD D).", 0, 1, k_off_on, 0},
    [OPT_LIVES]  = {"STARTING LIVES", "SPARE LIVES (HUD EGGS) WHEN A NEW GAME STARTS. ORIGINAL: 2. MAXIMUM: 6, THEN UNLIMITED.", 0, LIVES_UNLIMITED, NULL, 0},
    [OPT_MENU]   = {"NEW GAME PAGE",  "SHOW THE NEW-GAME PAGE (OPTIONS, RANDOMIZER OPTIONS, DIARY) BEFORE THE TITLE. START PAUSES (DIARY, ITEMS, OPTIONS).",
                    0, 1, k_off_on, 0},
    [OPT_DIFF]   = {"DIFFICULTY",     "EASY: DIZZY TAKES HALF THE DAMAGE. HARD: HALF AS MUCH AGAIN. THINGS THAT KILL AT ONCE STILL DO.",
                    0, 2, k_diff, 0},
    [OPT_LAYOUT] = {"BUTTONS",        "MEGA DRIVE: LEFT BUTTON ITEMS, BOTTOM ACTION, RIGHT JUMP. MODERN: BOTTOM JUMP, LEFT ACTION, RIGHT ITEMS. FOR EVERY CONTROLLER.",
                    0, 1, k_layout, 0},
    [OPT_STARS]  = {"STARS",          "RANDOMIZER: HOW MANY STARS ARE IN THE GAME. OFF: NONE TO COLLECT. 50 TO 250: THAT MANY, SPREAD OVER THE STARS' OWN PLACES (THE MINE CART AND BUBBLES TOO) BY THE SEED; ALL OF THEM OPEN THE WAY TO THE END. APPLIES WHEN A NEW GAME STARTS.",
                    0, 5, k_stars, 0},
};
static int opt_get(int i)
{
    switch (i) {
    case OPT_COOP:   return s_opt_coop;
    case OPT_P2: case OPT_P3: case OPT_P4:
        { int st = dizzy_coop_player_state(2 + i - OPT_P2); return st == 1 || st == 2 || st == 4; }
    case OPT_RANDO:  return s_opt_rando;
    case OPT_SEED:   return s_opt_seed != 0;
    case OPT_RSTART: return s_opt_rstart;
    case OPT_PROG:   return s_opt_prog;
    case OPT_HOME:   return 0;
    case OPT_RUN:    return s_opt_run;
    case OPT_LIVES:  return s_opt_lives;
    case OPT_MENU:   return s_opt_menu;
    case OPT_STARS:  return s_opt_stars;
    case OPT_DIFF:   return s_opt_diff;
    case OPT_LAYOUT: return s_opt_layout;
    }
    return 0;
}
static void opt_set(int i, int v)
{
    switch (i) {
    case OPT_COOP:
        if (dizzy_coop_role() == 2) break;
        s_opt_coop = v != 0;
        if (s_opt_coop) dizzy_coop_host_start(s_ini_path);
        else for (int p = 2; p <= 4; p++) dizzy_coop_leave(p);
        break;
    case OPT_P2: case OPT_P3: case OPT_P4:
        if (dizzy_coop_role() == 2) break;
        if (v) { s_opt_coop = 1; if (dizzy_coop_host_start(s_ini_path)) dizzy_coop_join(2 + i - OPT_P2); }
        else dizzy_coop_leave(2 + i - OPT_P2);
        break;
    case OPT_RANDO:  s_opt_rando = v != 0; break;
    case OPT_SEED:                       /* fixed: keep the number; none yet = this game's
                                            seed, or a new random one to write down */
        if (!v) s_opt_seed = 0;
        else if (!s_opt_seed) s_opt_seed = dizzy_rando_seed() ? dizzy_rando_seed() : dizzy_rando_random_seed();
        break;
    case OPT_RSTART: s_opt_rstart = v != 0; break;
    case OPT_PROG:   s_opt_prog = v; break;
    case OPT_HOME:   if (v) dizzy_rando_request_home(); break;
    case OPT_RUN:    s_opt_run = v != 0; break;
    case OPT_LIVES:  s_opt_lives = v; dizzy_coop_set_start_lives(v); break;
    case OPT_MENU:   s_opt_menu = v != 0; break;
    case OPT_STARS:  s_opt_stars = v < 0 ? 0 : v > 5 ? 5 : v; break;
    case OPT_DIFF:   s_opt_diff = v < 0 ? 0 : v > 2 ? 2 : v; break;
    case OPT_LAYOUT: s_opt_layout = v != 0; pad_layout_apply(); break;
    }
    if (i == OPT_RANDO || i == OPT_SEED || i == OPT_RSTART || i == OPT_PROG || i == OPT_STARS)
        dizzy_rando_configure(s_opt_rando, (uint32_t)s_opt_seed, s_opt_rstart, s_opt_prog, s_opt_stars * 50);
    if (s_opt_run) g_input_map.p[0].pad_type = PAD_6BUTTON;
}
static const char *opt_text(int i, int v)
{
    if (i == OPT_LIVES && v == LIVES_UNLIMITED) return "UNLIMITED";
    if (i == OPT_SEED) {
        static char buf[40];
        if (v) snprintf(buf, sizeof buf, "%lu", s_opt_seed);
        else if (dizzy_rando_seed()) snprintf(buf, sizeof buf, "RANDOM (THIS GAME %lu)", (unsigned long)dizzy_rando_seed());
        else return "RANDOM";
        return buf;
    }
    if (i == OPT_HOME && !dizzy_rando_active()) return "RANDOMIZER ONLY";
    if (i >= OPT_P2 && i <= OPT_P4) {
        int st = dizzy_coop_player_state(2 + i - OPT_P2);
        if (!s_opt_coop) return "OFF";
        return st == 2 ? "JOINING" : st == 3 ? "GAME OVER" : NULL;
    }
    return NULL;
}
static void opt_save(void)
{
    if (!s_ini_path[0]) return;
    FILE *f = fopen(s_ini_path, "w");
    if (!f) { fprintf(stderr, "[enh] cannot write %s\n", s_ini_path); return; }
    fprintf(f, "[enhancements]\n"
               "; Also editable in game: the new-game page, the pause page (Start), or F10 (pad Back+X).\n"
               "; Show the new-game page when a new game starts.\n"
               "start_menu = %d\n"
               "; Drop-in co-op: players 2-4 join with Start on their pad (player 2: right Shift too), leave in F10.\n"
               "coop = %d\n"
               "; Spare lives (HUD eggs) at a new game, 0..6, or 7 = unlimited. The original game gives 2.\n"
               "lives = %d\n"
               "; Run: double-tap Left/Right and keep holding, or hold the top button or R1 (keyboard D):\n"
               "; walk 1.5x faster. Jumps are unchanged.\n"
               "run_button = %d\n"
               "; Item randomizer (new games only). seed = 0 picks a new random seed each new game;\n"
               "; seed = 1..4294967295 plays that seed (the same seed always gives the same game).\n"
               "; random_start = 1 also starts Dizzy somewhere else (fixed per seed).\n"
               "; progression: 0 random, 1 quick (fewer needed items, nearer), 2 deep (most items, far places).\n"
               "; stars: 0 = none to collect; 50, 100, 150, 200 or 250 = that many stars in the game,\n"
               "; spread over the stars' own places, sub-games included, by the seed (all of them open the\n"
               "; way to the end).\n"
               "; Share the seed, random_start, progression and stars to play the same game.\n"
               "; The placement is written to rando_spoiler.txt.\n"
               "randomizer = %d\n"
               "seed = %lu\n"
               "random_start = %d\n"
               "progression = %d\n"
               "stars = %d\n"
               "; difficulty: 0 easy (half the damage), 1 normal, 2 hard (half as much again).\n"
               "difficulty = %d\n"
               "; pad_layout: 0 as on the Mega Drive pad (left items, bottom action, right jump),\n"
               "; 1 modern (bottom jump, left action, right items).\n"
               "pad_layout = %d\n", s_opt_menu, s_opt_coop, s_opt_lives, s_opt_run, s_opt_rando,
               s_opt_seed, s_opt_rstart, s_opt_prog, s_opt_stars * 50, s_opt_diff, s_opt_layout);
    fclose(f);
}
/* ---- accessors for the in-game pages ---- */
static int enh_opt(int which)
{
    static const int map[] = { [ENH_RUN] = OPT_RUN, [ENH_RANDO] = OPT_RANDO, [ENH_SEED_FIXED] = OPT_SEED,
                               [ENH_RSTART] = OPT_RSTART, [ENH_PROG] = OPT_PROG, [ENH_STARS] = OPT_STARS, [ENH_DIFF] = OPT_DIFF, [ENH_LAYOUT] = OPT_LAYOUT, [ENH_LIVES] = OPT_LIVES,
                               [ENH_MENU] = OPT_MENU, [ENH_COOP] = OPT_COOP,
                               [ENH_P2] = OPT_P2, [ENH_P3] = OPT_P3, [ENH_P4] = OPT_P4 };
    return which >= 0 && which < (int)(sizeof map / sizeof map[0]) ? map[which] : -1;
}
int  dizzy_enh_get(int which) { int o = enh_opt(which); return o < 0 ? 0 : opt_get(o); }
void dizzy_enh_set(int which, int v) { int o = enh_opt(which); if (o >= 0) opt_set(o, v); }
unsigned long dizzy_enh_seed(void) { return s_opt_seed; }
void dizzy_enh_set_seed(unsigned long seed)
{
    s_opt_seed = seed > 0xFFFFFFFFul ? 0 : seed;
    dizzy_rando_configure(s_opt_rando, (uint32_t)s_opt_seed, s_opt_rstart, s_opt_prog, s_opt_stars * 50);
}
void dizzy_enh_save_ini(void) { opt_save(); }
const char *dizzy_enh_user_path(const char *name, char *buf, size_t cap)
{
    const char *slash = strrchr(s_ini_path, '/');
    if (!slash) { snprintf(buf, cap, "%s", name); return buf; }
    snprintf(buf, cap, "%.*s/%s", (int)(slash - s_ini_path), s_ini_path, name);
    return buf;
}

/* The runner's start menu is replaced by the in-game new-game page (dizzy_menu.c,
 * shown while start_menu = 1); F10 still opens this panel. */
static int opt_startup(void) { return 0; }
static void opt_start(void)
{
    if (s_opt_coop) dizzy_coop_host_start(s_ini_path);   /* partners join with Start */
}
const GameOptions g_dizzy_options = {
    "FANTASTIC DIZZY OPTIONS", (int)(sizeof k_options / sizeof k_options[0]), k_options,
    opt_get, opt_set, opt_save, opt_startup, opt_start, opt_text,
};

/* ---- run: hold Z, or double-tap Left/Right (3-button pads) and keep holding ---- */
static void run_taps(void)
{
    uint8_t dir = (uint8_t)(pad() & (PAD_LEFT | PAD_RIGHT));
    uint8_t press = (uint8_t)(dir & ~s.prev_dir);
    s.prev_dir = dir;
    if (s.tap_timer) s.tap_timer--;
    if (s.tap_run && !(dir & s.tap_dir)) s.tap_run = 0;           /* let go: walk again */
    if (press == PAD_LEFT || press == PAD_RIGHT) {
        if (press == s.tap_dir && s.tap_timer) { s.tap_run = 1; s.tap_timer = 0; TRACE("run (double tap)\n"); }
        else { s.tap_dir = press; s.tap_timer = RUN_TAP_FRAMES; s.tap_run = 0; }
    }
}
static int running(void) { return s.tap_run || (pad() & (PAD_Z | PAD_X)); }   /* pad RB or the top button */

/* ---- hook dispatch ---- */
int dizzy_enh_hook(uint32_t pc)
{
    if (dizzy_menu_hook(pc)) return 1;    /* a page replaced the routine (pause, skipped content) */
    if (dizzy_rando_hook(pc)) return 1;   /* the randomizer replaced the routine */
    switch (pc) {
    case 0x00489Cu:                       /* damage: d0 (16.16) is about to be added to $8138 */
        if (s_opt_diff == 0) g_cpu.D[0] = (uint32_t)((int32_t)g_cpu.D[0] / 2);
        else if (s_opt_diff == 2) g_cpu.D[0] = (uint32_t)((int32_t)g_cpu.D[0] + (int32_t)g_cpu.D[0] / 2);
        return 0;
    case 0x000DB6u:                       /* new game: $DB0 just set the spare lives to 2 */
        { int l = dizzy_coop_start_lives(s_opt_lives); glue_poke16(0xFFFF8148u, (uint16_t)(l > 6 ? 6 : l)); }
        return 0;
    case 0x004052u:                       /* the lives screen just took a life ($404E) */
        if (dizzy_coop_start_lives(s_opt_lives) == LIVES_UNLIMITED)
            glue_poke16(0xFFFF8148u, (uint16_t)(glue_peek16(0xFFFF8148u) + 1));
        return 0;
    case 0x00050Au:                       /* gameplay frame start (after the V-int poll) */
        teleport_poll();
        {   /* dev: DIZZY_TEST_RAIN=1 keeps it raining at full strength ($8150 / $8152) */
            static int rain = -1;
            if (rain < 0) { const char *e = getenv("DIZZY_TEST_RAIN"); rain = e && *e == '1'; }
            if (rain) { glue_poke16(0xFFFF8150u, 600); glue_poke16(0xFFFF8152u, 0x70); }
        }
        {   /* dev: DIZZY_TEST_SEQ=<n>:<frames> starts sequence n ($8156: 1 scroll puzzle, 2 bubbles,
             * 4 mine cart, 5 castle siege, 9 Zaks' tower) after that many gameplay frames of this
             * process (every co-op player runs it); <n> = die kills Dizzy instead ($8138 = $40) */
            static long at = -2; static int seq, n;
            if (at == -2) {
                const char *e = getenv("DIZZY_TEST_SEQ"); at = -1;
                if (e && *e) { const char *c = strchr(e, ':'); seq = !strncmp(e, "die", 3) ? -1 : atoi(e); at = c ? atol(c + 1) : 300; }
            }
            if (at >= 0 && ++n >= at) {
                if (seq < 0) glue_poke16(0xFFFF8138u, 0x40); else glue_poke16(0xFFFF8156u, (uint16_t)seq);
                at = -1;
            }
        }
        {   /* dev: DIZZY_TEST_ITEM=<record>:<room>:<x>:<y>[,...] moves those records there after
             * 200 gameplay frames of this process (teleport in afterwards and pick them up) */
            static int n = -1;
            if (n < 0) n = getenv("DIZZY_TEST_ITEM") ? 1 : 0;
            if (n && ++n == 201) {
                const char *e = getenv("DIZZY_TEST_ITEM"); int r, room, x, y;
                while (e && sscanf(e, "%d:%d:%d:%d", &r, &room, &x, &y) == 4) {
                    if (r >= 0 && r < 62) {
                        uint32_t a = 0xFFFFAC62u + (uint32_t)r * 16u;
                        glue_poke16(a, (uint16_t)room); glue_poke16(a + 2, (uint16_t)x); glue_poke16(a + 4, (uint16_t)y);
                    }
                    e = strchr(e, ','); if (e) e++;
                }
                n = 0;
            }
        }
        run_taps();
        return 0;
    case 0x0013B2u:                       /* Dizzy movement, once per frame. Walking on the
                                             ground alternates between the walk ($1416/$144A)
                                             and the gravity-step ($142A/$145E) paths, so
                                             "walking" = not jumping and Left/Right held. */
        s.walking = !glue_peek16(R_JUMP) && (glue_peek8(0xFFFF800Eu) & 0x0Cu);
        return 0;
    case 0x0014AAu:                       /* walk step in d0 (16.16, signed) */
        if (s_opt_run && s.walking && running()) {
            int32_t d = (int32_t)g_cpu.D[0];
            if (s_lean_px < 0) { const char *e = getenv("DIZZY_RUN_LEAN"); s_lean_px = e && *e ? atoi(e) : 3; }
            s_lean_frame = s_host_frame; s_lean_dir = d < 0 ? -1 : 1;
            g_cpu.D[0] = (uint32_t)(d + d / 2);
        }
        return 0;
    case 0x0017C0u:                       /* animation advances one frame (a0 = script) */
        if (s_opt_run && s.walking && running() &&
            (g_cpu.A[0] == WALK_LEFT_SCRIPT || g_cpu.A[0] == WALK_RIGHT_SCRIPT)) {
            s.run_phase ^= 1;
            if (s.run_phase) {            /* one extra step every other frame -> 1.5x */
                uint32_t a0 = g_cpu.A[0];
                uint16_t idx = (uint16_t)(glue_peek16(R_ANIM_IDX) + 1);
                if (glue_peek16(a0 + 4u + 2u * idx) == 0xFFFF) idx = glue_peek16(a0 + 2u);
                glue_poke16(R_ANIM_IDX, idx);
            }
        }
        return 0;
    }
    return 0;
}

/* ---- save state blob ---- */
size_t dizzy_enh_state_size(void) { return sizeof s; }
void   dizzy_enh_state_save(void *dst) { memcpy(dst, &s, sizeof s); }
void   dizzy_enh_state_load(const void *src) { memcpy(&s, src, sizeof s); }
void   dizzy_enh_state_reset(void) { memset(&s, 0, sizeof s); }
