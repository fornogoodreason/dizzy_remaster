/*
 * dizzy_coop.c — drop-in / drop-out co-op.
 *
 * One game process per player, one shared world, one timeline.
 *
 *   main instance (slot 0, "host")  player 1, the window. Always running. It
 *       owns the shared world and the timeline (saves, loads, rewind), routes
 *       the other players' pads, and shows the split screen while partners are
 *       in. With nobody else in it runs exactly like single player.
 *   partner instances (slots 1..3, "guests")  players 2..4. Hidden processes
 *       started from a snapshot of the main instance when a player joins
 *       (Start on their pad, or F10), paced frame by frame by the host. They
 *       publish their picture and their Dizzy, and leave through F10 or after
 *       a game over; their carried items are dropped where they last could
 *       drop one (Dizzy's hut if nowhere).
 *
 * They meet in POSIX shared memory (CoopShm). Everything per player is a
 * CoopSlot, so the design holds up to COOP_MAX_PLAYERS (4); how many can be in
 * at once is COOP_VIEW_LIMIT. The split screen is a grid of 320x224 views whose
 * columns and rows are picked from the window's shape every frame (GameVideo
 * width() + height(): side by side, stacked, 2x2, ...); the runner scales the
 * whole canvas to the window.
 *
 * World sync (each gameplay frame, $50A): item records (room/X/Y, owner = who
 * carries it), permanent event flags (OR), door locks (AND), object and
 * character words (last writer), collected pickups (OR), stars/score/lives
 * (merged by delta). Only the host publishes the world (at start, after a
 * join with nobody else in, after a load or rewind); partners take it.
 *
 * Also: shared pause (Start injected at $ACE), the partner Dizzys as VDP host
 * sprites (respecting plane priority), one timeline (see CoopShm), one time of
 * day (tod_*), one weather (weather_*), the same room actors for players in the same room
 * (actors_sync) and one sound output (snd_*: one song, everyone's effects).
 * Not shared: mini-games.
 */
#include "dizzy_coop.h"
#include "dizzy_enh.h"
#include "dizzy_rando.h"

#include "genesis_runtime.h"
#include "genesis_host_mem.h"
#include "sim_step.h"
#include "input_map.h"
#include "game_video.h"
#include "rb_state.h"
#include "video/genesis_machine.h"
#include "video/genesis_dac.h"
#include "video/genesis_vdp.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

/* ---- the few operating-system calls co-op needs (Linux, Windows) ---- */
#ifdef _WIN32
static void nap_ns(long ns) { if (ns < 1000000) SwitchToThread(); else Sleep((DWORD)(ns / 1000000)); }
static uint32_t os_pid(void) { return (uint32_t)GetCurrentProcessId(); }
static int os_alive(uint32_t pid)
{
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return 0;
    DWORD r = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return r == WAIT_TIMEOUT;
}
static void os_stop(uint32_t pid, int hard)
{
    (void)hard;
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (h) { TerminateProcess(h, 1); CloseHandle(h); }
}
static int os_abs_path(const char *p) { return p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':'); }
#else
static void nap_ns(long ns) { struct timespec t = {0, ns}; nanosleep(&t, NULL); }
static uint32_t os_pid(void) { return (uint32_t)getpid(); }
static int os_alive(uint32_t pid) { return kill((pid_t)pid, 0) == 0; }
static void os_stop(uint32_t pid, int hard) { kill((pid_t)pid, hard ? SIGKILL : SIGTERM); }
static int os_abs_path(const char *p) { return p[0] == '/'; }
#endif

#define COOP_MAGIC   0x445A4350u   /* 'DZCP' */
#define COOP_VERSION 20u
#define COOP_MAX_PLAYERS 4
#define COOP_VIEW_LIMIT  4          /* players in at once: the views the canvas grid holds */
#define COOP_W 320
#define COOP_H 240
_Static_assert(15 * COOP_MAX_PLAYERS <= GVDP_HOST_PALETTE_SIZE, "partner colours must fit the host palette");

/* ---- what is shared ---- */
/* Permanent event flags: bytes only ever set (st.b) by absolute writes. */
static const uint16_t k_flags[] = {
    0x82B0, 0x82B1, 0x82BC, 0x82BD, 0x82C5, 0x82C8, 0x82CB, 0x82CC, 0x82CD, 0x82CE,
    0x82D0, 0x82D6, 0x82D7, 0x82D8, 0x82D9, 0x82DA,
    0x82DB, 0x82DD, 0x82DF, 0x82E0, 0x82E1, 0x82E2, 0x82E8, 0x82E9, 0x82EB, 0x82EF,
    0x82F0, 0x82F1, 0x82F7, 0x82F8, 0x82F9, 0x82FA, 0x82FB, 0x82FC, 0x82FD, 0x82FE,
    0x82FF, 0x8301, 0x8305, 0x8306, 0x8307, 0x8309, 0x830A,
};
/* Not a flag: $8300 is cleared at every room load ($FEA) and set each frame in
 * room 9 while the ham character is not done ($68DA); shared, it stuck on and
 * made room 9 skip the ham character for everyone ($68B2).
 * Not flags: $82D1-$82D4 are the cauldron's ingredient triggers, cleared through
 * a pointer at $85FC (the ingredient count $8310 below is what persists). Other
 * one-shot triggers ($82BA, $82BB, $82C3, $82C4, $82C7, $82D5, $82DC, $82DE) stay
 * per player: the item handler sets one, the receiving character's code clears it
 * once the thrown item lands and sets the permanent flag, which is shared.
 * tools/coop_world_scan.py, ram_writers.py and ram_readers.py list the writers. */
#define N_FLAGS (sizeof k_flags / sizeof k_flags[0])
/* Object and character words (last writer wins). */
static const uint16_t k_objw[] = {
    0x9EAC, 0x9EB4, 0x9EBC, 0x9EC4, 0x9ECC, 0x9ED4, 0x9EDC, 0x9F30,   /* door / lift objects */
    0xA278, 0xA284, 0xA28A, 0xA296, 0xA29C, 0xA2A8, 0xA2AE, 0xA2BA, 0xA2C0, 0xA2CC,
    0xA308, 0xA314,
    0x9F32, 0x9F34,                   /* trampet (item 50) */
    0x821E, 0x8220, 0x8222, 0x8224,   /* ham character: X, Y, phase, state (item 29, $6ACC) */
    0x81B6, 0x81B8,                   /* coin-bag character ($82BA, $9040-$9200) */
    0x811A,                           /* frog (item 25, read at $5D1E) */
    0x825A,                           /* straw: which side of the stool (item 30, $8856) */
    0x8310,                           /* cauldron: ingredients in ($861C) */
    0x8316,                           /* item 49 pile count ($7000) */
};
#define N_OBJW (sizeof k_objw / sizeof k_objw[0])

#define R_GOT     0xFFFFA31Au         /* pickups_taken */
#define R_LIVES   0xFFFF8148u
#define R_STARS   0xFFFF8112u
#define R_SCORE   0xFFFF8144u
#define R_LOCKS   0xFFFF9F3Cu         /* door_locks */
#define R_ROOM    0xFFFF80C2u
#define R_DIZZY_X 0xFFFF8086u
#define R_DIZZY_Y 0xFFFF808Au
#define R_SLOTS   0xFFFF82A2u         /* slot_in, slot1..3 */
#define R_DROPPED 0xFFFF82A0u
#define LIVES_MAX 9                   /* the lives screen shows one digit */
#define R_TOD_PHASE 0xFFFF80DEu      /* time of day: phase 0-3 (2-3 = night) */
#define R_TOD_COUNT 0xFFFF80E0u      /* frames to the next phase ($918; 3500 = $DAC) */
#define R_TOD_TABLE 0xFFFF8034u      /* room's day/night palette table; 0 = no sky, clock stops */
#define R_TOD_FADE  0xFFFF82AEu      /* palette fade to the new phase in progress */
#define TOD_PERIOD  0x0DAC
/* Weather ($49E6/$4930, every frame in every room): $8150 = rain frames left
 * (0 = dry), $8152 = rain strength (0 up to $70), $8154 = frames to the next
 * shower. A new shower's length and the next gap are rolled with the RNG ($B66),
 * so each player's game would rain at different times. */
#define R_WEATHER   0xFFFF8150u
#define WEATHER_N   3
/* Shamus (room 10, $6CF2): $81E4 state 0/1 = blocks Dizzy (recomputed from each
 * player's own X), 2/3 = flying off (set at $6F30 when the shamrock lands), 4 =
 * gone; $81E6/$81EA X/Y 16.16, $81EE animation, $81F4/$81F8 speeds. The item 49
 * handler needs state > 1 ($A624). No permanent flag records it. */
#define SHAMUS_ADDR  0xFFFF81E4u
#define SHAMUS_BYTES 0x18
#define HUT_ROOM  21                  /* Dizzy's hut: where items go when nothing else fits */

typedef struct {
    uint8_t  rec[62][6];
    uint8_t  owner[62];               /* 0 nobody, else slot + 1 of the carrier */
    uint8_t  flags[N_FLAGS];
    uint16_t objw[N_OBJW];
    uint8_t  got[128];                /* collected pickups bitmap ($A31A) */
    int16_t  lives, stars, score;     /* $8148, $8112 (remaining), $8144 */
    uint8_t  locks[16];               /* door locks ($9F3C, bit set = locked; keys only clear) */
    uint8_t  shamus[SHAMUS_BYTES];    /* Shamus ($81E4 state, X/Y, speeds); progress = state >= 2 */
    int16_t  tod_phase, tod_count;    /* time of day ($80DE phase 0-3, $80E0 frames to the next) */
    uint32_t tod_stamp;               /* host frame of the last shared tick (one tick per frame) */
    int16_t  weather[WEATHER_N];      /* $8150 rain left, $8152 strength, $8154 next shower */
    uint32_t weather_stamp;           /* host frame of the last shared step */
} CoopWorld;

/* The room's actors (enemies, platforms, animated scenery): 40 entries of $3A
 * bytes at $B1B6, type longword first (negative = end), copied from the room
 * record (+$28) at each room load ($9B18) and run every frame ($9B54). */
#define SFX_RING  32
#define ACT_ADDR  0xFFFFB1B6u
#define ACT_N     40
#define ACT_SIZE  0x3A
#define ACT_BYTES (ACT_N * ACT_SIZE + 4)
/* Pogie (room 1's creature, room code $5E60 -> $6018, skipped once caught,
 * $82EB): not an actor; he runs every frame in room 1, on or off screen. State
 * $834E-$8369 (X, Y 16.16, previous Y, vertical speed 16.16, direction,
 * animation, landed, jump) plus $82EA (kicked: an item that is not the cage
 * used on him, $4E8E; cleared when he lands, $616A). His catch rectangle $836A
 * is rebuilt from X/Y every frame ($5FF8). */
#define POGIE_ROOM  1
#define POGIE_ADDR  0xFFFF834Eu
#define POGIE_BYTES 0x1C
#define R_POGIE_KICKED 0xFFFF82EAu
#define R_POGIE_JUMP   0xFFFF8368u
#define R_POGIE_CAUGHT 0xFFFF82EBu

/* One player's Dizzy, as drawn this frame: colour indices (0 = transparent),
 * the 16 colours of its palette line and the sprite priority bit. */
#define GHOST_MAX 32
typedef struct {
    volatile uint32_t stamp;          /* coop frame it was captured; 0 = never */
    uint16_t room;
    int16_t  x, y;                    /* world X of the sprite's left edge, screen Y of its top */
    uint16_t w, h;
    uint8_t  ix[GHOST_MAX * GHOST_MAX];
    uint32_t pal[16];
    uint8_t  high;                    /* sprite priority: in front of high-priority tiles */
    uint8_t  line;                    /* CRAM palette line */
    uint16_t tile;                    /* VRAM tile of the sprite (sprite definition 0, +0) */
    int8_t   lean;                    /* running lean: pixels at the top of the sprite, signed by direction (0 none) */
    /* updated every frame, also while the game is in a menu */
    volatile uint32_t mode;           /* SCREEN_* */
    volatile uint16_t live_room;
} CoopGhost;
enum { SCREEN_OTHER, SCREEN_PLAY, SCREEN_MENU, SCREEN_PAUSE };

/* Slot life cycle. FREE -> JOINING (host: snapshot + process start; guest:
 * loading) -> IN -> OUT (game over shown, frozen) -> LEAVING (guest exits;
 * host drops its items) -> FREE. */
enum { SLOT_FREE, SLOT_JOINING, SLOT_IN, SLOT_OUT, SLOT_LEAVING };
typedef struct {
    volatile uint32_t state;
    volatile uint32_t pid;
    volatile uint32_t frame;          /* frames run (guests are paced to the host's) */
    volatile uint32_t since;          /* host frame of the last state change */
    volatile uint16_t pad;            /* this player's pad, written by the host */
    volatile int16_t  drop_room, drop_x, drop_y;   /* last spot an item could be dropped */
    /* lives are each player's own ($8148 of their game) */
    volatile int16_t  lives_now;      /* published by this player every play frame */
    volatile int16_t  lives_take;     /* lives a joining player took from this one (pending) */
    volatile int16_t  join_lives;     /* set by the host for a joiner: -1 = the option's full count, else that many */
    volatile int16_t  knock;          /* another player shoved this one: -1 to the left, 1 to the right, 0 none */
    CoopGhost ghost;
    /* sound effects this player's game asked for, played by the host ($739A8) */
    volatile uint32_t sfx_head;       /* written by this player */
    uint16_t sfx_id[SFX_RING];
    uint32_t sfx_frame[SFX_RING];     /* host frame of the request (stale ones are dropped) */
    volatile int32_t own_song;        /* last song this player's game asked for (-1 none) */
    /* this player's room actors, double buffered (act_front = the finished one) */
    volatile uint32_t act_front;
    volatile uint32_t act_stamp[2];   /* host frame it was published */
    volatile uint16_t act_room[2];
    volatile int16_t  act_cam[2];     /* camera X ($8044) of that frame: what this player runs */
    uint8_t act[2][ACT_BYTES];
    uint8_t pogie[2][POGIE_BYTES + 1]; /* Pogie's state + $82EA, with the actors */
    volatile uint32_t pogie_kicks;    /* kicks this player gave a Pogie someone else runs */
    volatile uint32_t vid_front;     /* picture buffer the host shows */
    uint32_t vid[2][COOP_H][COOP_W];
} CoopSlot;

typedef struct {
    uint32_t magic, version;
    volatile uint32_t lock;           /* pid of the holder, 0 = free */
    volatile uint32_t host_frame, host_pid;
    volatile uint32_t world_ready;
    volatile int32_t start_lives;     /* host's option, used by everyone at a new game */
    CoopWorld world;
    volatile uint32_t pause_want;     /* shared pause: any player sets/clears it */
    volatile uint32_t page_pause;     /* pause page (dizzy_menu.c): slot + 1 of the player in it */
    volatile uint32_t run_frames;     /* player 1's run timer (dizzy_menu.c) */
    volatile uint32_t found[2];       /* item records anyone picked up (dizzy_menu.c) */
    /* the one song that plays (on the host): the last player whose game changed song */
    volatile int32_t music_song;
    volatile uint32_t music_seq, music_by;
    /* the host's randomizer game (seed 0 = not randomized): partners show and use the same
     * seed, progression mode and start point; their item records come with the world */
    volatile uint32_t rando_seed;
    volatile int32_t rando_rs, rando_mode, rando_start, rando_set;
    /* One timeline (the host decides, the guests follow):
     *  - rewind: every host rewind snapshot is tagged with the host frame; each
     *    guest captures its own snapshot with the same tag (cap_tag) and
     *    restores it when the host restores that snapshot (restore_*);
     *  - state files: the host's save/load also saves/loads each guest's own
     *    state in "<file>.p<player>" (file_*). */
    volatile uint32_t cap_tag;
    volatile uint32_t restore_seq, restore_tag;
    volatile uint32_t file_seq, file_op;      /* 1 save, 2 load (or rejoin if no file) */
    char file_path[600];
    char join_path[600];              /* the host snapshot a joining player starts from */
    CoopSlot slot[COOP_MAX_PLAYERS];  /* [0] = the host */
} CoopShm;

static int      s_role;               /* 0 off, 1 host, 2 guest */
static int      s_slot;               /* this instance's slot */
static CoopShm *s_shm;
static CoopWorld s_last;              /* shared copy as of this instance's last sync */
static int      s_joined;             /* this instance has a synced view of the world */
static uint32_t s_guest_frames;
static int      s_back = 1;
static int      s_start_lives = 2;
/* this instance's view, as of its last Dizzy draw */
static uint32_t s_view_stamp;
static uint16_t s_view_room;
static int      s_view_cam;
/* guest join */
static int      s_join_pending;       /* waiting to load the host snapshot */
static int      s_place_pending;      /* loaded: move next to player 1 at the next $50A */
static uint32_t s_out_count;          /* frames on the game over screen */
static int      s_input_armed = 1;    /* partner: pad ignored until released once after joining */
static int      s_refresh_pending;    /* host: rebuild the room's items at the next $50A */
static void rec_write(int r, const uint8_t in[6]);
static int s_fresh_join;              /* partner: first sync after joining (personal items start fresh) */

