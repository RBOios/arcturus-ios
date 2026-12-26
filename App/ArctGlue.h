#pragma once
/* Swift <-> core glue: log capture and init with callbacks set up in C. */
int ios_emu_init(const char *game_path, const char *save_dir, char *err, int errlen);
int ios_cpu_use_jit(void);                 /* after init: 1 if the ARM64 JIT is active (expected 0 on iOS) */
int ios_log_copy(char *buf, int cap);      /* copies the tail of the core log, returns bytes */
void ios_log_line(const char *s);          /* appends one line (startup breadcrumbs) */
void ios_log_set_file(const char *path);   /* also append every line to this file (Documents/arctport.log) */

/* Renderer sharegroup (implemented in Core/gfx_ios.m): the UI and the core must share one
   EAGLSharegroup so slot textures are visible in both contexts. Either side may go first:
   the UI passes its group with the setter, or takes the core's group from the getter. */
void ios_gfx_set_sharegroup(void *sharegroup);   /* EAGLSharegroup* */
void *ios_gfx_sharegroup(void);                  /* EAGLSharegroup*, never NULL */

/* Dialogue text size (Android Native.setSpeechSize): percent is
   100/115/130/150; bounds holds count boxes of x0,y0,x1,y1 in game
   coordinates (the visible pad controls over the picture), so the core
   can keep dialogue clear of them. 1.3.28: at 100% an empty bounds
   keeps the game's original dialogue box, while boxes make the core
   redraw it at the same size only when a letter overlaps a control.
   Declared here because the core keeps it out of api.h (Android glue.c
   externs it the same way). */
void gfx_speech_size(int percent, const int *bounds, int count);
/* Minimap state of the frame actually on screen (serial, x, z, yaw;
   0 off the field), so the map never shows the previous field during a
   transition. api.h declares it too; the identical redeclaration keeps
   Swift building whichever side lands first. */
int emu_view_minimap(float *out);
