#include "dsi_texpack.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PACK_MAGIC 0x53445455u /* "UTDS" */
#define PACK_VERSION 1u
#define SMALL_REGION_MAX_WORDS 16384u /* 128x128 pixels */
#define TABLE_SIZE 1024u              /* puissance de 2 */
#define TABLE_MAX_USED 700u
#define ROW_BUFFER_WORDS 2048u

typedef struct {
    uint32_t offset;
    uint16_t w;
    uint16_t h;
} IndexEntry;

typedef struct {
    int32_t tpag; /* -1 = case vide */
    uint16_t sx, sy, sw, sh;
    uint32_t arenaOffset;
} CacheSlot;

static struct {
    FILE* file;
    IndexEntry* index;
    uint32_t count;

    uint16_t* arena;
    size_t arenaWords;
    size_t arenaUsed;
    CacheSlot* table;
    uint32_t tableUsed;

    uint16_t* bigSlot;
    uint32_t bigStride, bigW, bigH;
    int32_t bigTpag;
    uint16_t bigSx, bigSy, bigSw, bigSh;
    uint32_t bigRw, bigRh;

    uint32_t hits, misses, flushes;
} P;

static uint16_t rowBuffer[ROW_BUFFER_WORDS];

static uint32_t hashKey(int32_t tpag, uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh)
{
    uint32_t h = (uint32_t)tpag * 2654435761u;
    h ^= sx * 40503u + sy * 9973u + sw * 31u + sh * 131u;
    h ^= h >> 15;
    return h & (TABLE_SIZE - 1u);
}

static void flushCache(void)
{
    for (uint32_t i = 0; i < TABLE_SIZE; i++) P.table[i].tpag = -1;
    P.tableUsed = 0;
    P.arenaUsed = 0;
    P.flushes++;
}

bool DsiTexPack_isOpen(void) { return P.file != NULL; }
uint32_t DsiTexPack_hits(void) { return P.hits; }
uint32_t DsiTexPack_misses(void) { return P.misses; }
uint32_t DsiTexPack_flushes(void) { return P.flushes; }

void DsiTexPack_close(void)
{
    if (P.file != NULL) fclose(P.file);
    free(P.index);
    free(P.arena);
    free(P.table);
    memset(&P, 0, sizeof(P));
}

bool DsiTexPack_open(const char* const* paths, int pathCount,
                     uint32_t expectedCount,
                     uint16_t* bigSlot, uint32_t bigStride,
                     uint32_t bigW, uint32_t bigH,
                     size_t arenaBytes)
{
    DsiTexPack_close();

    FILE* f = NULL;
    for (int i = 0; i < pathCount && f == NULL; i++) f = fopen(paths[i], "rb");
    if (f == NULL) return false;

    uint32_t header[4];
    if (fread(header, sizeof(header), 1, f) != 1 ||
        header[0] != PACK_MAGIC || header[1] != PACK_VERSION ||
        header[2] != expectedCount || header[2] == 0) {
        fclose(f);
        return false;
    }

    P.count = header[2];
    P.index = (IndexEntry*)malloc((size_t)P.count * sizeof(IndexEntry));
    P.table = (CacheSlot*)malloc(TABLE_SIZE * sizeof(CacheSlot));
    P.arenaWords = arenaBytes / sizeof(uint16_t);
    P.arena = (uint16_t*)malloc(P.arenaWords * sizeof(uint16_t));
    if (P.index == NULL || P.table == NULL || P.arena == NULL ||
        fread(P.index, sizeof(IndexEntry), P.count, f) != P.count) {
        fclose(f);
        DsiTexPack_close();
        return false;
    }

    P.file = f;
    P.bigSlot = bigSlot;
    P.bigStride = bigStride;
    P.bigW = bigW;
    P.bigH = bigH;
    P.bigTpag = -1;
    flushCache();
    P.flushes = 0;
    return true;
}

static bool readRows(uint32_t tpag, uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh,
                     uint16_t* dest)
{
    const IndexEntry* e = &P.index[tpag];
    if (sx == 0 && sw == e->w) {
        if (fseek(P.file, (long)e->offset + (long)sy * e->w * 2, SEEK_SET) != 0) return false;
        return fread(dest, 2, (size_t)sw * sh, P.file) == (size_t)sw * sh;
    }
    for (uint32_t y = 0; y < sh; y++) {
        long pos = (long)e->offset + ((long)(sy + y) * e->w + sx) * 2;
        if (fseek(P.file, pos, SEEK_SET) != 0) return false;
        if (fread(dest + (size_t)y * sw, 2, sw, P.file) != sw) return false;
    }
    return true;
}

