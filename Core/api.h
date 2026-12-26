#pragma once
#include <stdint.h>
/* frontend <-> core interface */
typedef struct {
    void *ud;
    void (*on_exit)(void *ud);



} FrontendCallbacks;
int  emu_init(const char *game_path, const char *save_dir, const char *font_dir, FrontendCallbacks *cb, char *err, int errlen);
void emu_start(void);
int emu_game_file(const char *rel, uint8_t **out);     /* a file as the game sees it (its own saves too): size, -1 if missing; *out is malloc'ed */
int  emu_story_text(void);
/* Keep the field identity with the frame that the GL view actually acquired.
   flag (1.3.28): 1 on the staff_roll field frame, else 0; emu_view_frame
   surfaces it as is_new bit2 so the UI can dim the pad over the credits. */
typedef struct { char name[64]; int flag; } FieldTag;
void emu_capture_field(FieldTag *tag);
int emu_minimap_for_frame(float *out, const FieldTag *tag);
int emu_view_minimap(float *out);
int emu_minimap_state(float *out);                    /* serial, x, z, yaw: 0 off the field */
int emu_minimap_image(unsigned *pix, int cap);            /* ARGB, north up: returns w | h << 16 */
void emu_set_talk_range(int level);                    /* NPC talking reach: 0 as made, 1 wide, 2 very wide */
int emu_minimap_marks(char *out, int cap);            /* "kind x z name" lines, CP949 */
int emu_quest_journal(char *out, int cap);            /* chapter, goal and finished scenes as lines, see quest.c; maps by file name */
void emu_set_game_size(int w, int h);                 /* before emu_init: the game's screen mode */
void emu_game_size(int *w, int *h);
void emu_set_scale(int s);                              /* render resolution: s * 640 x s * 480 */
int  emu_need_index(void);                              /* first launch from a zip: big files need an index, */
int  emu_build_index(void);                             /* which is built here (any thread) ... */
int  emu_index_progress(void);                          /* ... 0..100 */
int  emu_view_frame(int *w, int *h, int *is_new);       /* GL thread of the user interface: texture with the newest frame, 0 = none.
                                                           *is_new is a bitmask (1.3.28): bit0 (1) the frame number changed,
                                                           bit1 (2) the frame's dialogue was drawn with a stale speech
                                                           config generation, bit2 (4) staff_roll credits (FieldTag.flag) */
void emu_view_reset(void);                              /* the GL context was lost */
void emu_shutdown(void);
void emu_set_pause(int paused);
void emu_set_speed(double speed);
void emu_key(int vk, int down);
/* controller functions, see pad.c */
enum { PAD_UP, PAD_LEFT, PAD_RIGHT, PAD_DOWN, PAD_OK, PAD_CANCEL, PAD_CAML, PAD_CAMR, PAD_CAMU, PAD_CAMD, PAD_LCLICK, PAD_RCLICK, PAD_ESC, PAD_F1, PAD_F2, PAD_F3, PAD_F4, PAD_F5, PAD_SPACE, PAD_DIARY, PAD_COUNT };
void emu_pad_button(int f, int down);
void emu_pad_sticks(float lx, float ly, float rx, float ry);   /* -1..1 */
void emu_pad_release(void);
void emu_pad_speed(float px_per_s);                    /* pointer speed at full deflection */
int  emu_pad_pointer(void);
int  emu_asset(const char *name, uint8_t **out);       /* file from the game's data*.pak (malloc'ed), 0 = missing */
void emu_mouse_abs(int x, int y);
void emu_mouse_rel(int dx, int dy);
void emu_mouse_button(int right, int down);
void emu_mouse_enable(int on);                         
int  emu_mouse_enabled(void);
int  emu_message(char *cp949, int cap);                /* last MessageBox text, 1 if new */
int  emu_get_frame(uint32_t *rgba, int *seq);          /* 640x480; 1 if changed since *seq */
int  emu_state_save(const char *path);
int  emu_state_load(const char *path);
int  emu_state_peek_thumb(const char *path, uint32_t *rgba);
int emu_state_size(const char *path);
int emu_ui_request(void);   /* 1 once: the game over menu wants the app's newest save loaded */                  /* the game size a state was made with: w << 16 | h, 0 if unreadable */
const char *emu_error(void);
int  emu_exited(void);
void emu_audio_render(int16_t *out, int frames);       /* 44100 Hz stereo */
void emu_set_volumes(float bgm, float se);

void emu_set_log(void (*sink)(const char *));
void emu_perf(double *fps, double *cpu);

/* Cheats (1.3.28, cheat.c). Toggle mask bits: 1 god (HP/barrier kept, no
   status ailments), 2 infinite magic/CP, 4 one-hit wins (some story battles
   excluded), 8 no battle on enemy contact. The reward multiplier is the
   value itself (1/2/5/10), applied to battle experience and money. Safe to
   call before emu_init: the setting is stored and applied by cheat_init. */
void emu_set_cheats(int mask, int reward_multiplier);
int  emu_cheat_do(int code);        /* one-shot: 1 heal the whole party, 2 fill money (999,999); 1 = queued, 0 = cannot now (not started / not on a field) */
int  emu_cheat_gold(void);          /* current money, -1 = unknown / not on a field, -2 = this game file cannot be cheated */
int  emu_unstuck_status(void);      /* <=0 cannot move (not on a field), 1 = on a field, can move, 2 = stuck detected */
int  emu_request_unstuck(void);     /* >0 queued: the party is moved to a nearby safe road on the next tick; <=0 failed */