#define ME (&s_shm->slot[s_slot])

static int alive(uint32_t pid) { return pid && os_alive(pid); }
static void lock(void)
{
    uint32_t me = os_pid();
    while (!__sync_bool_compare_and_swap(&s_shm->lock, 0u, me)) {
        uint32_t holder = s_shm->lock;
        if (holder && !alive(holder)) __sync_bool_compare_and_swap(&s_shm->lock, holder, 0u);
        nap_ns(20000);
    }
}
static void unlock(void) { __sync_lock_release(&s_shm->lock); }

/* ---- lives: each player's own ----
 * A new game gives every player the option's count. A player who joins a game already under way
 * takes one life from whoever has the most (a random one of them when equal) and starts with
 * that one; with unlimited lives, or nobody having a spare one, nothing is taken. */
static uint32_t s_play_start = 0xFFFFFFFFu;   /* host frame of the new game's first play frame */
static int s_new_game;                         /* host: a new game was set up, play not reached yet */
#define JOIN_FRESH_FRAMES 600u                 /* joins this soon after the start count as "from the start" */
/* Lives saved with player 1's game (dizzy_coop_lives_save / _load): what a player who was in the
 * saved game comes back with when joining after the load; -1 = nothing saved for that player. */
static int8_t s_saved_lives[COOP_MAX_PLAYERS] = { -1, -1, -1, -1 };
/* Host, before player k+1's join snapshot: -> -2 cannot join (nobody has a life to give),
 * else the lives to start with (-1 = the option's full count); *donor = who gives one, or -1. */
static void coop_notice(const char *text);
/* Notices about a player, in the game's language ($801E); the notice font has capitals only. */
enum { NOTE_NO_LIVES, NOTE_JOINED, NOTE_LEFT, NOTE_OUT, NOTE_KINDS };
static void player_notice(int kind, int player)
{
    static const char *const k_msg[NOTE_KINDS][5] = {
        { "PLAYER %d CANNOT JOIN: NO SPARE LIVES", "JOUEUR %d: IMPOSSIBLE, PLUS DE VIES", "SPIELER %d KANN NICHT REIN: KEINE LEBEN",
          "JUGADOR %d NO PUEDE ENTRAR: SIN VIDAS", "GIOCATORE %d NON ENTRA: SENZA VITE" },
        { "PLAYER %d JOINED", "LE JOUEUR %d EST ENTRE", "SPIELER %d IST DABEI", "EL JUGADOR %d HA ENTRADO", "IL GIOCATORE %d E ENTRATO" },
        { "PLAYER %d LEFT", "LE JOUEUR %d EST PARTI", "SPIELER %d IST GEGANGEN", "EL JUGADOR %d SE HA IDO", "IL GIOCATORE %d E USCITO" },
        { "PLAYER %d IS OUT OF LIVES", "LE JOUEUR %d N'A PLUS DE VIES", "SPIELER %d HAT KEINE LEBEN MEHR", "EL JUGADOR %d NO TIENE VIDAS", "IL GIOCATORE %d NON HA PIU VITE" } };
    unsigned lang = glue_peek16(0xFFFF801Eu);
    char t[48];
    snprintf(t, sizeof t, k_msg[kind][lang < 5 ? lang : 0], player);
    coop_notice(t);
}
static int join_pick(int k, int *donor)
{
    *donor = -1;
    if (s_saved_lives[k] >= 0) return s_saved_lives[k];
    int fresh = s_new_game || (s_play_start != 0xFFFFFFFFu && s_shm->host_frame - s_play_start < JOIN_FRESH_FRAMES);
    if (fresh || s_shm->start_lives > 6) return -1;
    int best = 0, cand[COOP_MAX_PLAYERS], nc = 0;
    for (int p = 0; p < COOP_MAX_PLAYERS; p++) {
        if (p == k || (p && s_shm->slot[p].state != SLOT_IN)) continue;
        int l = p ? s_shm->slot[p].lives_now - s_shm->slot[p].lives_take : (int)(int16_t)glue_peek16(0xFFFF8148u) - s_shm->slot[0].lives_take;
        if (l > best) { best = l; nc = 0; }
        if (l == best && l > 0) cand[nc++] = p;
    }
    if (!nc) return -2;
    *donor = cand[rand() % nc];
    return 1;
}
static void join_commit(int k, int lives, int donor)   /* the snapshot is taken: player k+1 joins */
{
    s_shm->slot[k].join_lives = (int16_t)lives;
    s_saved_lives[k] = -1;
    if (donor >= 0) {
        __sync_fetch_and_add(&s_shm->slot[donor].lives_take, 1);
        fprintf(stderr, "[coop] player %d joins with a life from player %d\n", k + 1, donor + 1);
    }
}
void dizzy_coop_lives_save(uint8_t out[8])
{
    memset(out, 0xFF, 8);
    if (!s_shm || !s_role) return;
    if (s_role == 2) { out[s_slot] = (uint8_t)glue_peek16(0xFFFF8148u); return; }
    out[0] = (uint8_t)glue_peek16(0xFFFF8148u);
    for (int k = 1; k < COOP_MAX_PLAYERS; k++)
        if (s_shm->slot[k].state == SLOT_IN) out[k] = (uint8_t)(s_shm->slot[k].lives_now < 0 ? 0 : s_shm->slot[k].lives_now);
}
void dizzy_coop_lives_load(const uint8_t *in)           /* NULL: a save without them */
{
    if (s_role == 2) return;                            /* (a partner's own lives are in its own state) */
    for (int k = 1; k < COOP_MAX_PLAYERS; k++) {
        int in_now = s_shm && s_role == 1 && s_shm->slot[k].state == SLOT_IN;   /* comes back through its own file */
        s_saved_lives[k] = (!in || in[k] == 0xFF || in_now) ? -1 : (int8_t)(in[k] > 9 ? 9 : in[k]);
    }
}
/* ---- a shove: the action button on top of another player ----
 * The player pressing B (action) while their Dizzy overlaps another one in the same room sends
 * that one flying away from them and leaves him dizzy, the way the leprechaun and other
 * creatures do ($6B30 / $6D40), timed with his action animation: a jump arc ($80A2 = 2 left / 3 right, $809A up), the fall
 * counter $80DA over $28 so the landing ($19B6) plays the dizzy animation and holds him for
 * $64 frames ($80DC). The request crosses in the victim's slot; his own game applies it. */
static void shove_frame(void)
{
    if (!s_shm) return;
    /* our own: someone shoved us */
    int k = __sync_lock_test_and_set(&ME->knock, 0);
    if (k && !glue_peek16(0xFFFF80ACu) && !glue_peek16(0xFFFF80DCu) && !glue_peek16(0xFFFF80B6u) &&
        !glue_peek8(0xFFFF82ADu) && !glue_peek16(0xFFFF8156u)) {
        glue_poke32(0xFFFF809Au, 0xFFFD0000u);            /* up at 3 a frame */
        glue_poke16(0xFFFF80A2u, k > 0 ? 3 : 2);          /* the arc, away from the other player */
        glue_poke16(0xFFFF80A8u, (uint16_t)(k > 0 ? 1 : -1));
        glue_poke16(0xFFFF80A6u, 0);
        glue_poke16(0xFFFF80DAu, 0x2A);
        glue_poke32(0xFFFF809Eu, k > 0 ? 0x00001852u : 0x0000183Eu);
        glue_poke16(0xFFFF80C4u, 0); glue_poke16(0xFFFF80C6u, 0xFFFF);   /* ($178A: restart the animation) */
        fprintf(stderr, "[coop] player %d is shoved to the %s\n", s_slot + 1, k > 0 ? "right" : "left");
    }
    /* B on top of somebody: at the moment the action animation reaches down, where the game
       itself acts ($245A: phase $80AC = 2, animation frame 3, $82AC goes from 0 to $FF) */
    static uint8_t prev_done;
    uint8_t done = glue_peek16(0xFFFF80ACu) == 2 ? glue_peek8(0xFFFF82ACu) : 0;
    int press = done && !prev_done;
    prev_done = done;
    if (press && getenv("DIZZY_COOP_TRACE")) fprintf(stderr, "[coop] player %d acts (mode %u)\n", s_slot + 1, (unsigned)ME->ghost.mode);
    if (!press || glue_peek16(0xFFFF80DCu) || glue_peek16(0xFFFF80B6u) || glue_peek16(0xFFFF8156u)) return;
    const CoopGhost *me = &ME->ghost;
    if (!me->stamp || me->mode != SCREEN_PLAY) return;
    for (int p = 0; p < COOP_MAX_PLAYERS; p++) {
        if (p == s_slot || (p && s_shm->slot[p].state != SLOT_IN)) continue;
        const CoopGhost *g = &s_shm->slot[p].ghost;
        if (!g->stamp || g->mode != SCREEN_PLAY || g->live_room != me->live_room || g->room != me->room) continue;
        int dx = g->x - me->x, dy = g->y - me->y;
        if (getenv("DIZZY_COOP_TRACE")) fprintf(stderr, "[coop] B by player %d near player %d: dx %d dy %d\n", s_slot + 1, p + 1, dx, dy);
        if (dx < -20 || dx > 20 || dy < -20 || dy > 20) continue;   /* (the sprites are 24 wide: well overlapped) */
        int dir = dx > 0 ? 1 : dx < 0 ? -1 : (rand() & 1) ? 1 : -1;
        __sync_lock_test_and_set(&s_shm->slot[p].knock, (int16_t)dir);
        fprintf(stderr, "[coop] player %d shoves player %d\n", s_slot + 1, p + 1);
    }
}
static void lives_frame(void)                  /* every player, every play frame */
{
    if (!s_shm) return;
    if (s_role == 1 && s_new_game) { s_new_game = 0; s_play_start = s_shm->host_frame; }
    int l = (int16_t)glue_peek16(0xFFFF8148u);
    int take = __sync_lock_test_and_set(&ME->lives_take, 0);
    if (take > 0) {
        l = l - take < 0 ? 0 : l - take;
        glue_poke16(0xFFFF8148u, (uint16_t)l);
        fprintf(stderr, "[coop] player %d gave %d life: %d left\n", s_slot + 1, take, l);
    }
    ME->lives_now = (int16_t)l;
}

int dizzy_coop_role(void) { return s_role; }

/* ---- run timer and items found (dizzy_menu.c) ---- */
uint32_t dizzy_coop_run_frames(uint32_t local)
{
    if (!s_shm) return local;
    if (s_role == 1) { s_shm->run_frames = local; return local; }
    return s_shm->run_frames;
}
/* ---- shared pause page (dizzy_menu.c) ----
 * One player at a time has the pause page; everyone else's game shows a
 * "paused" page until that player closes it. */
int dizzy_coop_pause_claim(void)
{
    if (!s_shm) return 1;
    lock();
    int ok = s_shm->page_pause == 0 || s_shm->page_pause == (uint32_t)s_slot + 1;
    if (ok) s_shm->page_pause = (uint32_t)s_slot + 1;
    unlock();
    return ok;
}
void dizzy_coop_pause_release(void)
{
    if (!s_shm) return;
    lock();
    if (s_shm->page_pause == (uint32_t)s_slot + 1) s_shm->page_pause = 0;
    unlock();
}
int dizzy_coop_paused_by(void)
{
    if (!s_shm) return 0;
    uint32_t p = s_shm->page_pause;
    return p && p != (uint32_t)s_slot + 1 ? (int)p : 0;
}

void dizzy_coop_share_found(uint32_t found[2])
{
    if (!s_shm) return;
    for (int i = 0; i < 2; i++) {
        if (found[i] & ~s_shm->found[i]) __sync_fetch_and_or(&s_shm->found[i], found[i]);
        found[i] |= s_shm->found[i];
    }
}
void dizzy_coop_run_reset(const uint32_t found[2])
{
    if (!s_shm || s_role != 1) return;
    s_shm->found[0] = found[0]; s_shm->found[1] = found[1];
    s_new_game = 1;                   /* (new game: joins in its first seconds get the full lives) */
    memset(s_saved_lives, -1, sizeof s_saved_lives);
}
int dizzy_coop_slot(void) { return s_role ? s_slot : 0; }

void dizzy_coop_rando_publish(uint32_t seed, int random_start, int mode, int start)
{
    if (s_role != 1 || !s_shm) return;
    s_shm->rando_seed = seed;
    s_shm->rando_rs = random_start;
    s_shm->rando_mode = mode;
    s_shm->rando_start = start;
    s_shm->rando_set = 1;
}
int dizzy_coop_rando_host(uint32_t *seed, int *random_start, int *mode, int *start)
{
    if (s_role != 2 || !s_shm || !s_shm->rando_set) return 0;
    *seed = s_shm->rando_seed;
    *random_start = s_shm->rando_rs;
    *mode = s_shm->rando_mode;
    *start = s_shm->rando_start;
    return 1;
}

void dizzy_coop_set_start_lives(int lives)
{
    s_start_lives = lives;
    if (s_role == 1 && s_shm) s_shm->start_lives = lives;
}
int dizzy_coop_start_lives(int local)
{
    if (s_role == 2 && s_shm && s_shm->magic == COOP_MAGIC) return (int)s_shm->start_lives;
    return local;
}
/* After a state load: the host's restored world becomes the shared one (only
 * the host publishes it); a guest takes it. */
void dizzy_coop_rejoin(void)
{
    if (!s_role) return;
    s_joined = 0;
    if (s_role == 1 && s_shm) s_shm->world_ready = 0;
}
static uint32_t coop_clock(void) { return s_role == 1 ? s_shm->host_frame : s_guest_frames; }

/* Partners that are in (playing or showing their game over). */
static int slot_in(int k)
{
    if (!s_shm || k <= 0 || k >= COOP_MAX_PLAYERS) return 0;
    uint32_t st = s_shm->slot[k].state;
    return (st == SLOT_IN || st == SLOT_OUT) && alive(s_shm->slot[k].pid);
}
static int partners_in(void)
{
    int n = 0;
    for (int k = 1; k < COOP_MAX_PLAYERS; k++) n += slot_in(k);
    return n;
}

struct GVDP;
static void ghost_sprites(void *user, const struct GVDP *v, const GVDPSpriteLayer *layer);
static int coop_open(int role, int slot, const char *name)
{
#ifdef _WIN32
    char wname[96];
    snprintf(wname, sizeof wname, "Local\\%s", name[0] == '/' ? name + 1 : name);
    HANDLE map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                    (DWORD)((uint64_t)sizeof(CoopShm) >> 32), (DWORD)sizeof(CoopShm), wname);
    s_shm = map ? MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(CoopShm)) : NULL;   /* (kept open) */
    if (!s_shm) { fprintf(stderr, "[coop] shared memory %s unavailable; co-op off\n", name); return 0; }
