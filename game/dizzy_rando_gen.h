/* dizzy_rando_gen.h — the randomizer's seed generator (see dizzy_rando_gen.c).
 * Plain C, no game or runtime dependencies: tools/rando/parity.py builds it on its own. */
#ifndef DIZZY_RANDO_GEN_H
#define DIZZY_RANDO_GEN_H
#include <stdint.h>

#include "dizzy_rando_world.h"

/* progression mode (gen.MODES) */
enum { RANDO_RANDOM, RANDO_QUICK, RANDO_DEEP, RANDO_MODES };

typedef struct {
    uint8_t start;                  /* k_rw_start index */
    uint8_t mode;                   /* RANDO_* */
    uint8_t item[RW_POOL];          /* item record at pool spot i (k_rw_pool[i]'s position) */
    int8_t  sphere[RW_POOL];        /* that item's sphere, -1 = never reached */
    int     attempts;               /* fill attempts, all placements of the mode together */
    /* why attempts were rejected (stats) */
    int     rej_fill, rej_unbeatable;
} RandoResult;

/* Seed 1..2^32-1, mode RANDO_*. Returns 1 and fills *out, or 0 when no placement was found
 * (RW_MAX_ATTEMPTS attempts per placement; never seen). */
int rando_generate(uint32_t seed, int random_start, int mode, RandoResult *out);

/* How many progression items the goal needs (minimal playthrough), for the stats tool. */
int rando_needed(const RandoResult *r);
/* needed[i] = 1 when the item at pool spot i is needed (the goal fails without it). */
int rando_needed_flags(const RandoResult *r, uint8_t *needed);

/* Stars (the game's "stars" option). Picks up to `want` of the 250 stars that the finished
 * game can collect, by the seed: keep[i] = 1 for k_rw_star_id[i] (the rooms' 220 pickups, then
 * the bubbles' 10 and the mine cart's 20). A room star counts when its region is reached with
 * everything found and the region's star rule is met; a sub-game's star when the sub-game can
 * be played. Returns how many were kept. */
int rando_pick_stars(const RandoResult *r, uint32_t seed, int want, uint8_t *keep);
/* rando_needed_flags then also asks for these stars; NULL = the goal alone. rando_generate
 * resets it. keep must stay valid. */
void rando_set_star_goal(const uint8_t *keep);
#endif
