/*
 * dizzy_spec.c — GameSpec for Fantastic Dizzy (Codemasters, 1993), US/EU.
 *
 * ROM layout: flat 512 KB at $000000-$07FFFF, identity-mapped, no SRAM.
 * Boot/dispatch (from the 68K vector table — see game.toml):
 *   EntryPoint        = $000200
 *   VInt (VBlank ISR) = $000D4C
 *   HInt (HBlank ISR) = $000D46
 *
 * The game also executes code it unpacks into work RAM (first seen: the
 * Imploder block at ROM $068128 -> $FF0100, called from $000392).
 * recomp_call_addr() routes RAM targets to the interpreter running from live
 * WRAM, so no adapter work is needed for that here.
 */
#include "game_spec.h"
#include "genesis_runtime.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "genesis_host_mem.h"   /* glue_peek16: read guest RAM without bus side effects */
#include "dizzy_enh.h"
#include "dizzy_rando.h"
#include "dizzy_coop.h"
#include "dizzy_menu.h"
#include "game_video.h"

static void dizzy_call_entry_point(void) { recomp_call_addr(0x000200u); }
static void dizzy_call_vblank(void)      { recomp_call_addr(0x000D4Cu); }
static void dizzy_call_hblank(void)      { recomp_call_addr(0x000D46u); }

/* ---- Save states -------------------------------------------------------
 * The native build runs the game on a host fiber whose C stack cannot be
 * written to a file, so a state may only be captured where the guest can be
 * restarted from a fixed PC with nothing but RAM + CPU registers:
 *
 *   $000500  tst.w $8000.w / beq $500   <- main loop top (inline V-int poll)
 *
 * The main loop is the top level of the boot routine; every subroutine
 * (inventory screen, intro RAM code, room transitions) runs with A7 below
 * the initial SSP. So "A7 == initial SSP while polling" identifies exactly
 * the $500 poll. A load restarts the game fiber there. */
#define DIZZY_MAIN_LOOP_PC  0x000500u
#define DIZZY_INITIAL_SSP   0xFFFFFFFCu
static const uint8_t k_state_tag[8] = { 'D','Z','S','T', 0,0,0,1 };

static int    dizzy_state_at_boundary(void) { return g_cpu.A[7] == DIZZY_INITIAL_SSP; }
/* Blob: tag + enhancement state + randomizer state + run statistics (timer, items
 * found). Older saves (tag only, tag + enhancement state, or without the run part)
 * still load; the missing parts reset. */
static size_t dizzy_state_size_v1(void)     { return sizeof k_state_tag + dizzy_enh_state_size(); }
static size_t dizzy_state_size_v2(void)     { return dizzy_state_size_v1() + dizzy_rando_state_size(); }
static size_t dizzy_state_size_v3(void)     { return dizzy_state_size_v2() + dizzy_menu_state_size(); }
#define DIZZY_STATE_LIVES 8                 /* co-op: each player's lives (dizzy_coop_lives_save) */
static size_t dizzy_state_size(void)        { return dizzy_state_size_v3() + DIZZY_STATE_LIVES; }
static int dizzy_state_save(void *data, size_t size)
{
    if (size != dizzy_state_size()) return 0;
    memcpy(data, k_state_tag, sizeof k_state_tag);
    dizzy_enh_state_save((uint8_t *)data + sizeof k_state_tag);
    dizzy_rando_state_save((uint8_t *)data + dizzy_state_size_v1());
    dizzy_menu_state_save((uint8_t *)data + dizzy_state_size_v2());
    dizzy_coop_lives_save((uint8_t *)data + dizzy_state_size_v3());
    return 1;
}
static int dizzy_state_load(const void *data, size_t size, int apply)
{
    if (size < sizeof k_state_tag || memcmp(data, k_state_tag, sizeof k_state_tag)) return 0;
    size_t v1 = dizzy_state_size_v1();
    int lives = size == dizzy_state_size();
    int full = lives || size == dizzy_state_size_v3();
    if (!full && size != sizeof k_state_tag && size != v1 && !(size > v1 && dizzy_rando_state_size_ok(size - v1)))
        return 0;
    if (apply) {
        if (size >= v1) dizzy_enh_state_load((const uint8_t *)data + sizeof k_state_tag);
        else dizzy_enh_state_reset();
        if (full) dizzy_rando_state_load((const uint8_t *)data + v1, dizzy_rando_state_size());
        else if (size > v1) dizzy_rando_state_load((const uint8_t *)data + v1, size - v1);
        else dizzy_rando_state_reset();
        if (full) dizzy_menu_state_load((const uint8_t *)data + dizzy_state_size_v2(), 1);
        else dizzy_menu_state_reset();
        dizzy_coop_lives_load(lives ? (const uint8_t *)data + dizzy_state_size_v3() : NULL);
        dizzy_coop_rejoin();          /* co-op: the shared world wins over the loaded one */
    }
    return 1;
}

