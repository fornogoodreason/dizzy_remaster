/* dizzy_coop.h — drop-in / drop-out co-op (see dizzy_coop.c). */
#ifndef DIZZY_COOP_H
#define DIZZY_COOP_H
#include <stdint.h>
struct GameVideo;
void     dizzy_coop_init(void);            /* DIZZY_COOP=host|guest, DIZZY_COOP_NAME/SLOT/JOIN */
int      dizzy_coop_host_start(const char *ini_path);  /* become the main instance (no partner yet) */
int      dizzy_coop_role(void);            /* 0 off, 1 main instance, 2 partner */
int      dizzy_coop_slot(void);
void     dizzy_coop_rando_publish(uint32_t seed, int random_start, int mode, int start);  /* host */
int      dizzy_coop_rando_host(uint32_t *seed, int *random_start, int *mode, int *start);  /* partner: 1 = known */            /* this instance's player number - 1 (0 outside co-op) */
void     dizzy_coop_join(int player);      /* main instance: player 2..4 joins */
void     dizzy_coop_leave(int player);     /* main instance: player 2..4 leaves */
int      dizzy_coop_player_state(int player);   /* 0 out, 1 in, 2 joining, 3 game over, 4 join requested */
int      dizzy_coop_max_players(void);     /* players in at once (screen layout) */
void     dizzy_coop_frame_pre(void);
uint16_t dizzy_coop_pad(uint16_t local);   /* partner: its pad from the main instance */
int      dizzy_coop_hook(uint32_t pc);     /* always returns 0 */
void     dizzy_coop_rejoin(void);          /* after a state load */
void     dizzy_coop_state_file(const char *path, int loaded);   /* GameSpec.on_state_file */
void     dizzy_coop_set_start_lives(int lives);
void     dizzy_coop_leave_self(void);      /* partner: leave the game (pause page) */
int      dizzy_coop_pause_claim(void);     /* pause page: 1 = ours (nobody else has it) */
void     dizzy_coop_pause_release(void);
int      dizzy_coop_paused_by(void);       /* player (1-4) in the pause page, 0 = none or us */
uint32_t dizzy_coop_run_frames(uint32_t local);   /* run timer: player 1's (publishes on player 1) */
void     dizzy_coop_share_found(uint32_t found[2]);        /* items found: OR with everyone's */
void     dizzy_coop_run_reset(const uint32_t found[2]);    /* player 1: new game or load */
int      dizzy_coop_start_lives(int local);       /* lives a new game starts with */
extern const struct GameVideo g_dizzy_coop_video;
/* Each player's lives, kept with a saved game (8 bytes in the state blob; dizzy_spec.c). */
void dizzy_coop_lives_save(uint8_t out[8]);
void dizzy_coop_lives_load(const uint8_t *in);

struct GVDP; struct GVDPSpriteLayer;
void dizzy_coop_lean(const struct GVDP *v, const struct GVDPSpriteLayer *layer, int dir, int lean);
void dizzy_coop_sprites(void *user, const struct GVDP *v, const struct GVDPSpriteLayer *layer);

#endif
