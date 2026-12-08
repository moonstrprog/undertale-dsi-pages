#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#ifdef ARM9
#include <nds.h>
#endif

static void *dsi_stbds_realloc(void *context, void *ptr, size_t size)
{
    (void)context;
    void *p = realloc(ptr, size);
    if (p == NULL) {
        struct mallinfo mi = mallinfo();
        printf("OOM realloc: taille=%u, libres=%u Ko, blocs=%u\n",
               (unsigned)size, (unsigned)(mi.fordblks / 1024),
               (unsigned)(mi.ordblks));
        fprintf(stderr, "OOM realloc: taille=%u, libres=%u Ko, blocs=%u\n",
                (unsigned)size, (unsigned)(mi.fordblks / 1024),
                (unsigned)(mi.ordblks));
        printf("appel=%08lx\n", (unsigned long)__builtin_return_address(0));
        fprintf(stderr, "appel=%08lx\n", (unsigned long)__builtin_return_address(0));
        fflush(stdout);
        fclose(stdout);
#ifdef ARM9
        while (1) {
            swiWaitForVBlank();
        }
#endif
    }
    return p;
}

static void dsi_stbds_free(void *context, void *ptr)
{
    (void)context;
    free(ptr);
}

#define STBDS_REALLOC(context, ptr, size) dsi_stbds_realloc((context), (ptr), (size))
#define STBDS_FREE(context, ptr) dsi_stbds_free((context), (ptr))
#define STB_DS_IMPLEMENTATION
#include "stb_ds.h"
