#include "ArctGlue.h"
#include "api.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>

extern int cpu_use_jit;

#define LOG_CAP 65536
static char log_buf[LOG_CAP];
static int log_len;
static pthread_mutex_t log_mx = PTHREAD_MUTEX_INITIALIZER;

static FILE *log_file;
void ios_log_set_file(const char *path) {
    pthread_mutex_lock(&log_mx);
    if (log_file) fclose(log_file);
    log_file = path ? fopen(path, "a") : NULL;
    if (log_file) { fprintf(log_file, "\n==== session start ====\n"); fflush(log_file); }
    pthread_mutex_unlock(&log_mx);
}

static void log_sink(const char *s) {
    pthread_mutex_lock(&log_mx);
    if (log_file) { fprintf(log_file, "%s\n", s); fflush(log_file); }
    int n = (int)strlen(s);
    if (n > LOG_CAP - 2) { s += n - (LOG_CAP - 2); n = LOG_CAP - 2; }
    if (log_len + n + 1 > LOG_CAP) {
        int drop = log_len + n + 1 - LOG_CAP;
        memmove(log_buf, log_buf + drop, log_len - drop);
        log_len -= drop;
    }
    memcpy(log_buf + log_len, s, n);
    log_len += n;
    log_buf[log_len++] = '\n';
    log_buf[log_len] = 0;
    pthread_mutex_unlock(&log_mx);
    fprintf(stderr, "%s\n", s);
}

static void on_exit(void *ud) { (void)ud; log_sink("[frontend] emulation thread exited"); }
static FrontendCallbacks cbs = { NULL, on_exit };

int ios_emu_init(const char *game_path, const char *save_dir, char *err, int errlen) {
    emu_set_log(log_sink);
    cpu_use_jit = 0; /* iOS forbids executable memory without the allow-jit entitlement:
                        do not even attempt the RWX mmap, run the interpreter */
    return emu_init(game_path, save_dir, "", &cbs, err, errlen);
}

int ios_cpu_use_jit(void) { return cpu_use_jit; }

void ios_log_line(const char *s) { if (s) log_sink(s); }

int ios_log_copy(char *buf, int cap) {
    pthread_mutex_lock(&log_mx);
    int n = log_len < cap - 1 ? log_len : cap - 1;
    memcpy(buf, log_buf + (log_len - n), n);
    buf[n] = 0;
    pthread_mutex_unlock(&log_mx);
    return n;
}
