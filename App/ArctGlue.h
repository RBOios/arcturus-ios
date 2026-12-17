#pragma once
/* Swift <-> core glue: log capture and init with callbacks set up in C. */
int ios_emu_init(const char *game_path, const char *save_dir, char *err, int errlen);
int ios_cpu_use_jit(void);                 /* after init: 1 if the ARM64 JIT is active (expected 0 on iOS) */
int ios_log_copy(char *buf, int cap);      /* copies the tail of the core log, returns bytes */
