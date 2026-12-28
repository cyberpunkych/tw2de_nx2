/*
 * Early Switch 2 startup log. Session logging starts only in
 * ReXApp::SetupEnvironment, and the previous crash left rex_stderr.log empty
 * and no rex_crash.log. This file records each step with newlib stdio, which
 * already created switch/log/rex_stderr.log, and flushes every line.
 */

#include <rex/switch_boot_log.h>

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_rex_boot_started;
static int g_rex_boot_finished;
static int g_rex_diagnostics;
static pthread_mutex_t g_rex_boot_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_rex_diagnostics_once = PTHREAD_ONCE_INIT;

static void RexSwitchBootEnsureDir(void) {
    mkdir("sdmc:/switch/log", 0777);
    mkdir("/switch/log", 0777);
}

static void RexSwitchReadDiagnostics(void) {
    struct stat st;
    const int enabled = stat("sdmc:/switch/tw2de_diagnostics", &st) == 0 ||
                        stat("/switch/tw2de_diagnostics", &st) == 0;
    __atomic_store_n(&g_rex_diagnostics, enabled, __ATOMIC_RELAXED);
}

int RexSwitch2DiagnosticsEnabled(void) {
    static int initialized;
    if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE)) {
        pthread_once(&g_rex_diagnostics_once, RexSwitchReadDiagnostics);
        __atomic_store_n(&initialized, 1, __ATOMIC_RELEASE);
    }
    return __atomic_load_n(&g_rex_diagnostics, __ATOMIC_RELAXED);
}

static int Prefix(const char* s, const char* prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

/* Messages that remain useful after startup. */
static int RexSwitchBootImportant(const char* message) {
    if (!message)
        return 0;
    return Prefix(message, "[perf] ") || Prefix(message, "crash log ") ||
           Prefix(message, "fatal ") || Prefix(message, "abort()") ||
           Prefix(message, "std::terminate") || Prefix(message, "exit() outside") ||
           Prefix(message, "exception handler entered") ||
           Prefix(message, "RexGmCommit: software arena commit failed");
}

static int RexSwitchBootSuppressed(const char* message) {
#if defined(__SWITCH2__)
    if (__atomic_load_n(&g_rex_boot_finished, __ATOMIC_ACQUIRE))
        return !RexSwitchBootImportant(message);
#else
    (void)message;
#endif
    return 0;
}

static void RexSwitchBootWriteLocked(const char* message) {
    if (!g_rex_boot_started)
        RexSwitchBootEnsureDir();
    const char* mode = g_rex_boot_started ? "a" : "w";
    FILE* file = fopen("sdmc:/switch/log/rex_boot.log", mode);
    if (!file) {
        file = fopen("/switch/log/rex_boot.log", mode);
    }
    if (!file)
        return;
    g_rex_boot_started = 1;
    fprintf(file, "%s\n", message ? message : "(null)");
    fflush(file);
    fsync(fileno(file));
    fclose(file);
}

void RexSwitchBootLog(const char* message) {
    if (RexSwitchBootSuppressed(message))
        return;
    pthread_mutex_lock(&g_rex_boot_mu);
    if (!RexSwitchBootSuppressed(message))
        RexSwitchBootWriteLocked(message);
    pthread_mutex_unlock(&g_rex_boot_mu);
}

void RexSwitchBootLogf(const char* fmt, ...) {
    /* The format strings of important messages start with the same prefixes as their output. */
    if (RexSwitchBootSuppressed(fmt))
        return;
    char line[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt ? fmt : "", ap);
    va_end(ap);
    RexSwitchBootLog(line);
}

void RexSwitchBootLogFinishStartup(void) {
#if defined(__SWITCH2__)
    if (__atomic_load_n(&g_rex_boot_finished, __ATOMIC_ACQUIRE) || RexSwitch2DiagnosticsEnabled())
        return;
    pthread_mutex_lock(&g_rex_boot_mu);
    if (!__atomic_load_n(&g_rex_boot_finished, __ATOMIC_RELAXED)) {
        RexSwitchBootWriteLocked("startup complete: routine boot logging stopped; errors and performance summaries remain");
        __atomic_store_n(&g_rex_boot_finished, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_rex_boot_mu);
#endif
}

__attribute__((constructor(103)))
static void RexSwitchBootAfterProfiler(void) {
    RexSwitchBootLog("constructor 103: profiler constructors finished");
}
