/*
 * dstex : convertit les textures de VOTRE data.win en textures.bin pour la DSi.
 * Usage : dstex data.win textures.bin
 * Le fichier produit contient des images du jeu : ne le partagez jamais.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

#define PACK_MAGIC 0x53445455u
#define PACK_VERSION 1u

typedef struct { uint32_t offset; uint16_t w, h; } PackIndex;

typedef struct {
    bool present;
    uint16_t sx, sy, w, h;
    int16_t page;
} ItemDesc;

/* Rend les octets PNG d'une page ; l'appelant libere avec free(). */
typedef uint8_t* (*PageLoader)(void* user, uint32_t page, size_t* size);

static uint16_t toPixel(const uint8_t* rgba)
{
    uint16_t p = (uint16_t)((rgba[0] >> 3) | ((rgba[1] >> 3) << 5) | ((rgba[2] >> 3) << 10));
    if (rgba[3] >= 128) p |= 0x8000;
    return p;
}

/* Coeur de la conversion (aussi utilise par les tests). */
int dstexWritePack(FILE* out, const ItemDesc* items, uint32_t itemCount,
                   uint32_t pageCount, PageLoader loader, void* user,
                   uint64_t* totalBytes)
{
    PackIndex* index = (PackIndex*)calloc(itemCount, sizeof(PackIndex));
    uint32_t header[4] = { PACK_MAGIC, PACK_VERSION, itemCount, 0 };
    if (!index) return 1;
    fwrite(header, sizeof header, 1, out);
    fwrite(index, sizeof(PackIndex), itemCount, out);
    uint64_t offset = sizeof header + (uint64_t)itemCount * sizeof(PackIndex);
    int failed = 0;

    for (uint32_t page = 0; page < pageCount && !failed; page++) {
        bool needed = false;
        for (uint32_t i = 0; i < itemCount; i++)
            if (items[i].present && items[i].page == (int16_t)page) { needed = true; break; }
        if (!needed) continue;

        size_t pngSize = 0;
        uint8_t* png = loader(user, page, &pngSize);
        if (!png) { fprintf(stderr, "page %u illisible\n", page); failed = 1; break; }
        int w, h, comp;
        uint8_t* rgba = stbi_load_from_memory(png, (int)pngSize, &w, &h, &comp, 4);
        free(png);
        if (!rgba) { fprintf(stderr, "page %u : PNG invalide (%s)\n", page, stbi_failure_reason()); failed = 1; break; }

        for (uint32_t i = 0; i < itemCount; i++) {
            const ItemDesc* it = &items[i];
            if (!it->present || it->page != (int16_t)page || it->w == 0 || it->h == 0) continue;
            if ((int)it->sx + it->w > w || (int)it->sy + it->h > h) {
                fprintf(stderr, "TPAG %u hors de la page %u : ignore\n", i, page);
                continue;
            }
            uint16_t* row = (uint16_t*)malloc((size_t)it->w * 2);
            if (!row) { failed = 1; break; }
            index[i].offset = (uint32_t)offset;
            index[i].w = it->w;
            index[i].h = it->h;
            fseek(out, (long)offset, SEEK_SET);
            for (uint32_t y = 0; y < it->h; y++) {
                const uint8_t* src = rgba + ((size_t)(it->sy + y) * w + it->sx) * 4;
                for (uint32_t x = 0; x < it->w; x++) row[x] = toPixel(src + x * 4);
                fwrite(row, 2, it->w, out);
            }
            free(row);
            offset += (uint64_t)it->w * it->h * 2;
        }
        stbi_image_free(rgba);
        fprintf(stderr, "page %u/%u convertie\r", page + 1, pageCount);
    }

    if (!failed) {
        fseek(out, (long)sizeof header, SEEK_SET);
        fwrite(index, sizeof(PackIndex), itemCount, out);
    }
    if (totalBytes) *totalBytes = offset;
    free(index);
    return failed;
}

#ifndef DSTEX_NO_MAIN
#include "data_win.h"

typedef struct { FILE* f; DataWin* dw; } LoaderCtx;

static uint8_t* loadPage(void* user, uint32_t page, size_t* size)
{
    LoaderCtx* c = (LoaderCtx*)user;
    Texture* t = &c->dw->txtr.textures[page];
    if (!t->present || t->blobSize == 0) return NULL;
    uint8_t* buf = (uint8_t*)malloc(t->blobSize);
    if (!buf) return NULL;
    if (fseek(c->f, (long)t->blobOffset, SEEK_SET) != 0 ||
        fread(buf, 1, t->blobSize, c->f) != t->blobSize) { free(buf); return NULL; }
    *size = t->blobSize;
    return buf;
}

int main(int argc, char** argv)
{
    if (argc != 3) { fprintf(stderr, "usage : dstex data.win textures.bin\n"); return 2; }

    DataWinParserOptions o;
    memset(&o, 0, sizeof o);
    o.parseGen8 = o.parseTpag = o.parseTxtr = o.parseStrg = true;
    o.lazyLoadTextures = true;
    o.loadType = DATAWINLOADTYPE_LOAD_PER_CHUNK;
    DataWin* dw = DataWin_parse(argv[1], o);
    if (!dw || dw->tpag.count == 0 || dw->txtr.count == 0) {
        fprintf(stderr, "data.win illisible ou sans textures\n");
        return 1;
    }

    fprintf(stderr, "Jeu : %s | %u pages de textures, %u images\n",
            dw->gen8.displayName ? dw->gen8.displayName : "(nom inconnu)",
            dw->txtr.count, dw->tpag.count);
    ItemDesc* items = (ItemDesc*)calloc(dw->tpag.count, sizeof(ItemDesc));
    for (uint32_t i = 0; i < dw->tpag.count; i++) {
        TexturePageItem* s = &dw->tpag.items[i];
        items[i].present = s->present && s->texturePageId >= 0 &&
                           (uint32_t)s->texturePageId < dw->txtr.count;
        items[i].sx = s->sourceX; items[i].sy = s->sourceY;
        items[i].w = s->sourceWidth; items[i].h = s->sourceHeight;
        items[i].page = s->texturePageId;
    }

    LoaderCtx ctx = { fopen(argv[1], "rb"), dw };
    FILE* out = fopen(argv[2], "wb");
    if (!ctx.f || !out) { fprintf(stderr, "impossible d'ouvrir les fichiers\n"); return 1; }

    uint64_t total = 0;
    int rc = dstexWritePack(out, items, dw->tpag.count, dw->txtr.count, loadPage, &ctx, &total);
    fclose(out);
    if (rc) { fprintf(stderr, "\nechec de la conversion\n"); return 1; }
    fprintf(stderr, "\nTermine : %u images, %.1f Mo\n", dw->tpag.count, total / 1048576.0);
    return 0;
}
#endif
