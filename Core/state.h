#pragma once
#include "emu.h"
void state_register(const char *name, void *ptr, u32 size);
void state_on_load(void (*fn)(void));
int  state_pending(void);
int  state_service(void);          /* returns 1 if a state was loaded */
int  state_blocking(int kind, const char *path);
int  state_peek_thumb(const char *path, u32 *pix);
