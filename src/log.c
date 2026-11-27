#include <windows.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>

#include "log.h"

static CRITICAL_SECTION ffp_log_cs;
static bool ffp_log_cs_ready;
static FILE *ffp_log_fp;

void ffp_log_init(void)
{
    if (!ffp_log_cs_ready) {
        InitializeCriticalSection(&ffp_log_cs);
        ffp_log_cs_ready = true;
    }

    EnterCriticalSection(&ffp_log_cs);

    if (ffp_log_fp == NULL) {
        ffp_log_fp = fopen("C:\\idacffb.log", "a");

        if (ffp_log_fp != NULL) {
            setvbuf(ffp_log_fp, NULL, _IOLBF, 0);
            fprintf(ffp_log_fp,
                    "\n===== idacffb proxy started (pid %lu) =====\n",
                    (unsigned long) GetCurrentProcessId());
            fflush(ffp_log_fp);
        }
    }

    LeaveCriticalSection(&ffp_log_cs);
}

void ffp_log(const char *fmt, ...)
{
    SYSTEMTIME st;
    char msg[1024];
    va_list ap;

    if (!ffp_log_cs_ready) {
        return;
    }

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    EnterCriticalSection(&ffp_log_cs);
    GetLocalTime(&st);

    if (ffp_log_fp != NULL) {
        fprintf(ffp_log_fp,
                "%04u-%02u-%02u %02u:%02u:%02u.%03u [%5lu] %s\n",
                st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                (unsigned long) GetCurrentThreadId(),
                msg);
        fflush(ffp_log_fp);
    } else {
        OutputDebugStringA(msg);
        OutputDebugStringA("\n");
    }

    LeaveCriticalSection(&ffp_log_cs);
}