/* ---- Widescreen (16:9) -------------------------------------------------
 * The engine renders g_ws_margin extra pixels on each side; these hooks make
 * the game fill them. The game-side world (tile streaming, room redraw, object
 * culls, camera bounds) follows g_ws_target_margin -- the session's widescreen
 * margin -- on EVERY frame, so frames the gate renders at 4:3 (inventory,
 * pause, transitions) keep the off-screen columns current and the camera never
 * jumps when widening resumes. Both are 0 with widescreen off, so 4:3 sessions
 * are byte-identical.
 *
 * World: rooms are 32x32-px blocks, 6 tall, unpacked at $FF0100. Plane A is
 * 512 px wide and wraps. Camera X $FF8044 = clamp(Dizzy X - 150, 0, $804A)
 * with $804A = room width ($804C) - 321. */
typedef struct { uint32_t pc; uint8_t reg; uint16_t imm; int8_t side; } DizzyWsCull;
#include "dizzy_ws_sites.h"

#define RAM_CAM_MAX     0xFFFF804Au   /* room width - 321 (camera X upper clamp) */
#define RAM_ROOM_WIDTH  0xFFFF804Cu   /* room width in px */

static uint32_t s_last_wait_pc;     /* V-int wait loop the game last polled in */
static uint32_t s_owner_wait_pc;    /* last wait that is not a shared fade helper */
uint32_t dizzy_owner_wait_pc(void) { return s_owner_wait_pc; }   /* co-op: which screen */
uint32_t dizzy_last_wait_pc(void);

/* Shared fade/delay helpers: used by every screen (gameplay, inventory, story),
 * so they inherit the screen that called them. $1ED2 is the room setup that
 * precedes the gameplay fade-in (room entry, inventory close, game start). */
static int is_fade_helper(uint32_t pc)
{
    return pc == 0x000898u || pc == 0x0008B0u || pc == 0x0008EEu ||
           pc == 0x000908u || pc == 0x000BA0u;
}
uint32_t dizzy_last_wait_pc(void) { return s_last_wait_pc; }   /* co-op: fades too */
static int      s_redraw_armed;
static int      s_trace = -1;       /* DIZZY_WS_TRACE=1: log wait-loop changes */

/* Session margin for the game-side world. */
static int ws_m(void) { return g_ws_target_margin; }
/* Extra 32-px block columns needed on each side to cover the margin. */
static int ws_blocks(void) { return (ws_m() + 31) / 32; }
/* The room is wide enough to keep the camera `m` inside both edges. */
static int ws_room_fits(int m) { return glue_peek16(RAM_ROOM_WIDTH) >= 320 + 2 * m; }

static void set_word(uint32_t *reg, int v) { *reg = (*reg & 0xFFFF0000u) | (uint16_t)v; }

/* NZVC exactly as `cmp.w #src,dst` sets them (X untouched). */
static void set_cmp_w_flags(uint16_t dst, uint16_t src)
{
    uint16_t r = (uint16_t)(dst - src);
    uint16_t sr = g_cpu.SR & ~0x0Fu;
    if (!r) sr |= 1u << 2;
    if (r & 0x8000u) sr |= 1u << 3;
    if ((dst ^ src) & (dst ^ r) & 0x8000u) sr |= 1u << 1;
    if (src > dst) sr |= 1u << 0;
    g_cpu.SR = sr;
}

