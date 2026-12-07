/* dizzy_enh.h — optional enhancements (run, settings, dev hooks).
 * See dizzy_enh.c. */
#ifndef DIZZY_ENH_H
#define DIZZY_ENH_H
#include <stddef.h>
#include <stdint.h>

void   dizzy_enh_load_settings(const char *settings_path);
int    dizzy_enh_hook(uint32_t pc);
void   dizzy_enh_teleport(int room, int x, int y);   /* game fiber only */
void   dizzy_enh_frame_pre(uint64_t frame);  /* counts host frames for DIZZY_TEST_XYZ */          /* always returns 0 */
size_t dizzy_enh_state_size(void);
void   dizzy_enh_state_save(void *dst);
void   dizzy_enh_state_load(const void *src);
void   dizzy_enh_state_reset(void);

/* Settings for the in-game pages (dizzy_menu.c): the same values as the F10 panel. */
enum { ENH_RUN, ENH_RANDO, ENH_SEED_FIXED, ENH_RSTART, ENH_PROG, ENH_LIVES, ENH_MENU, ENH_COOP, ENH_P2, ENH_P3, ENH_P4, ENH_STARS, ENH_DIFF, ENH_LAYOUT };   /* DIFF: 0 easy, 1 normal, 2 hard; LAYOUT: 0 Mega Drive, 1 modern */   /* P2-P4: 1 = in (or joining) */
int    dizzy_enh_get(int which);
void   dizzy_enh_set(int which, int v);
unsigned long dizzy_enh_seed(void);          /* fixed seed, 0 = random */
void   dizzy_enh_set_seed(unsigned long seed);
void   dizzy_enh_save_ini(void);
const char *dizzy_enh_user_path(const char *name, char *buf, size_t cap);   /* next to the ini */

struct GameOptions;
extern const struct GameOptions g_dizzy_options;   /* F10 options panel */

#endif
