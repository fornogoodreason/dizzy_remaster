/* dizzy_menu.h — in-game pages in the game's own look, run timer, item tracker. */
#ifndef DIZZY_MENU_H
#define DIZZY_MENU_H

#include <stddef.h>
#include <stdint.h>

int    dizzy_menu_hook(uint32_t pc);      /* 1 = the routine at pc was replaced */
void   dizzy_menu_frame_pre(void);         /* scheduler fiber, between ticks */
int    dizzy_menu_page_open(void);         /* a page is on screen (the timer stops) */

size_t dizzy_menu_state_size(void);
void   dizzy_menu_state_save(void *dst);
void   dizzy_menu_state_load(const void *src, int count_load);
void   dizzy_menu_state_reset(void);

/* One of the port's own texts in the game's language, in the font's own codes (dizzy_lang.h). */
const char *dizzy_menu_tr(const char *en);
/* UTF-8 text to the game font's codes (accented letters as in its text banks). */
void dizzy_menu_encode(const char *utf8, char *out, size_t cap);

#endif