static int is_wait_loop(uint32_t pc)
{
    size_t lo = 0, hi = sizeof k_ws_polls / sizeof k_ws_polls[0];
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (k_ws_polls[mid] < pc) lo = mid + 1; else hi = mid;
    }
    return lo < sizeof k_ws_polls / sizeof k_ws_polls[0] && k_ws_polls[lo] == pc;
}

static const DizzyWsCull *find_cull(uint32_t pc)
{
    size_t lo = 0, hi = sizeof k_ws_cull / sizeof k_ws_cull[0];
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (k_ws_cull[mid].pc < pc) lo = mid + 1; else hi = mid;
    }
    return lo < sizeof k_ws_cull / sizeof k_ws_cull[0] && k_ws_cull[lo].pc == pc ? &k_ws_cull[lo] : NULL;
}

static int dizzy_instruction_hook(uint32_t pc)
{
    if (dizzy_enh_hook(pc)) return 1;     /* a game routine was replaced (randomizer) */
    if (dizzy_coop_hook(pc)) return 1;    /* replaced (co-op: a partner's song request) */
    const int m = ws_m();
    switch (pc) {
    case 0x000E18u:                       /* column streamer: d3 = plane cell offset,
                                             d4 = block offset (10 ahead / -1 behind) */
        if (m) {
            int k = ws_blocks(), d4 = (int16_t)g_cpu.D[4];
            if (d4 == 10)      { set_word(&g_cpu.D[4], d4 + k); set_word(&g_cpu.D[3], (int)g_cpu.D[3] + 4 * k); }
            else if (d4 == -1) { g_cpu.D[4] = (uint32_t)(d4 - k); set_word(&g_cpu.D[3], (int)g_cpu.D[3] - 4 * k); }
        }
        return 0;
    case 0x000E84u:                       /* room redraw: first column = camera - 32 */
        if (m) set_word(&g_cpu.D[0], (int16_t)g_cpu.D[0] - 32 * ws_blocks());
        return 0;
    case 0x000E8Eu:                       /* room redraw: runs once before the loop */
        s_redraw_armed = m != 0;
        return 0;
    case 0x000E92u:                       /* room redraw loop head: 12 columns -> 12+2k */
        if (s_redraw_armed) { set_word(&g_cpu.D[7], (int16_t)g_cpu.D[7] + 2 * ws_blocks()); s_redraw_armed = 0; }
        return 0;
    case 0x0033DAu:                       /* second redraw ($33CC): block index and */
    case 0x0033EAu:                       /* plane column both start at camera - 32 */
        if (m) set_word(&g_cpu.D[0], (int16_t)g_cpu.D[0] - 32 * ws_blocks());
        return 0;
    case 0x0033F4u:                       /* second redraw: runs once before the loop */
        s_redraw_armed = m != 0;
        return 0;
    case 0x0033F8u:                       /* second redraw loop head (also the inner
                                             row loop target; armed flag = first pass) */
        if (s_redraw_armed) { set_word(&g_cpu.D[7], (int16_t)g_cpu.D[7] + 2 * ws_blocks()); s_redraw_armed = 0; }
        return 0;
    case 0x004996u:                       /* rain ($4930) and the other falling drops ($49B2):
    case 0x0049C6u:                          d0 = a random X in 0..311, just before the +$80.
                                             Spread over the whole wide view (the same random
                                             number, so the game's RNG sequence is unchanged). */
        if (m) set_word(&g_cpu.D[0], (int)(g_cpu.D[0] & 0xFFFFu) * (312 + 2 * m) / 312 - m);
        return 0;
    case 0x001A5Eu:                       /* camera clamp result: d2 = camera X,
                                             d3 = Dizzy screen X */
        if (m && ws_room_fits(m)) {
            int cam = (int16_t)g_cpu.D[2], lo = m, hi = (int16_t)glue_peek16(RAM_CAM_MAX) - m;
            if (hi < lo) hi = lo;
            int c = cam < lo ? lo : cam > hi ? hi : cam;
            set_word(&g_cpu.D[3], (int16_t)g_cpu.D[3] + cam - c);
            set_word(&g_cpu.D[2], c);
        }
        return 0;
    default: {
        if (is_wait_loop(pc)) {
            if (pc != s_last_wait_pc) {
                if (s_trace < 0) { const char *e = getenv("DIZZY_WS_TRACE"); s_trace = e && *e == '1'; }
                if (s_trace) fprintf(stderr, "[ws] frame %llu wait $%06X -> $%06X\n",
                                     (unsigned long long)g_frame_count, s_last_wait_pc, pc);
                s_last_wait_pc = pc;
                if (!is_fade_helper(pc)) s_owner_wait_pc = pc;
            }
            return 0;
        }
        const DizzyWsCull *c = find_cull(pc);
        if (c && m) {
            int bound = c->side < 0 ? (int16_t)c->imm - m : (int16_t)c->imm + m;
            set_cmp_w_flags((uint16_t)g_cpu.D[c->reg], (uint16_t)bound);
        }
        return 0;
    }
    }
}