#else
    int fd = shm_open(name, O_RDWR | O_CREAT, 0600);
    if (fd < 0 || ftruncate(fd, (off_t)sizeof(CoopShm)) != 0) {
        fprintf(stderr, "[coop] shared memory %s unavailable; co-op off\n", name);
        if (fd >= 0) close(fd);
        return 0;
    }
    s_shm = mmap(NULL, sizeof(CoopShm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (s_shm == MAP_FAILED) { s_shm = NULL; return 0; }
#endif
    s_role = role; s_slot = slot;
    if (role == 1) {                  /* the host owns the block: start clean */
        memset((void *)s_shm, 0, offsetof(CoopShm, slot));
        for (int k = 0; k < COOP_MAX_PLAYERS; k++)
            memset((void *)&s_shm->slot[k], 0, offsetof(CoopSlot, vid));
        s_shm->magic = COOP_MAGIC; s_shm->version = COOP_VERSION;
        s_shm->host_pid = os_pid();
        s_shm->slot[0].pid = os_pid();
        s_shm->slot[0].state = SLOT_IN;
        s_shm->start_lives = s_start_lives;
        s_shm->music_song = -1;
        for (int k = 0; k < COOP_MAX_PLAYERS; k++) s_shm->slot[k].own_song = -1;
        /* players 2-4 come from ports 2..4; let X/Y/Z through (player 2: keyboard too) */
        g_input_map.p[1].device = INPUT_DEV_KEYBOARD | INPUT_DEV_GAMEPAD;
        for (int k = 1; k < COOP_MAX_PLAYERS && k < INPUT_MAX_PLAYERS; k++) {
            g_input_map.p[k].pad_type = PAD_6BUTTON;      /* run and the shoulder buttons for everyone */
            g_input_map.p[k].device |= INPUT_DEV_GAMEPAD;
        }
    } else {
        for (int i = 0; i < 500 && s_shm->magic != COOP_MAGIC; i++) { nap_ns(10000000); }
    }
    /* (the partner Dizzys are drawn by ghost_sprites, called from dizzy_enh.c's sprite hook) */
    fprintf(stderr, "[coop] %s (player %d) via %s\n", role == 1 ? "main instance" : "partner", slot + 1, name);
    return 1;
}

/* ---- processes (Linux) ---- */
#ifdef __linux__
#include <sys/prctl.h>
#include <sys/wait.h>
#include <limits.h>
extern char **environ;
static char  s_shm_name[64];
static char  s_dir[PATH_MAX];         /* folder of enhancements.ini (host) */
static pid_t s_child[COOP_MAX_PLAYERS];
static void coop_cleanup(void)
{
    /* Partners wait for our next frame (up to 30 s each); LEAVING ends that
     * wait at once, SIGTERM covers the rest, SIGKILL anything still there after 2 s. */
    if (s_shm && s_role == 1)
        for (int k = 1; k < COOP_MAX_PLAYERS; k++)
            if (s_child[k] > 0) s_shm->slot[k].state = SLOT_LEAVING;
    __sync_synchronize();
    for (int k = 1; k < COOP_MAX_PLAYERS; k++)
        if (s_child[k] > 0) kill(s_child[k], SIGTERM);
    for (int k = 1; k < COOP_MAX_PLAYERS; k++) {
        if (s_child[k] <= 0) continue;
        int i = 0;
        while (waitpid(s_child[k], NULL, WNOHANG) == 0 && i++ < 200) { nap_ns(10000000); }
        if (i > 200) { kill(s_child[k], SIGKILL); waitpid(s_child[k], NULL, 0); }
        s_child[k] = 0;
    }
    if (s_shm_name[0]) { shm_unlink(s_shm_name); s_shm_name[0] = 0; }
}
static int copy_file(const char *from, const char *to)
{
    FILE *a = fopen(from, "rb"); if (!a) return 0;
    FILE *b = fopen(to, "wb");   if (!b) { fclose(a); return 0; }
    char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, n, b);
    fclose(a); fclose(b); return 1;
}
static void reap_children(void)
{
    for (int k = 1; k < COOP_MAX_PLAYERS; k++)
        if (s_child[k] > 0 && waitpid(s_child[k], NULL, WNOHANG) == s_child[k]) s_child[k] = 0;
}

/* Start player k+1's hidden game: same executable and arguments, headless,
 * in <dir>/coop_p<k+1>/, starting from the join snapshot. */
static int spawn_partner(int k)
{
    char gdir[PATH_MAX + 32], gini[PATH_MAX + 64], glog[PATH_MAX + 64], gset[PATH_MAX + 64], exe[PATH_MAX], src[PATH_MAX + 32];
    snprintf(gdir, sizeof gdir, "%s/coop_p%d", s_dir, k + 1);
    mkdir(gdir, 0755);
    snprintf(gini, sizeof gini, "%s/enhancements.ini", gdir);
    snprintf(glog, sizeof glog, "%s/partner.log", gdir);
    snprintf(src, sizeof src, "%s/enhancements.ini", s_dir);
    copy_file(src, gini);
    snprintf(gset, sizeof gset, "%s/settings.ini", gdir);
    {   /* partners keep no rewind history of their own: the host's rewind drives them */
        FILE *f = fopen(gset, "w");
        if (f) { fputs("[rewind]\nenabled = 0\n", f); fclose(f); }
    }
    ssize_t el = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (el <= 0) { fprintf(stderr, "[coop] cannot find the executable\n"); return 0; }
    exe[el] = 0;
    static char cmd[8192];
    int fd = open("/proc/self/cmdline", O_RDONLY);
    ssize_t cl = fd >= 0 ? read(fd, cmd, sizeof cmd - 1) : -1;
    if (fd >= 0) close(fd);
    if (cl <= 0) return 0;
    cmd[cl] = 0;
    char *argv[64]; int argc = 0;
    argv[argc++] = exe;
    /* the same arguments minus automation (a partner never runs the host's script) */
    for (char *p = cmd + strlen(cmd) + 1; p < cmd + cl && argc < 60; p += strlen(p) + 1) {
        if (!strcmp(p, "--input-script") || !strncmp(p, "--capture", 9) || !strcmp(p, "--exit-at-frame")) {
            if (!strchr(p, '=') && p + strlen(p) + 1 < cmd + cl) p += strlen(p) + 1;   /* skip its value */
            continue;
        }
        argv[argc++] = p;
    }
    argv[argc++] = "--no-launcher";
    argv[argc] = NULL;
    static char e_name[96], e_dir[PATH_MAX + 64], e_slot[32], e_join[700];
    snprintf(e_name, sizeof e_name, "DIZZY_COOP_NAME=%s", s_shm_name);
    snprintf(e_dir, sizeof e_dir, "GENESIS_USER_DIR=%s", gdir);
    snprintf(e_slot, sizeof e_slot, "DIZZY_COOP_SLOT=%d", k);
    snprintf(e_join, sizeof e_join, "DIZZY_COOP_JOIN=%s", (const char *)s_shm->join_path);
    static char *envp[512]; int en = 0;
    for (char **e = environ; *e && en < 500; e++)
        if ((strncmp(*e, "DIZZY_COOP", 10) || !strncmp(*e, "DIZZY_COOP_TRACE=", 17)) && strncmp(*e, "GENESIS_USER_DIR=", 17) && strncmp(*e, "SDL_VIDEODRIVER=", 16) &&
            strncmp(*e, "SDL_RENDER_DRIVER=", 18) && strncmp(*e, "SDL_AUDIODRIVER=", 16) &&
            strncmp(*e, "GENESIS_OPTIONS_SNAPSHOT=", 25) && strncmp(*e, "GENESIS_WIDESCREEN", 18) &&
            strncmp(*e, "DIZZY_TELEPORT=", 15))
            envp[en++] = *e;
    envp[en++] = "DIZZY_COOP=guest"; envp[en++] = e_name; envp[en++] = e_dir; envp[en++] = e_slot; envp[en++] = e_join;
    envp[en++] = "SDL_VIDEODRIVER=dummy"; envp[en++] = "SDL_RENDER_DRIVER=software"; envp[en++] = "SDL_AUDIODRIVER=dummy";
    envp[en] = NULL;
    int logfd = open(glog, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid == 0) {                    /* only async-signal-safe calls until exec */
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent) _exit(0);
        if (chdir(gdir) != 0) _exit(126);
        if (logfd >= 0) { dup2(logfd, 1); dup2(logfd, 2); close(logfd); }
        execve(exe, argv, envp);
        _exit(127);
    }
    if (logfd >= 0) close(logfd);
    if (pid < 0) { fprintf(stderr, "[coop] cannot start player %d\n", k + 1); return 0; }
    s_child[k] = pid;
    fprintf(stderr, "[coop] starting player %d (pid %d, log %s)\n", k + 1, (int)pid, glog);
    return 1;
}

