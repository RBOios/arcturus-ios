#pragma once
/* see cheat.c */
enum { CHEAT_GOD = 1, CHEAT_MAGIC = 2, CHEAT_BLOW = 4, CHEAT_CALM = 8, CHEAT_DO_HEAL = 1, CHEAT_DO_GOLD = 2 };
void cheat_init(void);
void cheat_tick(void);        /* once per game frame */
void cheat_service(void);     /* between runs of the CPU loop */