/* Widen while the screen that owns the current V-int wait is gameplay: the
 * main loop ($500) or the room setup before its fade-in ($1ED2). Fades inherit
 * their caller, so room transitions stay wide while the inventory, pause, lives
 * and intro screens (their own wait loops) stay 4:3. A slow gameplay frame
 * (main loop spanning several V-ints) still counts. Only in rooms wide enough
 * to keep the camera `margin` inside. */
static int dizzy_ws_frame_eligible(int extra_px)
{
    int gameplay = s_owner_wait_pc == DIZZY_MAIN_LOOP_PC || s_owner_wait_pc == 0x001ED2u;
    return gameplay && ws_room_fits(extra_px);
}

const GameSpec g_game_spec = {
    .display_name           = "Fantastic Dizzy",
    .load_settings          = dizzy_enh_load_settings,
    .on_frame_pre           = dizzy_enh_frame_pre,
    .video                  = &g_dizzy_coop_video,   /* co-op split screen (grid) */
    .options                = &g_dizzy_options,     /* F10 / pad Back+X */
    .feedback_context       = dizzy_rando_feedback_context,   /* random seeds replay the same */
    .logical_players        = 4,                    /* co-op: pads 1-4 (players 3-4 are pad-only) */
    .short_name             = "Dizzy",
    /* first run: fullscreen at the screen's own resolution; 1920x1080 when windowed */
    .display_default_mode   = 1,
    .display_default_w      = 1920,
    .display_default_h      = 1080,

    /* Fantastic Dizzy (USA, Europe) retail, CRC32 46447E7A, 512 KB. */
    .expected_rom_crc32     = 0x46447E7Au,
    .expected_rom_size      = 0x80000u,

    /* No disassembly, so static discovery will have holes. Keep the tier-3
     * interpreter floor on: a miss runs correctly on the interpreter and is
     * logged to floor_coverage.toml / dispatch_misses.toml for the next regen. */
    .tier3_floor_default    = 1,

    /* No battery SRAM; sram_start/end stay 0. */

    .call_entry_point       = dizzy_call_entry_point,
    .call_vblank            = dizzy_call_vblank,
    .call_hblank            = dizzy_call_hblank,
    .save_resume_pc         = NULL,
    .resume_main_loop_pc    = DIZZY_MAIN_LOOP_PC,

    .state_build_id         = "dizzy-native-1",
    .state_size             = dizzy_state_size,
    .state_save             = dizzy_state_save,
    .state_load             = dizzy_state_load,
    .state_at_boundary      = dizzy_state_at_boundary,
    .on_state_file          = dizzy_coop_state_file,  /* co-op: player 2's companion state */
    .call_periodic          = NULL,

    .instruction_hook       = dizzy_instruction_hook,
    .ws_frame_eligible      = dizzy_ws_frame_eligible,

    .commands               = NULL,
    .command_count          = 0,
};