static bool getBigRegion(int32_t tpag, uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh,
                         DsiTexRegion* out)
{
    if (P.bigSlot == NULL || sw > ROW_BUFFER_WORDS) return false;

    if (P.bigTpag != tpag || P.bigSx != sx || P.bigSy != sy ||
        P.bigSw != sw || P.bigSh != sh) {
        uint32_t rw = sw < P.bigW ? sw : P.bigW;
        uint32_t rh = sh < P.bigH ? sh : P.bigH;
        const IndexEntry* e = &P.index[tpag];
        P.bigTpag = -1;
        for (uint32_t y = 0; y < rh; y++) {
            uint32_t srcY = sy + (uint32_t)(((uint64_t)y * sh) / rh);
            long pos = (long)e->offset + ((long)srcY * e->w + sx) * 2;
            if (fseek(P.file, pos, SEEK_SET) != 0 ||
                fread(rowBuffer, 2, sw, P.file) != sw) return false;
            uint16_t* dst = P.bigSlot + (size_t)y * P.bigStride;
            for (uint32_t x = 0; x < rw; x++) {
                dst[x] = rowBuffer[((uint64_t)x * sw) / rw];
            }
        }
        P.bigTpag = tpag;
        P.bigSx = (uint16_t)sx;
        P.bigSy = (uint16_t)sy;
        P.bigSw = (uint16_t)sw;
        P.bigSh = (uint16_t)sh;
        P.bigRw = rw;
        P.bigRh = rh;
        P.misses++;
    } else {
        P.hits++;
    }

    out->base = P.bigSlot;
    out->stride = P.bigStride;
    out->rw = P.bigRw;
    out->rh = P.bigRh;
    return true;
}

bool DsiTexPack_getRegion(int32_t tpag, uint32_t sx, uint32_t sy,
                          uint32_t sw, uint32_t sh, DsiTexRegion* out)
{
    if (P.file == NULL || tpag < 0 || (uint32_t)tpag >= P.count ||
        sw == 0 || sh == 0) return false;
    const IndexEntry* e = &P.index[tpag];
    if (e->offset == 0 || sx + sw > e->w || sy + sh > e->h) return false;

    size_t words = (size_t)sw * sh;
    if (words > SMALL_REGION_MAX_WORDS || words > P.arenaWords) {
        return getBigRegion(tpag, sx, sy, sw, sh, out);
    }

    uint32_t slot = hashKey(tpag, sx, sy, sw, sh);
    for (uint32_t n = 0; n < TABLE_SIZE; n++, slot = (slot + 1u) & (TABLE_SIZE - 1u)) {
        CacheSlot* s = &P.table[slot];
        if (s->tpag < 0) break;
        if (s->tpag == tpag && s->sx == sx && s->sy == sy && s->sw == sw && s->sh == sh) {
            out->base = P.arena + s->arenaOffset;
            out->stride = sw;
            out->rw = sw;
            out->rh = sh;
            P.hits++;
            return true;
        }
    }

    P.misses++;
    if (P.arenaUsed + words > P.arenaWords || P.tableUsed >= TABLE_MAX_USED) {
        flushCache();
        slot = hashKey(tpag, sx, sy, sw, sh);
    }
    while (P.table[slot].tpag >= 0) slot = (slot + 1u) & (TABLE_SIZE - 1u);

    uint16_t* dest = P.arena + P.arenaUsed;
    if (!readRows((uint32_t)tpag, sx, sy, sw, sh, dest)) return false;

    CacheSlot* s = &P.table[slot];
    s->tpag = tpag;
    s->sx = (uint16_t)sx;
    s->sy = (uint16_t)sy;
    s->sw = (uint16_t)sw;
    s->sh = (uint16_t)sh;
    s->arenaOffset = (uint32_t)P.arenaUsed;
    P.arenaUsed += words;
    P.tableUsed++;

    out->base = dest;
    out->stride = sw;
    out->rw = sw;
    out->rh = sh;
    return true;
}