/* The main instance, ready for drop-in partners (no partner process yet). */
int dizzy_coop_host_start(const char *ini_path)
{
    if (s_role) return s_role == 1;
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", ini_path && *ini_path ? ini_path : "./enhancements.ini");
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0; else snprintf(dir, sizeof dir, ".");
    if (!realpath(dir, s_dir)) { fprintf(stderr, "[coop] cannot resolve %s\n", dir); return 0; }
    snprintf(s_shm_name, sizeof s_shm_name, "/dizzy_coop_%d", (int)getpid());
    if (!coop_open(1, 0, s_shm_name)) { s_shm_name[0] = 0; return 0; }
    atexit(coop_cleanup);
    return 1;
}
#elif defined(_WIN32)
/* ---- processes (Windows) ---- */
#include <limits.h>
#ifndef PATH_MAX
#define PATH_MAX 1024
#endif
static char   s_shm_name[64];
static char   s_dir[PATH_MAX];        /* folder of enhancements.ini (host) */
static HANDLE s_child[COOP_MAX_PLAYERS];
static HANDLE s_job;                  /* partners end with us, whatever happens */
static void coop_cleanup(void)
{
    if (s_shm && s_role == 1)
        for (int k = 1; k < COOP_MAX_PLAYERS; k++)
            if (s_child[k]) s_shm->slot[k].state = SLOT_LEAVING;
    __sync_synchronize();
    for (int k = 1; k < COOP_MAX_PLAYERS; k++) {
        if (!s_child[k]) continue;
        if (WaitForSingleObject(s_child[k], 2000) != WAIT_OBJECT_0) TerminateProcess(s_child[k], 1);
        CloseHandle(s_child[k]); s_child[k] = NULL;
    }
}
static int copy_file(const char *from, const char *to) { return CopyFileA(from, to, FALSE) != 0; }
static void reap_children(void)
{
    for (int k = 1; k < COOP_MAX_PLAYERS; k++)
        if (s_child[k] && WaitForSingleObject(s_child[k], 0) == WAIT_OBJECT_0) { CloseHandle(s_child[k]); s_child[k] = NULL; }
}
/* one command-line argument, quoted the way the C runtime reads it back */
static size_t cmd_arg(char *out, size_t cap, size_t n, const char *a)
{
    if (n && n < cap) out[n++] = ' ';
    if (n < cap) out[n++] = '"';
    for (const char *p = a; ; p++) {
        int bs = 0;
        while (*p == '\\') { bs++; p++; }
        if (!*p) { for (int i = 0; i < bs * 2 && n < cap; i++) out[n++] = '\\'; break; }
        if (*p == '"') { for (int i = 0; i < bs * 2 + 1 && n < cap; i++) out[n++] = '\\'; }
        else for (int i = 0; i < bs && n < cap; i++) out[n++] = '\\';
        if (n < cap) out[n++] = *p;
    }
    if (n < cap) out[n++] = '"';
    return n;
}
static size_t env_add(char *out, size_t cap, size_t n, const char *kv)
{
    size_t l = strlen(kv) + 1;
    if (n + l + 1 < cap) { memcpy(out + n, kv, l); n += l; }
    return n;
}
static int spawn_partner(int k)
{
    char gdir[PATH_MAX + 32], gini[PATH_MAX + 64], glog[PATH_MAX + 64], gset[PATH_MAX + 64], exe[PATH_MAX], src[PATH_MAX + 32];
    snprintf(gdir, sizeof gdir, "%s\\coop_p%d", s_dir, k + 1);
    CreateDirectoryA(gdir, NULL);
    snprintf(gini, sizeof gini, "%s\\enhancements.ini", gdir);
    snprintf(glog, sizeof glog, "%s\\partner.log", gdir);
    snprintf(src, sizeof src, "%s\\enhancements.ini", s_dir);
    copy_file(src, gini);
    snprintf(gset, sizeof gset, "%s\\settings.ini", gdir);
    {   /* partners keep no rewind history of their own: the host's rewind drives them */
        FILE *f = fopen(gset, "w");
        if (f) { fputs("[rewind]\nenabled = 0\n", f); fclose(f); }
    }
    DWORD el = GetModuleFileNameA(NULL, exe, sizeof exe - 1);
    if (!el || el >= sizeof exe - 1) { fprintf(stderr, "[coop] cannot find the executable\n"); return 0; }
    static char cmd[8192]; size_t cn = 0;
    cn = cmd_arg(cmd, sizeof cmd - 1, cn, exe);
    /* the same arguments minus automation (a partner never runs the host's script) */
    for (int i = 1; i < __argc; i++) {
        const char *p = __argv[i];
        if (!strcmp(p, "--input-script") || !strncmp(p, "--capture", 9) || !strcmp(p, "--exit-at-frame")) {
            if (!strchr(p, '=')) i++;                                      /* skip its value */
            continue;
        }
        /* a relative path (the ROM) still has to work from the partner's folder */
        char full[PATH_MAX];
        if (p[0] != '-' && GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES && GetFullPathNameA(p, sizeof full, full, NULL)) p = full;
        cn = cmd_arg(cmd, sizeof cmd - 1, cn, p);
    }
    cn = cmd_arg(cmd, sizeof cmd - 1, cn, "--no-launcher");
    cmd[cn] = 0;
    static char env[32768]; size_t en = 0;
    char *all = GetEnvironmentStringsA();
    for (const char *e = all; e && *e; e += strlen(e) + 1)
        if ((strncmp(e, "DIZZY_COOP", 10) || !strncmp(e, "DIZZY_COOP_TRACE=", 17)) && strncmp(e, "GENESIS_USER_DIR=", 17) && strncmp(e, "SDL_VIDEODRIVER=", 16) &&
            strncmp(e, "SDL_RENDER_DRIVER=", 18) && strncmp(e, "SDL_AUDIODRIVER=", 16) &&
            strncmp(e, "GENESIS_OPTIONS_SNAPSHOT=", 25) && strncmp(e, "GENESIS_WIDESCREEN", 18) &&
            strncmp(e, "DIZZY_TELEPORT=", 15))
            en = env_add(env, sizeof env, en, e);
    if (all) FreeEnvironmentStringsA(all);
    char kv[PATH_MAX + 700];
    en = env_add(env, sizeof env, en, "DIZZY_COOP=guest");
    snprintf(kv, sizeof kv, "DIZZY_COOP_NAME=%s", s_shm_name); en = env_add(env, sizeof env, en, kv);
    snprintf(kv, sizeof kv, "GENESIS_USER_DIR=%s", gdir); en = env_add(env, sizeof env, en, kv);
    snprintf(kv, sizeof kv, "DIZZY_COOP_SLOT=%d", k); en = env_add(env, sizeof env, en, kv);
    snprintf(kv, sizeof kv, "DIZZY_COOP_JOIN=%s", (const char *)s_shm->join_path); en = env_add(env, sizeof env, en, kv);
    en = env_add(env, sizeof env, en, "SDL_VIDEODRIVER=dummy");
    en = env_add(env, sizeof env, en, "SDL_RENDER_DRIVER=software");
    en = env_add(env, sizeof env, en, "SDL_AUDIODRIVER=dummy");
    env[en] = 0;
    /* No handles are inherited: a save file we have open (the join snapshot being written)
     * must not stay open in the partner, or it cannot be moved into place. The partner opens
     * its own log (dizzy_coop_init). */
    STARTUPINFOA si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    BOOL ok = CreateProcessA(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, env, gdir, &si, &pi);
    if (!ok) { fprintf(stderr, "[coop] cannot start player %d (error %lu)\n", k + 1, (unsigned long)GetLastError()); return 0; }
    if (!s_job) {
        s_job = CreateJobObjectA(NULL, NULL);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li; memset(&li, 0, sizeof li);
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (s_job) SetInformationJobObject(s_job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    if (s_job) AssignProcessToJobObject(s_job, pi.hProcess);
    ResumeThread(pi.hThread); CloseHandle(pi.hThread);
    s_child[k] = pi.hProcess;
    fprintf(stderr, "[coop] starting player %d (pid %lu, log %s)\n", k + 1, (unsigned long)pi.dwProcessId, glog);
    return 1;
}
int dizzy_coop_host_start(const char *ini_path)
{
    if (s_role) return s_role == 1;
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", ini_path && *ini_path ? ini_path : ".\\enhancements.ini");
    char *slash = strrchr(dir, '\\'), *fs = strrchr(dir, '/');
    if (fs > slash) slash = fs;
    if (slash) *slash = 0; else snprintf(dir, sizeof dir, ".");
    if (!GetFullPathNameA(dir, sizeof s_dir, s_dir, NULL)) { fprintf(stderr, "[coop] cannot resolve %s\n", dir); return 0; }
    snprintf(s_shm_name, sizeof s_shm_name, "/dizzy_coop_%lu", (unsigned long)GetCurrentProcessId());
    if (!coop_open(1, 0, s_shm_name)) { s_shm_name[0] = 0; return 0; }
    atexit(coop_cleanup);
    return 1;
}
#else
int dizzy_coop_host_start(const char *ini_path) { (void)ini_path; fprintf(stderr, "[coop] not supported on this platform\n"); return 0; }
static int  spawn_partner(int k) { (void)k; return 0; }
static void reap_children(void) {}
static char s_dir[8] = ".";
#endif

void dizzy_coop_init(void)
{
    const char *r = getenv("DIZZY_COOP");
    if (!r || !*r) return;
    const char *name = getenv("DIZZY_COOP_NAME");
    if (!name || !*name) name = "/dizzy_coop";
    if (!strcmp(r, "host")) {          /* scripted tests: partner started by hand as slot 1 */
        coop_open(1, 0, name);
#if defined(__linux__) || defined(_WIN32)
        if (s_role && getcwd(s_dir, sizeof s_dir) == NULL) s_dir[0] = 0;
#endif
    } else if (!strcmp(r, "guest")) {
        const char *sl = getenv("DIZZY_COOP_SLOT");
        int k = sl && *sl ? atoi(sl) : 1;
        if (k < 1 || k >= COOP_MAX_PLAYERS) k = 1;
#ifdef _WIN32
        if (getenv("GENESIS_USER_DIR")) {          /* started by the host: log in our own folder */
            if (!freopen("partner.log", "w", stderr)) { /* keep going without a log */ }
            else setvbuf(stderr, NULL, _IONBF, 0);
        }
#endif
        if (!coop_open(2, k, name)) return;
        const char *j = getenv("DIZZY_COOP_JOIN");
        if (j && *j) { s_join_pending = 1; ME->state = SLOT_JOINING; }
        else {                         /* started by hand: in from the title screen */
            ME->pid = os_pid(); ME->state = SLOT_IN; ME->since = s_shm->host_frame;
        }
    }
}

/* ---- joining and leaving (host side) ---- */
static int s_autojoin = -1;
static int dropin_requested[COOP_MAX_PLAYERS];
int dizzy_coop_player_state(int player)          /* 0 out, 1 in, 2 joining, 3 game over, 4 join requested */
{
    int k = player - 1;
    if (!s_shm || k < 0 || k >= COOP_MAX_PLAYERS) return 0;
    if (k == 0) return 1;
    switch (s_shm->slot[k].state) {
    case SLOT_JOINING: return 2;
    case SLOT_IN:      return 1;
    case SLOT_OUT:     return 3;
    case SLOT_FREE:    return dropin_requested[k] ? 4 : 0;   /* joins once player 1 plays */
    }
    return 0;
}
int dizzy_coop_max_players(void) { return COOP_VIEW_LIMIT; }

static void set_state(int k, uint32_t st)
{
    s_shm->slot[k].state = st;
    s_shm->slot[k].since = s_shm->host_frame;
}

/* Request a join for player k+1 (from its Start press or the options panel). */
void dizzy_coop_join(int player)
{
    int k = player - 1;
    if (s_role != 1 || k < 1 || k >= COOP_VIEW_LIMIT) return;
    if (s_shm->slot[k].state == SLOT_FREE) dropin_requested[k] = 1;
}
/* Ask player k+1 to leave; its items are dropped once its process is gone. */
/* Partner: leave from its own pause page (the host drops its items, as for OUT). */
void dizzy_coop_leave_self(void)
{
    if (s_role != 2 || !s_shm) return;
    ME->state = SLOT_LEAVING; ME->since = s_shm->host_frame;
}
void dizzy_coop_leave(int player)
{
    int k = player - 1;
    if (s_role != 1 || k < 1 || k >= COOP_MAX_PLAYERS) return;
    dropin_requested[k] = 0;
    uint32_t st = s_shm->slot[k].state;
    if (st == SLOT_IN || st == SLOT_OUT || st == SLOT_JOINING) {
        set_state(k, SLOT_LEAVING);
        fprintf(stderr, "[coop] player %d leaves\n", player);
    }
}

/* Put the items player k+1 carried back into the world: at its last spot where
 * an item could be dropped (the game's own drop offset), else in Dizzy's hut. */
static void drop_partner_items(int k)
{
    CoopWorld *S = &s_shm->world;
    CoopSlot *P = &s_shm->slot[k];
    int room = P->drop_room, x = P->drop_x, y = P->drop_y, n = 0;
    int fallback = room < 0 || (room == 0 && x == 0 && y == 0);
    lock();
    for (int r = 0; r < 62; r++) {
        if (S->owner[r] != k + 1) continue;
        int rr = fallback ? HUT_ROOM : room;
        int xx = fallback ? 380 + 22 * n : x + 18 * n;   /* side by side, not stacked */
        int yy = fallback ? 160 : y;
        S->rec[r][0] = (uint8_t)(rr >> 8); S->rec[r][1] = (uint8_t)rr;
        S->rec[r][2] = (uint8_t)(xx >> 8); S->rec[r][3] = (uint8_t)xx;
        S->rec[r][4] = (uint8_t)(yy >> 8); S->rec[r][5] = (uint8_t)yy;
        S->owner[r] = 0;
        rec_write(r, S->rec[r]);          /* also into player 1's game right away */
        memcpy(s_last.rec[r], S->rec[r], 6);
        s_refresh_pending = 1;
        n++;
        fprintf(stderr, "[coop] player %d's item %d dropped in room %d at %d,%d\n", k + 1, r, rr, xx, yy);
    }
    unlock();
}

static void host_slots(void)
{
    reap_children();
    /* dev: DIZZY_COOP_AUTOJOIN=N joins players 2..N as soon as player 1 plays (1 = player 2) */
    if (s_autojoin < 0) { const char *e = getenv("DIZZY_COOP_AUTOJOIN"); s_autojoin = e && *e ? atoi(e) : 0;
                          if (s_autojoin == 1) s_autojoin = 2; }
    {   /* a notice when a player comes in, runs out of lives or goes */
        static uint32_t was[COOP_MAX_PLAYERS];
        for (int k = 1; k < COOP_MAX_PLAYERS; k++) {
            uint32_t now = s_shm->slot[k].state;
            if (now == was[k]) continue;
            if (now == SLOT_IN && was[k] == SLOT_JOINING) player_notice(NOTE_JOINED, k + 1);
            else if (now == SLOT_OUT) player_notice(NOTE_OUT, k + 1);
            else if (now == SLOT_LEAVING && was[k] == SLOT_IN) player_notice(NOTE_LEFT, k + 1);
            was[k] = now;
        }
    }
    int join_pending = 0;     /* one join snapshot at a time: they share join_path */
    for (int k = 1; k < COOP_MAX_PLAYERS; k++)
        join_pending |= s_shm->slot[k].state == SLOT_JOINING && !s_shm->slot[k].pid;
    {   /* dev: DIZZY_COOP_LEAVE_AT=<host frame>:<player> (scripted leave tests) */
        static long at = -2; static int who;
        if (at == -2) { const char *e = getenv("DIZZY_COOP_LEAVE_AT"); at = -1;
                        if (e && *e) { at = atol(e); const char *c = strchr(e, ':'); who = c ? atoi(c + 1) : 2; } }
        if (at >= 0 && s_shm->host_frame >= (uint32_t)at) { dizzy_coop_leave(who); at = -1; }
    }
    for (int k = 1; k < COOP_MAX_PLAYERS; k++) {
        CoopSlot *P = &s_shm->slot[k];
        uint32_t age = s_shm->host_frame - P->since;
        switch (P->state) {
        case SLOT_FREE: {
            /* Start on that player's pad joins (once player 1 is playing) */
            static uint16_t prev[COOP_MAX_PLAYERS];
            uint16_t pad = genesis_sim_pad(k);
            int start = (pad & 0x80u) && !(prev[k] & 0x80u);
            prev[k] = pad;
            static uint8_t autojoined[COOP_MAX_PLAYERS];
            if (k < COOP_VIEW_LIMIT && (start || dropin_requested[k] || (k + 1 <= s_autojoin && !autojoined[k])))
                dropin_requested[k] = 1;
            uint32_t ow = 0; extern uint32_t dizzy_owner_wait_pc(void); ow = dizzy_owner_wait_pc();
            int jdonor = -1, jlives = 0;
            if (dropin_requested[k] && ow == 0x000500u && !join_pending && (jlives = join_pick(k, &jdonor)) == -2) {
                /* nobody has a spare life to give: this player cannot come in now */
                fprintf(stderr, "[coop] player %d cannot join: nobody has a life to give\n", k + 1);
                player_notice(NOTE_NO_LIVES, k + 1);
                dropin_requested[k] = 0; autojoined[k] = 1;
            }
            if (dropin_requested[k] && ow == 0x000500u && !join_pending) {
                /* snapshot player 1; the partner starts from it (on_state_file) */
                snprintf((char *)s_shm->join_path, sizeof s_shm->join_path, "%s/coop_join_p%d.state", s_dir, k + 1);
                remove((const char *)s_shm->join_path);
                extern int runner_save_state_file(const char *path);
                if (runner_save_state_file((const char *)s_shm->join_path)) {
                    join_commit(k, jlives, jdonor);
                    set_state(k, SLOT_JOINING);
                    P->pid = 0;
                    dropin_requested[k] = 0;
                    autojoined[k] = 1;
                    join_pending = 1;
                    fprintf(stderr, "[coop] player %d joins: snapshot %s\n", k + 1, (const char *)s_shm->join_path);
                }
            }
            break;
        }
        case SLOT_JOINING:
            if (P->pid && alive(P->pid)) break;                    /* loading */
            if (age > 60 * 20) {                                   /* never came up */
                fprintf(stderr, "[coop] player %d did not start; giving up\n", k + 1);
                set_state(k, SLOT_LEAVING);
            }
            break;
        case SLOT_IN:
            if (!alive(P->pid)) { fprintf(stderr, "[coop] player %d's game ended\n", k + 1); set_state(k, SLOT_LEAVING); }
            break;
        case SLOT_OUT:                                             /* game over shown */
            if (age > 60 * 4 || !alive(P->pid)) set_state(k, SLOT_LEAVING);
            break;
        case SLOT_LEAVING:
            if (P->pid && alive(P->pid)) {
                if (age == 120) os_stop(P->pid, 0);                 /* it did not exit by itself */
                if (age == 240) os_stop(P->pid, 1);
                if (age < 240) break;
            }
            drop_partner_items(k);
            P->pid = 0; P->ghost.stamp = 0; P->ghost.mode = SCREEN_OTHER; P->frame = 0; P->own_song = -1;
            set_state(k, SLOT_FREE);
            if (!partners_in()) s_shm->pause_want = 0;
            if (s_shm->page_pause == (uint32_t)k + 1) s_shm->page_pause = 0;
            break;
        }
    }
}

/* Host: a state file was written or loaded (GameSpec.on_state_file). */
void dizzy_coop_state_file(const char *path, int loaded)
{
    if (s_role != 1 || !s_shm || !path) return;
    if (loaded) { s_new_game = 0; s_play_start = 0xFFFFFFFFu; }       /* a loaded game is one under way (lives) */
    if (!loaded && !strcmp(path, (const char *)s_shm->join_path)) {   /* the join snapshot */
        for (int k = 1; k < COOP_MAX_PLAYERS; k++)
            if (s_shm->slot[k].state == SLOT_JOINING && !s_shm->slot[k].pid) {
                if (!spawn_partner(k)) set_state(k, SLOT_LEAVING);
                break;
            }
        return;
    }
    char abs[600];
    if (os_abs_path(path)) snprintf(abs, sizeof abs, "%s", path);
    else { char cwd[400]; if (!getcwd(cwd, sizeof cwd)) cwd[0] = 0; snprintf(abs, sizeof abs, "%s/%s", cwd, path); }
    memcpy((char *)s_shm->file_path, abs, sizeof abs);
    s_shm->file_op = loaded ? 2u : 1u;
    __sync_synchronize();
    s_shm->file_seq++;
    if (loaded) s_shm->world_ready = 0;              /* the loaded world is the shared one */
    if (partners_in()) fprintf(stderr, "[coop] partners %s %s.p<n>\n", loaded ? "load" : "save", abs);
}

/* ---- pacing and input (once per emulated frame) ---- */
/* Which screen the game is on, from the V-int wait loop it last polled. */
extern uint32_t dizzy_owner_wait_pc(void);
extern uint32_t dizzy_last_wait_pc(void);
static int screen_mode(void)
{
    uint32_t raw = dizzy_last_wait_pc();
    if ((raw == 0x0008EEu || raw == 0x000908u || raw == 0x000898u || raw == 0x0008B0u) &&
        dizzy_owner_wait_pc() == 0x000500u)
        return SCREEN_MENU;                            /* fading out of gameplay (inventory, door) */
    switch (dizzy_owner_wait_pc()) {
    case 0x000500u: case 0x001ED2u:                    return SCREEN_PLAY;   /* gameplay, room setup */
    case 0x005352u: case 0x005370u:                    return SCREEN_MENU;   /* inventory */
    case 0x00581Eu: case 0x0059F0u:                    return SCREEN_MENU;   /* message boxes */
    case 0x01236Cu: case 0x0123C0u: case 0x0123F0u:    return SCREEN_PAUSE;  /* pause ($1231E) */
    }
    return SCREEN_OTHER;
}

/* Shared pause: a pause or unpause by a player's own Start sets pause_want;
 * the others follow by pressing Start for themselves (at the pad read $ACE)
 * once they are on a screen where Start does that. Retries until it took. */
static int s_mode, s_inject, s_inject_cool;
static void pause_follow(void)
{
    static uint32_t prev_pc;
    uint32_t pc = dizzy_owner_wait_pc();
    int mode = screen_mode();
    int paused = mode == SCREEN_PAUSE, was = s_mode == SCREEN_PAUSE;
    int shared = s_role == 2 || partners_in();
    if (shared && !s_inject_cool) {                    /* this player's own Start */
        if (paused && !was) s_shm->pause_want = 1;
        if (prev_pc == 0x0123F0u && pc != 0x0123F0u) s_shm->pause_want = 0;   /* unpausing */
    }
    prev_pc = pc;
    s_mode = mode;
    ME->ghost.mode = (uint32_t)mode;
    ME->ghost.live_room = glue_peek16(R_ROOM);
    if (s_inject) s_inject--;
    if (s_inject_cool) { s_inject_cool--; return; }
    if (!shared) return;
    int want = s_shm->pause_want != 0;
    if ((want && mode == SCREEN_PLAY && pc == 0x000500u) || (!want && pc == 0x0123F0u)) {
        s_inject = 3; s_inject_cool = 45;
    }
}

/* ---- one timeline: rewind and state files (see CoopShm) ---- */
extern int runner_save_state_file(const char *path);
extern int runner_load_state_file(const char *path);
#define GUEST_RING 160
typedef struct { uint32_t tag; size_t len, cap; uint8_t *buf; } GuestSnap;
static GuestSnap s_ring[GUEST_RING];
static uint32_t  s_cap_done, s_restore_done, s_file_done;
static int       s_ring_next;

/* Guest, between ticks (on_frame_pre, scheduler fiber). */
static void guest_follow_timeline(void)
{
    if (s_shm->restore_seq != s_restore_done) {        /* host rewound: restore ours */
        s_restore_done = s_shm->restore_seq;
        uint32_t want = s_shm->restore_tag;
        GuestSnap *best = NULL;
        for (int i = 0; i < GUEST_RING; i++)
            if (s_ring[i].len && s_ring[i].tag <= want && (!best || s_ring[i].tag > best->tag)) best = &s_ring[i];
        if (best && genesis_rb_load(best->buf, best->len)) {
            fprintf(stderr, "[coop] rewound with the host to tag %u (ours %u)\n", want, best->tag);
            for (int i = 0; i < GUEST_RING; i++) if (s_ring[i].tag > best->tag) s_ring[i].len = 0;
            s_cap_done = s_shm->cap_tag;     /* no capture of a pre-rewind request */
        } else
            fprintf(stderr, "[coop] no snapshot for rewind tag %u (joined later); keeping our state\n", want);
        s_joined = 0;
        return;
    }
    if (s_shm->file_seq != s_file_done) {
        s_file_done = s_shm->file_seq;
        char path[640];
        snprintf(path, sizeof path, "%.600s.p%d", (const char *)s_shm->file_path, s_slot + 1);
        if (s_shm->file_op == 1) {
            if (!runner_save_state_file(path)) fprintf(stderr, "[coop] player %d save failed: %s\n", s_slot + 1, path);
        } else if (s_shm->file_op == 2 && access(path, R_OK) == 0) {
            if (!runner_load_state_file(path)) fprintf(stderr, "[coop] player %d load failed: %s\n", s_slot + 1, path);
        }
        s_joined = 0;                      /* (no file: stay here, take the loaded world) */
        return;
    }
    if (s_shm->cap_tag != s_cap_done) {                /* host took a rewind snapshot */
        s_cap_done = s_shm->cap_tag;
        GuestSnap *g = &s_ring[s_ring_next];
        size_t need = genesis_rb_bound();
        if (need > g->cap) { uint8_t *b = realloc(g->buf, need); if (!b) return; g->buf = b; g->cap = need; }
        g->len = genesis_rb_save(g->buf, g->cap);
        g->tag = s_cap_done;
        if (g->len) s_ring_next = (s_ring_next + 1) % GUEST_RING;
    }
}

/* Guest: start from the host's snapshot (once the file is complete). */
static int guest_join_load(void)
{
    const char *j = getenv("DIZZY_COOP_JOIN");
    for (int i = 0; i < 1000 && access(j, R_OK) != 0; i++) { nap_ns(10000000); }
    if (!runner_load_state_file(j)) {
        fprintf(stderr, "[coop] cannot load the join snapshot %s\n", j);
        return 0;
    }
    s_fresh_join = 1;                  /* our own rope, aqualung, flippers, trampet start fresh */
    /* an empty inventory: the snapshot's items belong to player 1 */
    for (int i = 0; i < 4; i++) glue_poke16(R_SLOTS + 2u * (uint32_t)i, 0xFFFF);
    glue_poke16(R_DROPPED, 0xFFFF);
    for (uint32_t a = 0xFFFF80CCu; a <= 0xFFFF80D4u; a += 2) glue_poke16(a, 0);   /* HUD flights */
    s_guest_frames = s_shm->host_frame;
    ME->frame = s_guest_frames;
    ME->pid = os_pid();
    ME->state = SLOT_IN; ME->since = s_shm->host_frame;
    s_joined = 0; s_place_pending = 1;
    s_input_armed = 0;                    /* the Start that asked to join must not pause us */
    s_cap_done = s_shm->cap_tag; s_restore_done = s_shm->restore_seq; s_file_done = s_shm->file_seq;
    fprintf(stderr, "[coop] player %d joined from %s\n", s_slot + 1, j);
    return 1;
}

void dizzy_coop_frame_pre(void)
{
    if (!s_role) return;
    if (s_role == 2 && s_join_pending) {
        s_join_pending = 0;
        if (!guest_join_load()) { ME->state = SLOT_LEAVING; exit(0); }
    }
    pause_follow();
    static uint16_t last = 0xFFFF; static int trace = -1;
    if (trace < 0) { const char *e = getenv("DIZZY_COOP_TRACE"); trace = e && *e == '1'; }
    uint16_t pv = s_role == 1 ? genesis_sim_pad(1) : ME->pad;
    if (trace && pv != last) { fprintf(stderr, "[coop] player %d frame %u pad %03X\n", s_slot + 1, coop_clock(), pv); last = pv; }
    if (s_role == 1) {
        host_slots();
        /* lockstep: wait for every partner that is playing to catch up */
        for (int k = 1; k < COOP_MAX_PLAYERS; k++) {
            CoopSlot *P = &s_shm->slot[k];
            for (int i = 0; i < 1000 && P->state == SLOT_IN && P->frame < s_shm->host_frame && alive(P->pid); i++) {
                nap_ns(500000);
            }
            P->pad = genesis_sim_pad(k);
        }
        __sync_synchronize();
        s_shm->host_frame++;
        s_shm->slot[0].frame = s_shm->host_frame;
    } else {
        /* leaving, or out: stop (the host shows our last picture, then drops our items) */
        for (;;) {
            uint32_t st = ME->state;
            if (st == SLOT_LEAVING || (s_shm->host_pid && !alive(s_shm->host_pid))) {
                fprintf(stderr, "[coop] player %d exits\n", s_slot + 1);
                exit(0);
            }
            if (st != SLOT_OUT) break;
            nap_ns(5000000);
        }
        /* run only frames the host has run; wait up to 30 s for the host */
        for (int i = 0; i < 60000 && s_shm->host_frame <= s_guest_frames &&
                        (!s_shm->host_pid || alive(s_shm->host_pid)) && ME->state != SLOT_LEAVING; i++) {
            nap_ns(500000);
        }
        s_guest_frames++;
        ME->frame = s_guest_frames;
        guest_follow_timeline();
        /* out of lives: our game over screen stays up a moment, then we are out */
        uint32_t ow = dizzy_owner_wait_pc();
        if (ow == 0x0041C8u || ow == 0x0041BAu) {
            if (++s_out_count == 90) { ME->state = SLOT_OUT; ME->since = s_shm->host_frame;
                                       fprintf(stderr, "[coop] player %d is out of lives\n", s_slot + 1); }
        } else s_out_count = 0;
    }
}

static uint16_t partner_pad(void)
{
    uint16_t p = ME->pad;
    if (!s_input_armed) { if (p) return 0; s_input_armed = 1; }
    return p;
}
uint16_t dizzy_coop_pad(uint16_t local)
{
    return s_role == 2 ? partner_pad() : local;
}

/* ---- world sync ---- */
static void rec_read(int r, uint8_t out[6])
{
    for (int i = 0; i < 6; i++) out[i] = glue_peek8(0xFFFFAC62u + 16u * (uint32_t)r + (uint32_t)i);
}
static void rec_write(int r, const uint8_t in[6])
{
    for (int i = 0; i < 6; i++) glue_poke8(0xFFFFAC62u + 16u * (uint32_t)r + (uint32_t)i, in[i]);
}
static int rec_room(const uint8_t b[6]) { return (b[0] << 8) | b[1]; }

static void drop_from_slots(int r)
{
    for (int i = 0; i < 4; i++)
        if (glue_peek16(R_SLOTS + 2u * (uint32_t)i) == (uint16_t)r) glue_poke16(R_SLOTS + 2u * (uint32_t)i, 0xFFFF);
}

static int16_t clampi(int v, int lo, int hi) { return (int16_t)(v < lo ? lo : v > hi ? hi : v); }
static void counters_read(CoopWorld *w)
{
    for (int i = 0; i < 128; i++) w->got[i] = glue_peek8(R_GOT + (uint32_t)i);
    w->lives = (int16_t)glue_peek16(R_LIVES);
    w->stars = (int16_t)glue_peek16(R_STARS);
    w->score = (int16_t)glue_peek16(R_SCORE);
}
static void counters_write(const CoopWorld *w)
{
    for (int i = 0; i < 128; i++)
        if (glue_peek8(R_GOT + (uint32_t)i) != w->got[i]) glue_poke8(R_GOT + (uint32_t)i, w->got[i]);
    glue_poke16(R_STARS, (uint16_t)w->stars);
    glue_poke16(R_SCORE, (uint16_t)w->score);
}
/* Merge this instance's changes since the last sync into the shared copy. */
static void counters_merge(CoopWorld *S)
{
    CoopWorld cur; counters_read(&cur);
    int dup = 0;                      /* pickups taken here and elsewhere since the last sync */
    for (int i = 0; i < 128; i++) {
        uint8_t mine = (uint8_t)(cur.got[i] & ~s_last.got[i]);
        uint8_t theirs = (uint8_t)(S->got[i] & ~s_last.got[i]);
        dup += __builtin_popcount(mine & theirs);
        S->got[i] |= cur.got[i];
    }
    int ds = cur.stars - s_last.stars;
    if (ds < 0 && dup) ds += dup < -ds ? dup : -ds;   /* count a doubly-taken star once */
    S->stars = clampi(S->stars + ds, 0, 250);
    S->score = (int16_t)(S->score + (cur.score - s_last.score));
    counters_write(S);
}

/* Where this player could drop an item right now: standing on the ground in
 * ordinary play ($80A6 grounded, not jumping, nothing in flight, no special
 * mode). The game's drop puts the item at Dizzy X+2, Y+8 ($3214). */
static void note_drop_spot(void)
{
    if (dizzy_owner_wait_pc() != 0x000500u) return;
    if (!glue_peek16(0xFFFF80A6u) || glue_peek16(0xFFFF80A2u) || glue_peek8(0xFFFF82BFu) || glue_peek8(0xFFFF82ADu)) return;
    ME->drop_room = (int16_t)glue_peek16(R_ROOM);
    ME->drop_x = (int16_t)((int16_t)glue_peek16(R_DIZZY_X) + 2);
    ME->drop_y = (int16_t)((int16_t)glue_peek16(R_DIZZY_Y) + 8);
}

/* Time of day. The game's clock ($918) only runs in rooms with a sky, so each
 * player's clock stops indoors. Shared rule: the clock ticks once per host frame
 * while any player's clock ticks; everyone follows the shared clock, catching up
 * through the game's own transition (palette fade) when outdoors. */
static void tod_read(CoopWorld *w)
{
    w->tod_phase = (int16_t)glue_peek16(R_TOD_PHASE);
    w->tod_count = (int16_t)glue_peek16(R_TOD_COUNT);
}
static void tod_apply(const CoopWorld *S)
{
    int16_t ph = (int16_t)glue_peek16(R_TOD_PHASE);
    if (ph == S->tod_phase) {
        glue_poke16(R_TOD_COUNT, (uint16_t)S->tod_count);
    } else if (glue_peek8(R_TOD_FADE)) {
        /* a fade is running: catch up when it ends */
    } else if (glue_peek32(R_TOD_TABLE)) {
        /* outdoors: one step before the shared phase, about to roll ($918 fades in) */
        glue_poke16(R_TOD_PHASE, (uint16_t)((S->tod_phase - 1) & 3));
        glue_poke16(R_TOD_COUNT, 0);
    } else {
        /* indoors: no sky to fade; the next outdoor room loads the phase's palette */
        glue_poke16(R_TOD_PHASE, (uint16_t)S->tod_phase);
        glue_poke16(R_TOD_COUNT, (uint16_t)S->tod_count);
    }
}
static void tod_merge(CoopWorld *S)
{
    int16_t ph = (int16_t)glue_peek16(R_TOD_PHASE), ct = (int16_t)glue_peek16(R_TOD_COUNT);
    int ticked = (ph == s_last.tod_phase && ct == s_last.tod_count - 1) ||
                 (ph == ((s_last.tod_phase + 1) & 3) && s_last.tod_count == 0 && ct == TOD_PERIOD);
    uint32_t now = s_shm->host_frame;
    if (ticked && S->tod_stamp != now) {
        S->tod_stamp = now;
        if (--S->tod_count < 0) { S->tod_phase = (int16_t)((S->tod_phase + 1) & 3); S->tod_count = TOD_PERIOD; }
    }
    tod_apply(S);
    static int trace = -1, last_ph = -1;
    if (trace < 0) { const char *e = getenv("DIZZY_COOP_TRACE"); trace = e && *e == '1'; }
    if (trace && (ph != last_ph || !(now % 600)))
        fprintf(stderr, "[coop] player %d frame %u time of day: local %d/%d, shared %d/%d, sky %d\n", s_slot + 1, now,
                ph, ct, S->tod_phase, S->tod_count, glue_peek32(R_TOD_TABLE) != 0);
    last_ph = ph;
}

/* Weather: one step per host frame, taken from the first player whose weather
 * moved this frame (the RNG of whoever starts a shower decides its length);
 * everyone else takes the shared values. */
static void weather_read(int16_t *w)
{
    for (int i = 0; i < WEATHER_N; i++) w[i] = (int16_t)glue_peek16(R_WEATHER + 2u * (uint32_t)i);
}
static void weather_apply(const int16_t *w)
{
    for (int i = 0; i < WEATHER_N; i++) glue_poke16(R_WEATHER + 2u * (uint32_t)i, (uint16_t)w[i]);
}
static void weather_merge(CoopWorld *S)
{
    int16_t cur[WEATHER_N];
    weather_read(cur);
    uint32_t now = s_shm->host_frame;
    if (memcmp(cur, s_last.weather, sizeof cur) && S->weather_stamp != now) {
        memcpy(S->weather, cur, sizeof cur);
        S->weather_stamp = now;
    }
    weather_apply(S->weather);
    static int trace = -1, was_wet = -1;
    if (trace < 0) { const char *e = getenv("DIZZY_COOP_TRACE"); trace = e && *e == '1'; }
    if (trace && ((S->weather[0] != 0) != was_wet || !(now % 600)))
        fprintf(stderr, "[coop] player %d frame %u weather: local %d/%d/%d, shared %d/%d/%d\n", s_slot + 1, now,
                cur[0], cur[1], cur[2], S->weather[0], S->weather[1], S->weather[2]);
    was_wet = S->weather[0] != 0;
}

static void shamus_read(uint8_t *b)
{
    for (int i = 0; i < SHAMUS_BYTES; i++) b[i] = glue_peek8(SHAMUS_ADDR + (uint32_t)i);
}
static int shamus_state(const uint8_t *b) { return (int16_t)((b[0] << 8) | b[1]); }
/* Progress only moves forward: the player who got further publishes the whole
 * block (position included), the others take it. */
static void shamus_merge(CoopWorld *S)
{
    uint8_t mine[SHAMUS_BYTES];
    shamus_read(mine);
    int l = shamus_state(mine), sh = shamus_state(S->shamus);
    if (l >= 2 && l > sh) memcpy(S->shamus, mine, SHAMUS_BYTES);
    else if (sh >= 2 && l < sh)
        for (int i = 0; i < SHAMUS_BYTES; i++) glue_poke8(SHAMUS_ADDR + (uint32_t)i, S->shamus[i]);
}

/* Personal items: every player has their own rope, aqualung, flippers and trampet.
 * The shared record keeps where a player's copy starts (the seed's or the game's
 * spot); each game keeps its own copy, picked up, carried and dropped there only, so
 * nobody takes anyone else's. A joiner's copy starts at that spot; a leaver's copies
 * go with them (not dropped into the world). The flippers start off the map (X -16)
 * until Denzil's reward puts them out: that event is shared, so everyone's copy
 * appears where it put them. */
static const uint8_t k_personal[] = {8, 20, 23, 50};
static int personal(int r) { for (size_t i = 0; i < sizeof k_personal; i++) if (k_personal[i] == r) return 1; return 0; }
static int unplaced(const uint8_t *rec) { return rec[2] == 0xFF && rec[3] == 0xF0; }   /* X = -16 */
static uint8_t s_plast[62][6];        /* our copy at the last sync */
static uint8_t s_event_spot[62][6];   /* where a reward put the record (seen in this session) */
static uint8_t s_event_seen[62];
static void personal_start(CoopWorld *S, int r, const uint8_t *mine)
{
    dizzy_rando_spawn(r, S->rec[r]);
    if (unplaced(S->rec[r]) && !unplaced(mine)) {        /* the reward was given already */
        if (s_event_seen[r]) memcpy(S->rec[r], s_event_spot[r], 6);
        else if (rec_room(mine) != 0xFFFF) memcpy(S->rec[r], mine, 6);
        else { uint8_t hut[6] = {0, HUT_ROOM, 1, 0x7C, 0, 160}; memcpy(S->rec[r], hut, 6); }   /* (21, 380, 160) */
    }
}
static int personal_sync(CoopWorld *S, int r, uint8_t *cur, int my_room)
{
    int refresh = 0;
    if (unplaced(s_plast[r]) && !unplaced(cur) && rec_room(cur) != 0xFFFF && unplaced(S->rec[r])) {
        memcpy(S->rec[r], cur, 6);                       /* a reward put it out here: for everyone */
        memcpy(s_event_spot[r], cur, 6); s_event_seen[r] = 1;
        fprintf(stderr, "[coop] player %d: reward item %d placed in room %d\n", s_slot + 1, r, rec_room(cur));
    } else if (unplaced(cur) && !unplaced(S->rec[r])) {   /* it was put out in someone else's game */
        memcpy(cur, S->rec[r], 6);
        rec_write(r, cur);
        if (!s_event_seen[r]) { memcpy(s_event_spot[r], cur, 6); s_event_seen[r] = 1; }
        refresh = rec_room(cur) == my_room;
    }
    memcpy(s_plast[r], cur, 6);
    return refresh;
}

static void sync_world(void)
{
    CoopWorld *S = &s_shm->world;
    const uint8_t me = (uint8_t)(s_slot + 1);
    int my_room = glue_peek16(R_ROOM), refresh = 0;
    if (s_role == 1 && !partners_in()) {          /* alone: nothing to share, republish on a join */
        s_shm->world_ready = 0;
        return;
    }
    lock();
    if (!s_shm->world_ready) {        /* the host (main instance) publishes its world */
        if (s_role != 1) { unlock(); return; }
        for (int r = 0; r < 62; r++) rec_read(r, S->rec[r]);
        memset(S->owner, 0, sizeof S->owner);
        for (int r = 0; r < 62; r++)
            if (personal(r)) { uint8_t mine[6]; memcpy(mine, S->rec[r], 6); memcpy(s_plast[r], mine, 6); personal_start(S, r, mine); }
        for (size_t i = 0; i < N_FLAGS; i++) S->flags[i] = glue_peek8(0xFFFF0000u | k_flags[i]);
        for (size_t i = 0; i < N_OBJW; i++) S->objw[i] = glue_peek16(0xFFFF0000u | k_objw[i]);
        for (int r = 0; r < 62; r++) if (rec_room(S->rec[r]) == 0xFFFF && !personal(r)) S->owner[r] = me;
        counters_read(S);
        tod_read(S); S->tod_stamp = 0;
        weather_read(S->weather); S->weather_stamp = 0;
        shamus_read(S->shamus);
        for (int i = 0; i < 16; i++) S->locks[i] = glue_peek8(R_LOCKS + (uint32_t)i);
        s_shm->world_ready = 1;
        s_last = *S; s_joined = 1;
        unlock();
        return;
    }
    if (!s_joined) {                  /* joining (or a new game): take the shared world */
        for (int r = 0; r < 62; r++) {
            uint8_t cur[6]; rec_read(r, cur);
            if (personal(r)) {                /* keep our own copy; a new partner's starts fresh */
                if (s_role == 1) personal_start(S, r, cur);
                else if (s_fresh_join) { memcpy(cur, S->rec[r], 6); rec_write(r, cur); }
                memcpy(s_plast[r], cur, 6);
                continue;
            }
            if (rec_room(cur) == 0xFFFF && !(rec_room(S->rec[r]) == 0xFFFF && S->owner[r] == me)) drop_from_slots(r);
            rec_write(r, S->rec[r]);
        }
        for (size_t i = 0; i < N_FLAGS; i++) glue_poke8(0xFFFF0000u | k_flags[i], S->flags[i]);
        for (size_t i = 0; i < N_OBJW; i++) glue_poke16(0xFFFF0000u | k_objw[i], S->objw[i]);
        for (int i = 0; i < 16; i++) glue_poke8(R_LOCKS + (uint32_t)i, S->locks[i]);
        counters_write(S);            /* the shared pickups and counters (lives are each player's own) */
        if (s_role == 2 && s_fresh_join) {    /* just joined: the lives the host gave us */
            int jl = ME->join_lives, full = (int)s_shm->start_lives;
            if (full > 6) full = 6;
            glue_poke16(R_LIVES, (uint16_t)(jl < 0 ? full : jl));
            fprintf(stderr, "[coop] player %d starts with %d spare lives\n", s_slot + 1, (int)glue_peek16(R_LIVES));
        }
        s_fresh_join = 0;
        tod_apply(S);
        weather_apply(S->weather);
        shamus_merge(S);
        s_last = *S; tod_read(&s_last); s_joined = 1; refresh = 1;
        unlock();
        goto done;
    }
    /* push what changed here since the last sync, then pull everything */
    for (int r = 0; r < 62; r++) {
        uint8_t cur[6]; rec_read(r, cur);
        if (personal(r)) { refresh |= personal_sync(S, r, cur, my_room); continue; }
        if (memcmp(cur, s_last.rec[r], 6)) {
            if (rec_room(cur) == 0xFFFF) {               /* picked up here */
                if (rec_room(S->rec[r]) == 0xFFFF && S->owner[r] && S->owner[r] != me) {
                    drop_from_slots(r);                  /* someone else got it first */
                } else {
                    memcpy(S->rec[r], cur, 6); S->owner[r] = me;
                }
            } else {                                     /* dropped / used / moved here */
                memcpy(S->rec[r], cur, 6); S->owner[r] = 0;
            }
        }
        if (memcmp(cur, S->rec[r], 6)) {
            if (rec_room(cur) == my_room || rec_room(S->rec[r]) == my_room) refresh = 1;
            if (rec_room(cur) == 0xFFFF && S->owner[r] != me) drop_from_slots(r);
            rec_write(r, S->rec[r]);
        }
    }
    for (size_t i = 0; i < N_FLAGS; i++) {
        uint8_t v = glue_peek8(0xFFFF0000u | k_flags[i]);
        if (v && !S->flags[i]) S->flags[i] = v;
        if (S->flags[i] && !v) glue_poke8(0xFFFF0000u | k_flags[i], S->flags[i]);
    }
    for (size_t i = 0; i < N_OBJW; i++) {
        uint16_t v = glue_peek16(0xFFFF0000u | k_objw[i]);
        if (v != s_last.objw[i]) S->objw[i] = v;
        if (S->objw[i] != v) glue_poke16(0xFFFF0000u | k_objw[i], S->objw[i]);
    }
    for (int i = 0; i < 16; i++) {    /* a door unlocked by anyone is unlocked for all */
        uint8_t v = glue_peek8(R_LOCKS + (uint32_t)i), m = (uint8_t)(S->locks[i] & v);
        S->locks[i] = m;
        if (v != m) glue_poke8(R_LOCKS + (uint32_t)i, m);
    }
    counters_merge(S);
    tod_merge(S);
    weather_merge(S);
    shamus_merge(S);
    s_last = *S; tod_read(&s_last);
    unlock();
done:
    if (refresh) {
        /* rebuild this room's item list and upload the item graphics ($2A2C, $2A98) */
        uint32_t a6 = g_cpu.A[6];
        g_cpu.A[6] = 0x00C00000u;
        recomp_call_addr(0x002A2Cu);
        recomp_call_addr(0x002A98u);
        g_cpu.A[6] = a6;
    }
}

/* Enemies and other room actors: players in the same room see the same ones.
 * Every actor type runs only while it is near the screen (its X, +4, minus the
 * camera $8044, within about -16..320; otherwise the handler returns at once,
 * $AA24 and the 14 others). So each actor belongs to the lowest-numbered player
 * in the room whose screen holds it: that player's game runs it, the others
 * take that entry every frame and run their own frame on it (each player's
 * Dizzy still collides and rides platforms locally). An actor no screen holds
 * stands still, as in the original. A lower-numbered owner's list is this
 * frame's (waited for); a higher-numbered one's is the last published (one
 * frame behind), so nobody waits on a higher player. Lists are only used when
 * they have the same actor types (same room, loaded). */
#define R_CAM      0xFFFF8044u
#define ACT_RUN_LO (-16)              /* the narrowest run window of the 15 types */
#define ACT_RUN_HI 320
static int act_entries(const uint8_t *t)
{
    int n = 0;
    while (n < ACT_N && !(t[n * ACT_SIZE] & 0x80)) n++;
    return n;
}
static int act_same_kinds(const uint8_t *a, const uint8_t *b)
{
    int n = act_entries(a);
    if (n != act_entries(b)) return 0;
    for (int i = 0; i < n; i++)
        if (memcmp(a + i * ACT_SIZE, b + i * ACT_SIZE, 4)) return 0;
    return 1;
}
static int act_runs(const uint8_t *t, int i, int cam)
{
    int x = (int16_t)(t[i * ACT_SIZE + 4] << 8 | t[i * ACT_SIZE + 5]);
    return x - cam >= ACT_RUN_LO && x - cam < ACT_RUN_HI;
}
/* Pogie, in room 1: the lowest-numbered player there runs him, the others take
 * his state every frame (same timing as the actors). A kick by someone else is
 * counted in that player's slot and given to Pogie by the player who runs him.
 * Leaves out = the state this player publishes. */
static void pogie_sync(uint16_t room, const int *have, uint8_t (*theirs)[POGIE_BYTES + 1], uint8_t *out)
{
    static uint32_t seen[COOP_MAX_PLAYERS];
    uint8_t *pg = out;
    for (int i = 0; i < POGIE_BYTES; i++) pg[i] = glue_peek8(POGIE_ADDR + (uint32_t)i);
    pg[POGIE_BYTES] = glue_peek8(R_POGIE_KICKED);
    int owner = s_slot;
    for (int k = 0; k < s_slot; k++) if (have[k]) { owner = k; break; }
    if (room != POGIE_ROOM || glue_peek8(R_POGIE_CAUGHT)) owner = s_slot;
    if (owner == s_slot) {
        /* kicks from the others since the last frame */
        for (int k = 0; k < COOP_MAX_PLAYERS; k++) {
            uint32_t n = s_shm->slot[k].pogie_kicks;
            if (k != s_slot && have[k] && n != seen[k] && room == POGIE_ROOM &&
                !glue_peek8(R_POGIE_CAUGHT) && !glue_peek16(R_POGIE_JUMP)) {
                /* what $4E8E does: jump ($618A) a little lower, mark kicked */
                glue_poke32(POGIE_ADDR + 0x0A, 0xFFFC1000u + 0x10000u);
                glue_poke16(R_POGIE_JUMP, 1);
                glue_poke16(POGIE_ADDR + 0x16, 0);
                glue_poke8(R_POGIE_KICKED, 0xFF);
                fprintf(stderr, "[coop] pogie kicked by player %d\n", k + 1);
                for (int i = 0; i < POGIE_BYTES; i++) pg[i] = glue_peek8(POGIE_ADDR + (uint32_t)i);
                pg[POGIE_BYTES] = 0xFF;
            }
        }
    } else {
        /* my game kicked the copy I took last frame: pass it on */
        if (pg[POGIE_BYTES] && !theirs[owner][POGIE_BYTES]) ME->pogie_kicks++;
        memcpy(pg, theirs[owner], POGIE_BYTES + 1);
        for (int i = 0; i < POGIE_BYTES; i++) glue_poke8(POGIE_ADDR + (uint32_t)i, pg[i]);
        glue_poke8(R_POGIE_KICKED, pg[POGIE_BYTES]);
    }
    for (int k = 0; k < COOP_MAX_PLAYERS; k++) seen[k] = s_shm->slot[k].pogie_kicks;
}

static void actors_sync(void)
{
    static uint8_t mine[ACT_BYTES], theirs[COOP_MAX_PLAYERS][ACT_BYTES];
    static uint8_t pg_theirs[COOP_MAX_PLAYERS][POGIE_BYTES + 1];
    if (s_role == 1 && !partners_in()) return;
    const uint16_t room = glue_peek16(R_ROOM);
    const uint32_t now = s_shm->host_frame;
    const int cam = (int16_t)glue_peek16(R_CAM);
    int have[COOP_MAX_PLAYERS] = {0}, cams[COOP_MAX_PLAYERS] = {0};
    for (int i = 0; i < ACT_BYTES; i++) mine[i] = glue_peek8(ACT_ADDR + (uint32_t)i);
    for (int k = 0; k < COOP_MAX_PLAYERS; k++) {
        if (k == s_slot) continue;
        CoopSlot *P = &s_shm->slot[k];
        if (k && P->state != SLOT_IN) continue;
        uint32_t f = P->act_front, st = P->act_stamp[f];
        /* a lower player runs the same frame at once: wait (a few ms at most) for this
         * frame's list rather than taking the previous one */
        for (int i = 0; k < s_slot && i < 400 && st + 1u == now && P->act_room[f] == room && alive(P->pid); i++) {
            nap_ns(10000);
            f = P->act_front; st = P->act_stamp[f];
        }
        if (P->act_room[f] != room || now - st > 2u) continue;
        int pcam = P->act_cam[f];
        memcpy(theirs[k], P->act[f], ACT_BYTES);
        memcpy(pg_theirs[k], P->pogie[f], POGIE_BYTES + 1);
        __sync_synchronize();
        if (P->act_stamp[f] != st) continue;             /* rewritten while copying (lockstep: rare) */
        if (!act_same_kinds(mine, theirs[k])) continue;
        have[k] = 1; cams[k] = pcam;
    }
    int n = act_entries(mine);
    for (int i = 0; i < n; i++) {
        int owner = -1;
        for (int k = 0; k < COOP_MAX_PLAYERS && owner < 0; k++)
            if (k == s_slot ? act_runs(mine, i, cam) : have[k] && act_runs(theirs[k], i, cams[k])) owner = k;
        if (owner < 0 || owner == s_slot) continue;
        const uint8_t *src = theirs[owner] + i * ACT_SIZE;
        uint8_t *dst = mine + i * ACT_SIZE;
        for (int j = 0; j < ACT_SIZE; j++)
            if (dst[j] != src[j]) { glue_poke8(ACT_ADDR + (uint32_t)(i * ACT_SIZE + j), src[j]); dst[j] = src[j]; }
    }
    uint8_t pg[POGIE_BYTES + 1];
    pogie_sync(room, have, pg_theirs, pg);
    static int trace = -1;
    if (trace < 0) { const char *e = getenv("DIZZY_COOP_TRACE"); trace = e && *e == '1'; }
    if (trace && !(now % 300)) {
        uint32_t h = 2166136261u;
        for (int i = 0; i < act_entries(mine) * ACT_SIZE; i++) h = (h ^ mine[i]) * 16777619u;
        fprintf(stderr, "[coop] player %d frame %u room %u actors %d hash %08X\n", s_slot + 1, now, room, act_entries(mine), h);
        if (room == POGIE_ROOM)
            fprintf(stderr, "[coop] player %d frame %u pogie x %d y %d\n", s_slot + 1, now,
                    (int16_t)(pg[0] << 8 | pg[1]), (int16_t)(pg[4] << 8 | pg[5]));
    }
    uint32_t b = ME->act_front ^ 1u;
    memcpy(ME->act[b], mine, ACT_BYTES);
    memcpy(ME->pogie[b], pg, POGIE_BYTES + 1);
    ME->act_room[b] = room;
    ME->act_cam[b] = (int16_t)cam;
    ME->act_stamp[b] = now;
    __sync_synchronize();
    ME->act_front = b;
}

/* Guest, first gameplay frame after the join: stand next to player 1 (its
 * latest Dizzy), changing room if player 1 moved on meanwhile. */
static void place_next_to_host(void)
{
    s_place_pending = 0;
    const CoopGhost *h = &s_shm->slot[0].ghost;
    if (!h->stamp) return;
    /* each partner on its own side of player 1: P2 +24, P3 -24, P4 +48 */
    static const int k_off[COOP_MAX_PLAYERS] = {0, 24, -24, 48};
    int off = k_off[s_slot > 0 && s_slot < COOP_MAX_PLAYERS ? s_slot : 1];
    int room = h->live_room, x = h->x + off, y = h->y;
    int width = (int16_t)glue_peek16(0xFFFF804Cu);
    if ((width > 64 && x > width - 40) || x < 24) x = h->x - off;
    if (room != glue_peek16(R_ROOM)) {
        dizzy_enh_teleport(room, x, y);
    } else {
        glue_poke32(R_DIZZY_X, (uint32_t)x << 16);
        glue_poke32(R_DIZZY_Y, (uint32_t)y << 16);
    }
    fprintf(stderr, "[coop] player %d placed in room %d at %d,%d\n", s_slot + 1, room, x, y);
}

/* ---- the partner Dizzys ---- */
static void ghost_capture(void)
{
    CoopGhost *g = &ME->ghost;
    uint32_t def = 0xFFFFBCCAu;       /* sprite definition 0 = Dizzy (drawn by $1502) */
    unsigned tile = glue_peek16(def), cw = glue_peek16(def + 2), ch = glue_peek16(def + 4);
    unsigned pal = glue_peek16(def + 6) & 3u;
    int flip = (glue_peek16(0xFFFF808Eu) & 0x80u) != 0;
    int x = (int16_t)glue_peek16(R_DIZZY_X), sx = (int16_t)glue_peek16(0xFFFF8090u);
    s_view_room = glue_peek16(R_ROOM);
    s_view_cam = x - sx;
    s_view_stamp = coop_clock();
    if (cw < 1 || ch < 1 || cw > 4 || ch > 4) { g->stamp = 0; return; }
    const uint8_t *vram = g_machine.vdp.vram;
    const uint16_t *cram = g_machine.vdp.cram;
    int w = (int)cw * 8, h = (int)ch * 8;
    for (int yy = 0; yy < h; yy++)
        for (int xx = 0; xx < w; xx++) {
            int sxp = flip ? w - 1 - xx : xx;
            unsigned t = (tile + (unsigned)(sxp / 8) * ch + (unsigned)(yy / 8)) & 0x7FFu;
            uint8_t b = vram[(t * 32u + (unsigned)(yy & 7) * 4u + (unsigned)(sxp & 7) / 2u) & 0xFFFFu];
            unsigned ix = (sxp & 1) ? (b & 15u) : (b >> 4);
            g->ix[yy * GHOST_MAX + xx] = (uint8_t)ix;
        }
    for (unsigned i = 0; i < 16; i++) g->pal[i] = genesis_dac_cram_to_argb(cram[pal * 16u + i], GENESIS_DAC_NORMAL);
    g->high = (glue_peek16(def + 6) & 4u) != 0;      /* $2388: attr |= def+6 ror 3 */
    g->line = (uint8_t)pal; g->tile = (uint16_t)(tile & 0x7FFu);
    { extern int dizzy_enh_lean(void); g->lean = (int8_t)dizzy_enh_lean(); }
    g->room = s_view_room; g->x = (int16_t)x; g->y = (int16_t)glue_peek16(R_DIZZY_Y);
    g->w = (uint16_t)w; g->h = (uint16_t)h;
    __sync_synchronize();
    g->stamp = s_view_stamp ? s_view_stamp : 1;
}

/* Draw the partners as host sprites (runner VDP layer, after the native
 * sprites). Each partner goes where this player's own Dizzy is in the sprite
 * order: behind the sprites the game puts in front of Dizzy, in front of the
 * ones behind him (the hut door, items). Plane priority applies, so scenery drawn
 * over Dizzy covers them too. In a menu or paused a partner is dithered (half
 * the pixels). Players 2-4 have their own colour (shell tinted blue, yellow,
 * green), on every screen, their own included; player 1 keeps the original. */
static int ghost_visible(int k)
{
    if (k == s_slot || (k > 0 && !slot_in(k))) return 0;
    const CoopGhost *g = &s_shm->slot[k].ghost;
    uint32_t now = coop_clock(), st = g->stamp, pm = g->mode;
    /* our own picture must show the room: playing (fresh view) or paused */
    if (!st || (now - s_view_stamp > 3 && s_mode != SCREEN_PAUSE)) return 0;
    /* the partner is in this room: playing (drawn lately), or in a menu / paused */
    if (pm == SCREEN_OTHER || g->live_room != s_view_room || g->room != s_view_room) return 0;
    if (pm == SCREEN_PLAY && (now > st ? now - st : st - now) > 30) return 0;
    return 1;
}

/* Player colours: light, unsaturated colours (Dizzy's shell) take the player's
 * tint; the outline, eyes' pupils, red gloves and boots stay. */
static uint32_t player_tint(uint32_t argb, int k)
{
    static const int k_tint[COOP_MAX_PLAYERS][3] = {
        {256, 256, 256}, {120, 170, 256}, {256, 232, 80}, {124, 240, 116} };
    int r = (int)(argb >> 16 & 255), g = (int)(argb >> 8 & 255), b = (int)(argb & 255);
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    if (k <= 0 || k >= COOP_MAX_PLAYERS || mx < 112 || mx - mn > 72) return argb;
    r = r * k_tint[k][0] >> 8; g = g * k_tint[k][1] >> 8; b = b * k_tint[k][2] >> 8;
    return (argb & 0xFF000000u) | (uint32_t)(r > 255 ? 255 : r) << 16 | (uint32_t)(g > 255 ? 255 : g) << 8 |
           (uint32_t)(b > 255 ? 255 : b);
}

/* The hardware sprite table, in drawing order (first = in front). */
typedef struct { int x, y, w, h; unsigned attr; } SatSprite;
static int sat_read(const struct GVDP *v, SatSprite *out, int max)
{
    int h40 = (v->reg[12] & 1u) != 0;
    unsigned base = h40 ? (v->reg[5] & 0x7Eu) << 9 : (v->reg[5] & 0x7Fu) << 9;
    int n = 0;
    unsigned link = 0;
    for (int guard = 0; guard < (h40 ? 80 : 64) && n < max; guard++) {
        const uint8_t *e = &v->vram[(base + link * 8u) & 0xFFFFu];
        SatSprite *sp = &out[n++];
        sp->y = ((e[0] << 8 | e[1]) & 0x3FF) - 128;
        sp->w = ((e[2] >> 2) & 3) + 1;
        sp->h = (e[2] & 3) + 1;
        sp->attr = (unsigned)(e[4] << 8 | e[5]);
        sp->x = ((e[6] << 8 | e[7]) & 0x1FF) - 128;
        link = e[3] & 0x7Fu;
        if (!link) break;
    }
    return n;
}
/* colour index (0 = transparent) of the sprite's pixel at screen column sx on screen line sy */
static unsigned sat_pixel(const struct GVDP *v, const SatSprite *sp, int sx, int sy)
{
    int px = sx - sp->x, py = sy - sp->y, w = sp->w * 8, h = sp->h * 8;
    if (px < 0 || py < 0 || px >= w || py >= h) return 0;
    if (sp->attr & 0x800u) px = w - 1 - px;
    if (sp->attr & 0x1000u) py = h - 1 - py;
    unsigned t = ((sp->attr & 0x7FFu) + (unsigned)(px / 8 * sp->h + py / 8)) & 0x7FFu;
    uint8_t b = v->vram[(t * 32u + (unsigned)(py & 7) * 4u + (unsigned)(px & 7) / 2u) & 0xFFFFu];
    return (px & 1) ? (b & 15u) : (b >> 4);
}

/* Dizzy in the mine cart (see ghost_sprites) */
/* The sub-game's sheet: 4x4 sprites on line 1. $04E-$11E are Dizzy's cart at its 14 angles
 * ($0AE/$0BE straight on), $20A-$25A Dizzy's cart crashing; $12E-$15E are the troll's cart and
 * $16E the boulder. In Dizzy's frames his shell is drawn with colours 12-15 of the line and the
 * cart with the others, so only those take the player's colour. */
#define CART_SHELL_FIRST 12u
static int cart_dizzy(const SatSprite *sp)
{
    unsigned t = sp->attr & 0x7FFu;
    return sp->w == 4 && sp->h == 4 && (sp->attr >> 13 & 3u) == 1u &&
           ((t >= 0x04Eu && t <= 0x11Eu) || (t >= 0x20Au && t <= 0x25Au));
}
/* The castle siege (sequences 5 and 6) draws Dizzy from behind as 4x3 sprites on line 3, tiles
 * $045-$075 (five poses); his crossbow is separate sprites ($1CD, $1D5). When he walks into
 * the castle afterwards he is sprite definition 0 again. */
static int siege_dizzy(const SatSprite *sp)
{
    unsigned t = sp->attr & 0x7FFu;
    return sp->w == 4 && sp->h == 3 && (sp->attr >> 13 & 3u) == 3u && t >= 0x045u && t <= 0x075u;
}
/* -> the first colour of the sprite's palette line that takes the player's colour, 0 = not a
 * sub-game Dizzy sprite */
static unsigned own_dizzy(const SatSprite *sp, unsigned seq)
{
    if (seq == 4) return cart_dizzy(sp) ? CART_SHELL_FIRST : 0;
    if (seq == 5 || seq == 6) return siege_dizzy(sp) ? 1u : 0;
    return 0;
}
static void ghost_sprites(void *user, const struct GVDP *v, const GVDPSpriteLayer *layer)
{
    (void)user;
    if (!s_shm || !s_view_stamp) return;
    /* 15 host colours per player (index 0 is transparent): 60 of the engine's 63 */
    static uint32_t pal_set[15 * COOP_MAX_PLAYERS]; static int pal_ok;
    uint32_t want[15 * COOP_MAX_PLAYERS];
    memcpy(want, pal_set, sizeof want);
    /* This player's own Dizzy, wherever the game draws him. Sprite definition 0 ($BCCA) is Dizzy
     * in play and in the sub-games that load their own copy of him (bubbles, Zaks' tower, the
     * lives screen: tile 1 or 2 there), so its tile and palette line are read now, not taken
     * from the last play frame. The mine cart (sequence 4) draws him in the cart instead:
     * 4x4 sprites on line 1, tiles $0AE/$0BE and $21A-$25A (the troll's cart is $12E-$15E, the
     * boulder $16E); there only his shell's colours take the player's. The castle siege has its
     * own Dizzy sprites too (own_dizzy). */
    static SatSprite sat[80];
    const CoopGhost *me = &ME->ghost;
    int ns = sat_read(v, sat, 80);
    unsigned own_tile = me->tile, own_line = me->line;
    {
        unsigned t = glue_peek16(0xFFFFBCCAu), cw = glue_peek16(0xFFFFBCCCu), ch = glue_peek16(0xFFFFBCCEu);
        if (cw >= 1 && cw <= 4 && ch >= 1 && ch <= 4) { own_tile = t & 0x7FFu; own_line = glue_peek16(0xFFFFBCD0u) & 3u; }
    }
    /* sub-games that draw Dizzy as their own sprites (not definition 0): while one of those is
       on screen, the player's colours come from that sprite's palette line */
    unsigned seq = glue_peek16(0xFFFF8156u);
    int cart = 0;
    if (s_slot > 0 && (seq == 4 || seq == 5 || seq == 6))
        for (int i = 0; i < ns && !cart; i++) cart = own_dizzy(&sat[i], seq) != 0;
    if (cart) own_line = seq == 4 ? 1 : 3;
    for (int k = 0; k < COOP_MAX_PLAYERS; k++) {
        const CoopGhost *g = &s_shm->slot[k].ghost;
        if (!g->stamp) continue;
        for (int i = 0; i < 15; i++) {
            /* own Dizzy: this moment's CRAM, so fades darken him too */
            uint32_t c = k == s_slot ? genesis_dac_cram_to_argb(v->cram[(own_line * 16u + 1u + (unsigned)i) & 63u], GENESIS_DAC_NORMAL)
                                     : g->pal[1 + i];
            want[15 * k + i] = player_tint(c, k);
        }
    }
    if (!pal_ok || memcmp(want, pal_set, sizeof want)) {
        memcpy(pal_set, want, sizeof want);
        pal_ok = gvdp_set_host_palette(pal_set, 15 * COOP_MAX_PLAYERS);
    }
    if (!pal_ok) return;

    /* this player's Dizzy in the sprite table: its place in the order */
    int mine = -1, line = layer->line;
    if (me->stamp && !cart)
        for (int i = 0; i < ns && mine < 0; i++)
            if ((sat[i].attr & 0x7FFu) == own_tile && (sat[i].attr >> 13 & 3u) == own_line) mine = i;
    {   /* dev: DIZZY_SAT_DUMP=<frames> lists the sprite table every so many frames */
        static int every = -1; static unsigned n;
        if (every < 0) { const char *e = getenv("DIZZY_SAT_DUMP"); every = e && *e ? atoi(e) : 0; }
        if (every > 0 && line == 100 && ++n % (unsigned)every == 0) {
            fprintf(stderr, "[sat] p%d seq %u mode %d def0 tile %03X %ux%u pal %u | me tile %03X line %u mine %d\n", s_slot + 1,
                    glue_peek16(0xFFFF8156u), s_mode, glue_peek16(0xFFFFBCCAu) & 0x7FFu, glue_peek16(0xFFFFBCCCu), glue_peek16(0xFFFFBCCEu),
                    glue_peek16(0xFFFFBCD0u) & 3u, me->tile, me->line, mine);
            for (int i = 0; i < ns; i++)
                if (sat[i].x > -32 && sat[i].x < 320 && sat[i].y > -32 && sat[i].y < 224)
                {
                    fprintf(stderr, "[sat]   %2d tile %03X pal %u %dx%d at %d,%d\n", i, sat[i].attr & 0x7FFu, sat[i].attr >> 13 & 3u,
                            sat[i].w, sat[i].h, sat[i].x, sat[i].y);
                }
        }
    }
    /* front[x]: drawn by a sprite in front of Dizzy (or by Dizzy himself) */
    static uint8_t front[GVDP_MAX_WIDTH * 2];
    int total = layer->total < (int)sizeof front ? layer->total : (int)sizeof front;
    memset(front, 0, (size_t)total);
    for (int i = 0; i <= mine; i++) {
        const SatSprite *sp = &sat[i];
        if (line < sp->y || line >= sp->y + sp->h * 8) continue;
        for (int px = 0; px < sp->w * 8; px++) {
            int x = layer->offset + sp->x + px;
            if (x < 0 || x >= total) continue;
            if (!sat_pixel(v, sp, sp->x + px, line)) continue;
            if (i < mine) front[x] = 1;
            else if (!front[x]) {
                front[x] = 2;                            /* own Dizzy, visible here */
                /* players 2-4: own colour */
                unsigned c = sat_pixel(v, sp, sp->x + px, line);
                if (s_slot > 0 && layer->index[x] == own_line * 16u + c)
                    layer->index[x] = (uint8_t)(GVDP_HOST_PALETTE_BASE + 15 * s_slot + c - 1);
            }
        }
    }
    if (cart && me->stamp)                               /* players 2-4 in the mine cart: own colour */
        for (int i = 0; i < ns; i++) {
            const SatSprite *sp = &sat[i];
            unsigned first = own_dizzy(sp, seq);
            if (!first || line < sp->y || line >= sp->y + sp->h * 8) continue;
            for (int px = 0; px < sp->w * 8; px++) {
                int x = layer->offset + sp->x + px;
                unsigned c = x >= 0 && x < total ? sat_pixel(v, sp, sp->x + px, line) : 0;
                if (c >= first && layer->index[x] == own_line * 16u + c) layer->index[x] = (uint8_t)(GVDP_HOST_PALETTE_BASE + 15 * s_slot + c - 1);
            }
        }
    /* The lives eggs in the status bar (window plane, tile $791 on line 2, high priority):
     * players 2-4 get theirs in their own colour, drawn over the plane as a high sprite. */
    if (s_slot > 0 && own_line == 2 && (v->reg[18] & 0x80u) && line >= (int)(v->reg[18] & 0x1Fu) * 8) {
        uint32_t wbase = (uint32_t)(v->reg[3] & 0x3Cu) << 10;
        int wrow = line / 8, py = line & 7;
        for (int col = 0; col < 40; col++) {
            uint32_t a = (wbase + (uint32_t)(wrow * 64 + col) * 2u) & 0xFFFFu;
            unsigned e = (unsigned)(v->vram[a] << 8 | v->vram[(a + 1) & 0xFFFFu]);
            if ((e & 0x7FFu) != 0x791u || (e >> 13 & 3u) != 2u) continue;
            int ty = e & 0x1000u ? 7 - py : py;
            for (int px = 0; px < 8; px++) {
                int tx = e & 0x800u ? 7 - px : px, x = layer->offset + col * 8 + px;
                uint8_t bt = v->vram[(0x791u * 32u + (unsigned)ty * 4u + (unsigned)tx / 2u) & 0xFFFFu];
                unsigned c = (tx & 1) ? (bt & 15u) : (bt >> 4);
                if (!c || x < 0 || x >= total) continue;
                layer->index[x] = (uint8_t)(GVDP_HOST_PALETTE_BASE + 15 * s_slot + c - 1);
                layer->opaque[x] = 1; layer->high[x] = 1;
            }
        }
    }
    for (int k = 0; k < COOP_MAX_PLAYERS; k++) {
        if (!ghost_visible(k)) continue;
        const CoopGhost *g = &s_shm->slot[k].ghost;
        int dy = line - g->y;
        if (dy < 0 || dy >= g->h || g->h > GHOST_MAX || g->w > GHOST_MAX) continue;
        int dither = g->mode != SCREEN_PLAY;
        int x0 = layer->offset + g->x - s_view_cam;
        if (g->lean && g->h > 1) {                       /* running: tilted forward, as in his own view */
            int ln = g->lean < 0 ? -g->lean : g->lean;
            x0 += (g->lean < 0 ? -1 : 1) * (((g->h - 1 - dy) * ln + (g->h - 1) / 2) / (g->h - 1));
        }
        for (int xx = 0; xx < g->w; xx++) {
            int x = x0 + xx;
            unsigned c = g->ix[dy * GHOST_MAX + xx];
            if (!c || x < 0 || x >= total) continue;
            /* own Dizzy not in the table (hidden): behind every sprite, as before */
            if (mine < 0 ? layer->opaque[x] != 0 : front[x] != 0) continue;
            if (dither && ((x + line) & 1)) continue;
            layer->index[x] = (uint8_t)(GVDP_HOST_PALETTE_BASE + 15 * k + c - 1);
            layer->opaque[x] = 1;
            layer->high[x] = g->high;
            front[x] = 3;                                /* later partners stay behind */
        }
    }
}

/* ---- sound: one output (the host's sound chip) ----
 * The 68000 API of the sound driver: $739A4 plays song d0 (the game keeps its
 * current song in $8020 and re-asserts its area's song, $C6C0), $739A8 plays
 * sound effect d0; both with a0 = $FFD0CA. Partners never play songs; their
 * sound effects are forwarded to the host, which plays them with its own. The
 * song that plays is the last one a player's game *changed* to (a repeat of a
 * player's own song, e.g. resuming after a pause, does not take over). */
#define SND_SONG  0x0739A4u
#define SND_SFX   0x0739A8u
#define SND_A0    0xFFFFD0CAu
#define SFX_STALE 20u                 /* frames: older forwarded effects are dropped */
static int      s_snd_busy;           /* inside our own call to the driver */
static uint32_t s_music_played;       /* host: music_seq it last played */
static uint32_t s_sfx_tail[COOP_MAX_PLAYERS];
static int snd_trace(void)
{
    static int t = -1;
    if (t < 0) { const char *e = getenv("DIZZY_COOP_TRACE"); t = e && *e == '1'; }
    return t;
}

static void snd_call(uint32_t entry, uint16_t id)
{
    uint32_t d[8], a[8];
    memcpy(d, g_cpu.D, sizeof d); memcpy(a, g_cpu.A, sizeof a);
    g_cpu.D[0] = id; g_cpu.A[0] = SND_A0;
    s_snd_busy = 1;
    recomp_call_addr(entry);
    s_snd_busy = 0;
    memcpy(g_cpu.D, d, sizeof d); memcpy(g_cpu.A, a, sizeof a);
}

/* $739A4: a song request from this player's game. 1 = skip it (partner). */
static int snd_song_request(void)
{
    int32_t song = (int32_t)(g_cpu.D[0] & 0xFFFFu);
    lock();
    if (song != ME->own_song) {
        ME->own_song = song;
        s_shm->music_song = song; s_shm->music_by = (uint32_t)s_slot; s_shm->music_seq++;
    }
    int32_t play = s_shm->music_song;
    uint32_t seq = s_shm->music_seq;
    unlock();
    if (snd_trace()) fprintf(stderr, "[coop] player %d frame %u song %d requested; playing %d (player %u)\n",
                             s_slot + 1, s_shm->host_frame, song, play, s_shm->music_by + 1);
    if (s_role != 1) return 1;
    if (play >= 0 && play != song) g_cpu.D[0] = (g_cpu.D[0] & 0xFFFF0000u) | (uint32_t)play;
    s_music_played = seq;
    return 0;
}

/* $739A8: a sound effect from a partner's game: forward it to the host. */
static void snd_sfx_request(void)
{
    uint32_t h = ME->sfx_head;
    ME->sfx_id[h % SFX_RING] = (uint16_t)g_cpu.D[0];
    ME->sfx_frame[h % SFX_RING] = s_shm->host_frame;
    __sync_synchronize();
    ME->sfx_head = h + 1u;
}

/* Host, each gameplay frame: the partners' effects and the shared song. */
static void snd_host_frame(void)
{
    const uint32_t now = s_shm->host_frame;
    for (int k = 1; k < COOP_MAX_PLAYERS; k++) {
        CoopSlot *P = &s_shm->slot[k];
        uint32_t head = P->sfx_head;
        if (P->state != SLOT_IN || head - s_sfx_tail[k] > SFX_RING) s_sfx_tail[k] = head;
        for (; s_sfx_tail[k] != head; s_sfx_tail[k]++) {
            uint32_t i = s_sfx_tail[k] % SFX_RING;
            if (now - P->sfx_frame[i] > SFX_STALE) continue;
            if (snd_trace()) fprintf(stderr, "[coop] frame %u: sound effect %u from player %d\n", now, P->sfx_id[i], k + 1);
            snd_call(SND_SFX, P->sfx_id[i]);
        }
    }
    uint32_t by = s_shm->music_by;
    if (by && (by >= COOP_MAX_PLAYERS || s_shm->slot[by].state != SLOT_IN)) {
        /* the player whose song plays is gone: back to ours */
        lock();
        s_shm->music_song = ME->own_song; s_shm->music_by = 0; s_shm->music_seq++;
        unlock();
        if (ME->own_song >= 0) snd_call(SND_SONG, (uint16_t)ME->own_song);
        s_music_played = s_shm->music_seq;
    }
    if (s_shm->music_seq != s_music_played) {
        s_music_played = s_shm->music_seq;
        if (s_shm->music_song >= 0 && s_shm->music_by != 0u) {
            if (snd_trace()) fprintf(stderr, "[coop] frame %u: song %d from player %u\n", now, s_shm->music_song, s_shm->music_by + 1);
            snd_call(SND_SONG, (uint16_t)s_shm->music_song);
        }
    }
}

int dizzy_coop_hook(uint32_t pc)
{
    if (!s_role) return 0;
    switch (pc) {
    case SND_SONG:
        return s_snd_busy ? 0 : snd_song_request();
    case SND_SFX:
        if (!s_snd_busy && s_role == 2) snd_sfx_request();
        return 0;
    case 0x000ACEu:                   /* pad read: d2 = pad 1, d0 = pad 2 (about to be OR-ed) */
        if (s_role == 1) g_cpu.D[0] &= 0xFFFFFF00u;                 /* port 2 belongs to player 2 */
        else { g_cpu.D[2] = (g_cpu.D[2] & 0xFFFFFF00u) | (partner_pad() & 0xFFu); g_cpu.D[0] &= 0xFFFFFF00u; }
        if (s_inject) g_cpu.D[2] |= 0x80u;                         /* shared pause: Start */
        return 0;
    case 0x00050Au:                   /* gameplay frame */
        lives_frame();
        shove_frame();
        if (s_role == 2) {            /* dev: DIZZY_TEST_PARTNER_DIE_AT=<frame> makes this partner die */
            static long at = -2;
            if (at == -2) { const char *e = getenv("DIZZY_TEST_PARTNER_DIE_AT"); at = e && *e ? atol(e) : -1; }
            if (at >= 0 && s_guest_frames >= (uint32_t)at) {
                glue_poke16(0xFFFF80B6u, 1); glue_poke16(0xFFFF80B8u, 1);   /* death timer runs out ($3F18) */
                at = -1;
            }
        }
        if (s_place_pending) place_next_to_host();
        if (s_refresh_pending) {          /* items dropped by a partner who left */
            s_refresh_pending = 0;
            uint32_t a6 = g_cpu.A[6];
            g_cpu.A[6] = 0x00C00000u;
            recomp_call_addr(0x002A2Cu);
            recomp_call_addr(0x002A98u);
            g_cpu.A[6] = a6;
        }
        note_drop_spot();
        sync_world();
        actors_sync();
        if (s_role == 1) snd_host_frame();
        return 0;
    case 0x002A2Au:                   /* new game copied the records: rejoin the shared world */
        s_joined = 0;
        return 0;
    case 0x00153Cu:                   /* Dizzy drawn this frame: publish him, note our view */
        ghost_capture();
        return 0;
    }
    return 0;
}

/* ---- the screen: player 1 alone = the full picture; with partners, a grid ----
 * Every player is one 320x224 view. The grid (columns x rows) is chosen each
 * frame from the window's drawable so the views come out as large as the
 * window allows: side by side in a wide window, stacked in a tall one, 2x2 for
 * three or four players in most shapes. The runner scales the canvas (GameVideo
 * width() x height()) to the window, aspect kept. Row 0 of the grid is drawn
 * with the VDP's own lines (player 1's picture is cell 0); the rows below come
 * from extra_scanline after the frame. Partner cells read the picture each
 * partner publishes in its slot (vid, double buffered).
 * Dev: DIZZY_COOP_LAYOUT=CxR forces a grid (e.g. 2x1, 1x2, 2x2). */
#define VIEW_H 224
static int s_lay_cols = 1, s_lay_rows = 1, s_lay_n = 1;
static int s_lay_view[COOP_MAX_PLAYERS];          /* cell -> slot (0 = player 1) */
static int  v_configure(const char *mode) { (void)mode; return 1; }
static int  v_views(void) { return s_role == 1 ? 1 + partners_in() : 1; }
static int  v_enabled(void) { return v_views() > 1; }
/* The grid for n views in a dw x dh drawable: the largest view scale, then the
 * fewest empty cells. Without a drawable (headless), assume 16:9. */
static void choose_layout(int n, int dw, int dh, int *cols, int *rows)
{
    static int forced = -1, fc, fr;
    if (forced < 0) {
        const char *e = getenv("DIZZY_COOP_LAYOUT");
        forced = e && sscanf(e, "%dx%d", &fc, &fr) == 2 && fc >= 1 && fr >= 1 && fc * fr <= 16;
    }
    if (forced && fc * fr >= n) { *cols = fc; *rows = fr; return; }
    if (dw <= 0 || dh <= 0) { dw = 1920; dh = 1080; }
    double best = -1; int bc = n, br = 1, bempty = 0;
    for (int c = n; c >= 1; c--) {               /* ties: the wider grid (side by side) */
        int r = (n + c - 1) / c, empty = c * r - n;
        double sx = (double)dw / (c * COOP_W), sy = (double)dh / (r * VIEW_H);
        double sc = sx < sy ? sx : sy;
        if (sc > best * 1.0001 || (sc > best * 0.9999 && empty < bempty)) { best = sc; bc = c; br = r; bempty = empty; }
    }
    *cols = bc; *rows = br;
}
static int  v_width(int dw, int dh, int nw, int nh)
{
    (void)nh;
    int n = 0;
    s_lay_view[n++] = 0;
    if (s_role == 1)
        for (int k = 1; k < COOP_MAX_PLAYERS && n < COOP_VIEW_LIMIT; k++)
            if (slot_in(k)) s_lay_view[n++] = k;
    s_lay_n = n;
    if (n < 2) { s_lay_cols = s_lay_rows = 1; return 0; }
    choose_layout(n, dw, dh, &s_lay_cols, &s_lay_rows);
    return s_lay_cols * (nw > COOP_W ? nw : COOP_W);
}
static int  v_height(int dw, int dh, int nw, int nh)
{
    (void)dw; (void)dh; (void)nw;
    return s_lay_n > 1 && s_lay_rows > 1 ? s_lay_rows * nh : 0;
}
#define DIVIDER 0xFF202020u
#define EMPTY   0xFF0C0C0Cu
/* One row of grid row r (view line y) for columns c0.. of a canvas `width`
 * wide; cell 0 of row 0 is player 1's native row, already in out. */
static void grid_row(int r, int y, int c0, uint32_t *out, int width)
{
    int cw = width / (s_lay_cols ? s_lay_cols : 1);
    for (int c = c0; c < s_lay_cols; c++) {
        int idx = r * s_lay_cols + c, k = idx < s_lay_n ? s_lay_view[idx] : -1;
        uint32_t *o = out + c * cw;
        const uint32_t *p = NULL;
        if (k > 0 && slot_in(k) && y >= 0 && y < COOP_H)
            p = s_shm->slot[k].vid[s_shm->slot[k].vid_front & 1][y];
        for (int x = 0; x < cw; x++) o[x] = p && x < COOP_W ? (p[x] | 0xFF000000u) : (k > 0 ? 0xFF000000u : EMPTY);
    }
    for (int c = 1; c < s_lay_cols; c++) out[c * cw - 1] = out[c * cw] = DIVIDER;   /* thin dividers */
    if ((y == 0 && r > 0) || (y == VIEW_H - 1 && r < s_lay_rows - 1))
        for (int x = 0; x < width; x++) out[x] = DIVIDER;
}
static void v_scanline(const struct GVDP *vdp, int line, const uint32_t *native, int native_w, uint32_t *out, int width)
{
    (void)vdp;
    int cw = width / (s_lay_cols ? s_lay_cols : 1);
    memcpy(out, native, (size_t)(native_w < cw ? native_w : cw) * 4);
    for (int x = native_w; x < cw; x++) out[x] = 0xFF000000u;
    grid_row(0, line, 1, out, width);
}
static void v_extra(const struct GVDP *vdp, int line, uint32_t *out, int width)
{
    (void)vdp;
    grid_row(line / VIEW_H, line % VIEW_H, 0, out, width);
}
/* A short notice on player 1's picture (a refused join), a few seconds long. */
#include "overlay_draw.h"
enum { NOTE_W = 320, NOTE_H = 12, NOTE_TOP = 6, NOTE_FRAMES = 240 };
static uint32_t s_note_px[NOTE_W * NOTE_H];
static uint32_t s_note_until;
static int s_note_w;
static void coop_notice(const char *text)
{
    memset(s_note_px, 0, sizeof s_note_px);
    int n = (int)strlen(text);
    s_note_w = n * 8 + 8 > NOTE_W ? NOTE_W : n * 8 + 8;
    for (int i = 0; i < NOTE_W * NOTE_H; i++) if (i % NOTE_W < s_note_w) s_note_px[i] = 0xFF101820u;   /* its plate */
    gen_ovl_draw_text(s_note_px, NOTE_W, NOTE_H, 4, 2, text, 0xFFFFFFFFu, 1);
    s_note_until = (s_shm ? s_shm->host_frame : 0) + NOTE_FRAMES;
}
static void v_overlay(const struct GVDP *vdp, int line, uint32_t *out, int width)
{
    (void)vdp;
    if (s_role == 1 && s_shm && s_note_w && s_shm->host_frame < s_note_until && line >= NOTE_TOP && line < NOTE_TOP + NOTE_H) {
        int x0 = (width - s_note_w) / 2;
        if (x0 < 0) x0 = 0;
        for (int x = 0; x < s_note_w && x0 + x < width; x++) out[x0 + x] = s_note_px[(line - NOTE_TOP) * NOTE_W + x];
        return;
    }
    if (s_role != 2 || line < 0 || line >= COOP_H) return;
    memcpy(ME->vid[s_back][line], out, (size_t)(width < COOP_W ? width : COOP_W) * 4);
    if (line == VIEW_H - 1) { __sync_synchronize(); ME->vid_front = (uint32_t)s_back; s_back ^= 1; }
}
/* Rewind snapshots (runner local_states): the host tags each one with its
 * frame and asks the partners for a snapshot with the same tag; restoring it
 * makes them restore theirs. Outside co-op this is an inert 8-byte tag. */
static size_t v_pres_save(void *dst, size_t cap)
{
    if (!dst) return 8;
    if (cap < 8) return 0;
    uint32_t tag = s_role == 1 && s_shm ? s_shm->host_frame : 0;
    memcpy(dst, "DZCO", 4); memcpy((uint8_t *)dst + 4, &tag, 4);
    if (s_role == 1 && s_shm) s_shm->cap_tag = tag;
    return 8;
}
static int v_pres_load(const void *src, size_t size, int apply)
{
    if (size != 8 || memcmp(src, "DZCO", 4)) return 0;
    if (apply && s_role == 1 && s_shm) {
        uint32_t tag; memcpy(&tag, (const uint8_t *)src + 4, 4);
        if (tag) {
            s_shm->restore_tag = tag;
            __sync_synchronize();
            s_shm->restore_seq++;
        }
        s_joined = 0; s_shm->world_ready = 0;          /* our rewound world is the shared one */
    }
    return 1;
}
const GameVideo g_dizzy_coop_video = {
    .configure = v_configure, .enabled = v_enabled, .width = v_width,
    .scanline = v_scanline, .overlay_scanline = v_overlay,
    .presentation_state_save = v_pres_save, .presentation_state_load = v_pres_load,
    .height = v_height, .extra_scanline = v_extra,
};

/* The running lean (an experiment, dizzy_enh.c decides when): this player's Dizzy drawn tilted
 * forward. His sprite's pixels on this line are moved sideways, more at the top of the sprite
 * than at his feet (a shear of up to `lean` pixels), in the direction he runs (dir 1 right,
 * -1 left). Works on what is already in the sprite layer, so a player's colour is kept; also
 * outside co-op. */
void dizzy_coop_lean(const struct GVDP *v, const GVDPSpriteLayer *layer, int dir, int lean)
{
    static SatSprite sat[80];
    unsigned t = glue_peek16(0xFFFFBCCAu) & 0x7FFu, cw = glue_peek16(0xFFFFBCCCu), ch = glue_peek16(0xFFFFBCCEu);
    unsigned pl = glue_peek16(0xFFFFBCD0u) & 3u;
    if (cw < 1 || cw > 4 || ch < 1 || ch > 4 || !dir || lean <= 0) return;
    int ns = sat_read(v, sat, 80), line = layer->line;
    const SatSprite *sp = NULL;
    for (int i = 0; i < ns && !sp; i++)
        if ((sat[i].attr & 0x7FFu) == t && (sat[i].attr >> 13 & 3u) == pl) sp = &sat[i];
    if (!sp) return;
    int h = sp->h * 8, w = sp->w * 8, row = line - sp->y;
    if (row < 0 || row >= h || w > 32) return;
    int shift = ((h - 1 - row) * lean + (h - 1) / 2) / (h - 1);
    if (!shift) return;
    uint8_t ix[32], hi[32], on[32];
    for (int px = 0; px < w; px++) {
        int x = layer->offset + sp->x + px;
        on[px] = 0;
        if (x < 0 || x >= layer->total) continue;
        unsigned c = sat_pixel(v, sp, sp->x + px, line);
        if (!c || !layer->opaque[x] || (layer->index[x] != pl * 16u + c && layer->index[x] < GVDP_HOST_PALETTE_BASE)) continue;
        on[px] = 1; ix[px] = layer->index[x]; hi[px] = layer->high[x];
        layer->opaque[x] = 0;
    }
    for (int px = 0; px < w; px++) {
        int x = layer->offset + sp->x + px + dir * shift;
        if (!on[px] || x < 0 || x >= layer->total) continue;
        layer->index[x] = ix[px]; layer->high[x] = hi[px]; layer->opaque[x] = 1;
    }
}

/* The host-sprite hook is dizzy_enh.c's; this is co-op's part of it. */
void dizzy_coop_sprites(void *user, const struct GVDP *v, const GVDPSpriteLayer *layer) { ghost_sprites(user, v, layer); }

