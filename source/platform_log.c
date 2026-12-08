#include <stdio.h>

#include "log.h"

static FILE* mirrorFile;

void platformLogSetFile(FILE* file) {
    mirrorFile = file;
}

void platformLog(const logType type, const char *format, va_list va) {
    FILE *out = stderr;
    const char* prefix = "";
    switch (type) {
        case LOG_TYPE_NORMAL:
            out = stdout;
            break;
        case LOG_TYPE_WARNING:
            prefix = "Warning: ";
            break;
        case LOG_TYPE_ERROR:
            prefix = "Error: ";
            break;
        case LOG_TYPE_DEBUG:
            prefix = "Debug: ";
            break;
    }

    fputs(prefix, out);
    va_list outArgs;
    va_copy(outArgs, va);
    vfprintf(out, format, outArgs);
    va_end(outArgs);

    if (mirrorFile != NULL && mirrorFile != out) {
        fputs(prefix, mirrorFile);
        va_list fileArgs;
        va_copy(fileArgs, va);
        vfprintf(mirrorFile, format, fileArgs);
        va_end(fileArgs);
    }
}
