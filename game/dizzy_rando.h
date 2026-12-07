/* dizzy_rando.h — item randomizer v2 (see dizzy_rando.c). */
#ifndef DIZZY_RANDO_H
#define DIZZY_RANDO_H
#include <stddef.h>
#include <stdint.h>

/* Share code: seven letters for seed + progression + random start + stars (0-5). 1 = ok. */
int      dizzy_rando_code_make(uint32_t seed, int mode, int random_start, int stars, char out[8]);
int      dizzy_rando_code_read(const char *code, uint32_t *seed, int *mode, int *random_start, int *stars);
void     dizzy_rando_running_code(char out[8]);
void     dizzy_rando_configure(int enabled, uint32_t seed, int random_start, int mode, int stars);   /* stars: 0, 50 .. 250 */  /* mode: RANDO_* */
int      dizzy_rando_hook(uint32_t pc);      /* 1 = the routine was replaced (rts) */
uint32_t dizzy_rando_seed(void);             /* seed of the running game, 0 = not randomized */
int      dizzy_rando_active(void);
void     dizzy_rando_spawn(int rec, uint8_t out[6]);   /* record's start room/X/Y (big-endian words) */
void     dizzy_rando_request_home(void);     /* RETURN HOME: teleport on the next frame */
int      dizzy_rando_inv_asking(void);      /* the inventory's warp-home question is up */

size_t   dizzy_rando_state_size(void);
int      dizzy_rando_state_size_ok(size_t n);  /* a saved block of n bytes loads (older ones too) */
uint32_t dizzy_rando_random_seed(void);      /* a new random seed (1..2^32-1) */
size_t   dizzy_rando_feedback_context(void *data, size_t size, int load);   /* GameSpec.feedback_context */
void     dizzy_rando_state_save(void *dst);
void     dizzy_rando_state_load(const void *src, size_t size);
void     dizzy_rando_state_reset(void);
#endif
