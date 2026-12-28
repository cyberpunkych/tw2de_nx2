#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Flushed startup breadcrumbs for Switch 2. Writes sdmc:/switch/log/rex_boot.log. */
void RexSwitchBootLog(const char* message);
void RexSwitchBootLogf(const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

/* Called after the first successful presentation. */
void RexSwitchBootLogFinishStartup(void);

/* Diagnostic captures and readbacks are off unless sdmc:/switch/tw2de_diagnostics exists at startup. */
int RexSwitch2DiagnosticsEnabled(void);

#ifdef __cplusplus
}
#endif
