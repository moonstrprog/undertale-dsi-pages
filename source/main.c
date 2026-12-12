/* Undertale DSi prototype: bitmap renderer and input loop, without audio */
#include <stdio.h>
#include <string.h>
#include <malloc.h>
#include "data_win.h"
#include "vm.h"
#include "runner.h"
#include "runner_keyboard.h"
#include "noop_renderer.h"
#include "noop_audio_system.h"
#include "noop_file_system.h"
#include "log.h"
#ifdef ARM9
#include "dsi_intro_renderer.h"
#include "dsi_audio_system.h"
#include "dsi_texpack.h"
#include <nds.h>
#include <filesystem.h>
#include <fat.h>
#endif

#ifdef ARM9
static const char *sdLogStatus = "SDLOG: not initialized";
static FILE *sdDebugLog = NULL;

typedef struct {
    uint32_t mask;
    int32_t keyCode;
} DsiKeyBinding;

static const DsiKeyBinding dsiKeyBindings[] = {
    { KEY_UP, VK_UP },
    { KEY_DOWN, VK_DOWN },
    { KEY_LEFT, VK_LEFT },
    { KEY_RIGHT, VK_RIGHT },
    { KEY_A, 'Z' },
    { KEY_B, 'X' },
    { KEY_X, 'C' },
    { KEY_Y, VK_SHIFT },
    { KEY_START, VK_ENTER },
    { KEY_SELECT, VK_ESCAPE }
};

static void updateDsiKeyboard(RunnerKeyboardState *keyboard,
                              uint32_t heldKeys, uint32_t previousHeldKeys)
{
    for (size_t i = 0; i < sizeof(dsiKeyBindings) / sizeof(dsiKeyBindings[0]); i++) {
        uint32_t mask = dsiKeyBindings[i].mask;
        bool held = (heldKeys & mask) != 0;
        bool wasHeld = (previousHeldKeys & mask) != 0;
        if (held && !wasHeld) {
            RunnerKeyboard_onKeyDown(keyboard, dsiKeyBindings[i].keyCode);
        } else if (!held && wasHeld) {
            RunnerKeyboard_onKeyUp(keyboard, dsiKeyBindings[i].keyCode);
        }
    }
}
#endif

static void mainPrint(FILE *out, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    va_list fileArgs;
    va_copy(fileArgs, args);
    vfprintf(out, format, args);
    va_end(args);
#ifdef ARM9
    if (sdDebugLog != NULL && sdDebugLog != out) {
        vfprintf(sdDebugLog, format, fileArgs);
    }
#endif
    va_end(fileArgs);
}

static void mem(const char *label)
{
    struct mallinfo mi = mallinfo();
    mainPrint(stdout, "%s: %u Ko\n", label, (unsigned)(mi.uordblks / 1024));
}

static void dumpDrawEventChain(DataWin *dw, int32_t objectIndex)
{
    for (uint32_t depth = 0; depth < 16; depth++) {
        if (objectIndex < 0 || (uint32_t)objectIndex >= dw->objt.count) break;

        GameObject *object = &dw->objt.objects[objectIndex];
        mainPrint(stdout, "draw chain: %s index=%d parent=%d drawEventTypes=%u\n",
                  object->name, (int)objectIndex, (int)object->parentId,
                  (unsigned)object->eventLists[EVENT_DRAW].eventCount);
        objectIndex = object->parentId;
    }
}

static void dumpRoomSpritePages(Runner *runner)
{
    DataWin *dw = runner->dataWin;
    uint32_t instanceCount = (uint32_t)arrlen(runner->instances);

    mainPrint(stdout, "draw trace: enabled=%u views=%u room=%s instances=%u drawables=%u runtimeLayers=%u\n",
              (unsigned)runner->drawEnabled, (unsigned)runner->viewsEnabled,
              runner->currentRoom != NULL ? runner->currentRoom->name : "<none>",
              (unsigned)instanceCount, (unsigned)arrlen(runner->cachedDrawables),
              (unsigned)arrlen(runner->runtimeLayers));

    for (uint32_t i = 0; i < instanceCount; i++) {
        Instance *inst = runner->instances[i];
        if (!inst->active || inst->spriteIndex < 0 ||
            (uint32_t)inst->spriteIndex >= dw->sprt.count) {
            continue;
        }

        Sprite *sprite = &dw->sprt.sprites[inst->spriteIndex];
        if (sprite->textureCount == 0) continue;

        int32_t frame = (int32_t)inst->imageIndex % (int32_t)sprite->textureCount;
        if (frame < 0) frame += (int32_t)sprite->textureCount;
        int32_t tpagIndex = sprite->tpagIndices[frame];
        if (tpagIndex < 0 || (uint32_t)tpagIndex >= dw->tpag.count) continue;

        TexturePageItem *item = &dw->tpag.items[tpagIndex];
        int32_t page = item->texturePageId;
        if (page < 0 || (uint32_t)page >= dw->txtr.count) continue;

        const char *objectName = "<unknown>";
        uint32_t drawEventCount = 0;
        if (inst->objectIndex >= 0 && (uint32_t)inst->objectIndex < dw->objt.count) {
            GameObject *object = &dw->objt.objects[inst->objectIndex];
            objectName = object->name;
            drawEventCount = object->eventLists[EVENT_DRAW].eventCount;
        }

        int32_t drawableLayerOrder = -1;
        int32_t drawableElementOrder = -1;
        for (uint32_t j = 0; j < (uint32_t)arrlen(runner->cachedDrawables); j++) {
            Drawable *drawable = &runner->cachedDrawables[j];
            if (drawable->type == DRAWABLE_INSTANCE && drawable->instance == inst) {
                drawableLayerOrder = (int32_t)drawable->layerOrder;
                drawableElementOrder = drawable->elementOrder;
                break;
            }
        }

        int32_t runtimeLayerIndex = -1;
        int32_t runtimeLayerVisible = -1;
        int32_t runtimeLayerElementCount = 0;
        int32_t runtimeLayerHasInstance = 0;
        for (uint32_t j = 0; j < (uint32_t)arrlen(runner->runtimeLayers); j++) {
            RuntimeLayer *layer = &runner->runtimeLayers[j];
            if ((int32_t)layer->id != inst->layer) continue;
            runtimeLayerIndex = (int32_t)j;
            runtimeLayerVisible = layer->visible ? 1 : 0;
            runtimeLayerElementCount = (int32_t)arrlen(layer->elements);
            for (uint32_t k = 0; k < (uint32_t)arrlen(layer->elements); k++) {
                RuntimeLayerElement *element = &layer->elements[k];
                if (element->type == RuntimeLayerElementType_Instance &&
                    element->instanceId == inst->instanceId) {
                    runtimeLayerHasInstance = 1;
                    break;
                }
            }
            break;
        }

        mainPrint(stdout, "sprite room: %s sprite=%s tpag=%d page=%d rect=%ux%u src=%u,%u target=%u,%u "
                  "origin=%d,%d instance=%.1f,%.1f blob=%u "
                  "visible=%u sequence=%u layer=%d drawEventTypes=%u drawableLayer=%d "
                  "drawableElement=%d runtimeLayer=%d layerVisible=%d layerElements=%d "
                  "layerHasInstance=%d imageIndex=%.2f scale=%.2fx%.2f nineSlice=%u\n",
                  objectName, sprite->name, (int)tpagIndex, (int)page,
                  (unsigned)item->sourceWidth, (unsigned)item->sourceHeight,
                  (unsigned)item->sourceX, (unsigned)item->sourceY,
                  (unsigned)item->targetX, (unsigned)item->targetY,
                  (int)sprite->originX, (int)sprite->originY,
                  (double)inst->x, (double)inst->y,
                  (unsigned)dw->txtr.textures[page].blobSize,
                  (unsigned)inst->visible, (unsigned)inst->sequenceControlled,
                  (int)inst->layer, (unsigned)drawEventCount,
                  (int)drawableLayerOrder, (int)drawableElementOrder,
                  (int)runtimeLayerIndex, (int)runtimeLayerVisible,
                  (int)runtimeLayerElementCount, (int)runtimeLayerHasInstance,
                  (double)inst->imageIndex, (double)inst->imageXscale,
                  (double)inst->imageYscale, (unsigned)sprite->nineSliceEnabled);
        dumpDrawEventChain(dw, inst->objectIndex);
    }
}

static void renderFrame(Runner *runner)
{
    const int32_t screenWidth = 256;
    const int32_t screenHeight = 192;
    int32_t gameWidth = (int32_t)runner->dataWin->gen8.defaultWindowWidth;
    int32_t gameHeight = (int32_t)runner->dataWin->gen8.defaultWindowHeight;

    if (gameWidth <= 0) gameWidth = (int32_t)runner->currentRoom->width;
    if (gameHeight <= 0) gameHeight = (int32_t)runner->currentRoom->height;

    Runner_beginFrame(runner, gameWidth, gameHeight,
                      screenWidth, screenHeight, screenWidth, screenHeight);
    Runner_drawPre(runner, screenWidth, screenHeight);
    Runner_drawViews(runner, gameWidth, gameHeight, false);
    runner->renderer->vtable->endFrameInit(runner->renderer);
    Runner_drawGUI(runner, screenWidth, screenHeight, screenWidth, screenHeight);
    Runner_drawPost(runner, screenWidth, screenHeight);
    runner->renderer->vtable->endFrameEnd(runner->renderer);
}

static void stop(void)
{
#ifdef ARM9
    mainPrint(stderr, "%s\n", sdLogStatus);
#endif
    mainPrint(stdout, "FIN (START pour quitter)\n");
#ifdef ARM9
    if (sdDebugLog != NULL) {
        FILE *log = sdDebugLog;
        sdDebugLog = NULL;
        fflush(log);
        platformLogSetFile(NULL);
        fclose(log);
    }
    while (pmMainLoop()) {
        swiWaitForVBlank();
        scanKeys();
        if (keysDown() & KEY_START) break;
    }
#endif
}

int main(int argc, char **argv)
{
    const char *path = "data.win";
#ifdef ARM9
    (void)argc; (void)argv;
    consoleDemoInit();
    consoleDebugInit(DebugDevice_CONSOLE);
    defaultExceptionHandler();
    if (fatInitDefault()) {
        FILE *debugLog = fopen("fat:/test2-debug.txt", "w");
        if (debugLog != NULL) {
            setvbuf(debugLog, NULL, _IOLBF, 0);
            sdDebugLog = debugLog;
            platformLogSetFile(debugLog);
            sdLogStatus = "SDLOG: ready";
            mainPrint(stdout, "SDLOG: ready\n");
        } else {
            sdLogStatus = "SDLOG: cannot create log file";
        }
    } else {
        sdLogStatus = "SDLOG: SD mount failed";
    }
    mainPrint(stderr, "%s\n", sdLogStatus);
    mainPrint(stdout, "Mode DSi : %s\n", isDSiMode() ? "oui" : "NON");
    /* Optionnel : ancienne methode, data.win integre dans la ROM. */
    (void)nitroFSInit(NULL);
    static const char *const dataPaths[] = {
        "fat:/undertale/data.win", "nitro:/data.win"
    };
    path = NULL;
    for (size_t i = 0; i < sizeof(dataPaths) / sizeof(dataPaths[0]); i++) {
        FILE *probe = fopen(dataPaths[i], "rb");
        if (probe != NULL) {
            fclose(probe);
            path = dataPaths[i];
            break;
        }
    }
    if (path == NULL) {
        mainPrint(stdout, "data.win introuvable.\n");
        mainPrint(stdout, "Mettez-le dans le dossier\n/undertale de la carte SD.\n");
        stop();
        return 1;
    }
    mainPrint(stdout, "Jeu : %s\n", path);
#else
    if (argc > 1) path = argv[1];
#endif
    FILE *f = fopen(path, "rb");
    if (!f) {
        mainPrint(stdout, "Introuvable : %s\n", path);
        stop();
        return 1;
    }
    fclose(f);

    DataWinParserOptions o;
    memset(&o, 0, sizeof o);
    o.parseGen8 = o.parseOptn = o.parseLang = o.parseExtn = true;
    o.parseSond = o.parseAgrp = o.parseSprt = o.parseBgnd = true;
    o.parsePath = o.parseScpt = o.parseGlob = o.parseShdr = true;
    o.parseFont = o.parseTmln = o.parseObjt = o.parseRoom = true;
    o.parseTpag = o.parseCode = o.parseVari = o.parseFunc = true;
    o.parseStrg = o.parseTxtr = o.parseAudo = true;
    o.skipLoadingPreciseMasksForNonPreciseSprites = true;
    o.lazyLoadRooms = o.lazyLoadTextures = o.lazyLoadAudio = true;
    o.loadType = DATAWINLOADTYPE_LOAD_PER_CHUNK;

    mainPrint(stdout, "1: lecture des donnees...\n");
    DataWin *dw = DataWin_parse(path, o);
    mem("   donnees");
    mainPrint(stdout, "   ressources: %u pages texture, %u entrees audio\n",
              (unsigned)dw->txtr.count, (unsigned)dw->audo.count);
    fflush(stdout);

    mainPrint(stdout, "2: creation de la VM...\n");
    VMContext *vm = VM_create(dw);
    mem("   VM");
    fflush(stdout);

    mainPrint(stdout, "3: creation du moteur...\n");
    Renderer *renderer = NoopRenderer_create();
#ifdef ARM9
    DsiIntroRenderer_install(renderer);
#endif
    Runner *runner = Runner_create(dw, vm, renderer,
                                   NoopFileSystem_create(),
#ifdef ARM9
                                   (AudioSystem *)DsiAudioSystem_create(), 1);
#else
                                   (AudioSystem *)NoopAudioSystem_create(), 1);
#endif
    mem("   moteur");
    fflush(stdout);

    mainPrint(stdout, "4: premiere salle...\n");
    mainPrint(stderr, "ROOM INIT START\n");
    Runner_initFirstRoom(runner);
    mainPrint(stderr, "ROOM INIT DONE\n");
    mem("   salle");
    fflush(stdout);

#ifdef ARM9
    mainPrint(stdout, "5: execution du jeu; A=Z, B=X, X=C, Start=Entree\n");
    uint32_t previousHeldKeys = 0;
    uint32_t frameCount = 0;
    uint64_t perfSumStep = 0, perfSumRoom = 0, perfSumDraw = 0;
    unsigned perfMax = 0, perfFrames = 0;
    bool showText = false;
    static char textGrid[24 * 32];
    while (pmMainLoop() && !runner->shouldExit) {
        RunnerKeyboard_beginFrame(runner->keyboard);
        scanKeys();
        uint32_t heldKeys = keysHeld();
        updateDsiKeyboard(runner->keyboard, heldKeys, previousHeldKeys);
        if (((heldKeys & ~previousHeldKeys) & (KEY_L | KEY_R)) != 0) {
            mainPrint(stderr, "touche L/R detectee (touches=%x)\n", (unsigned)heldKeys);
        }
        /* L (ou R) seul : bascule le miroir du texte. Ni l'un ni l'autre ne
         * sert au jeu. */
        if (((heldKeys & ~previousHeldKeys) & (KEY_L | KEY_R)) != 0) {
            showText = !showText;
            DsiIntroRenderer_setTextCapture(showText);
            consoleClear();
            if (!showText) printf("Texte masque (L ou R)\n");
        }
        previousHeldKeys = heldKeys;
        cpuStartTiming(0);
        uint32_t tStart = cpuGetTiming();
        Runner_step(runner);
        uint32_t tStep = cpuGetTiming();
        Runner_handlePendingRoomChange(runner);
        uint32_t tRoom = cpuGetTiming();
        swiWaitForVBlank();
        uint32_t tVbl = cpuGetTiming();
        renderFrame(runner);
        uint32_t tDraw = cpuGetTiming();
        unsigned us = timerTicks2usec(tDraw - tStart);
        /* Cadence : le jeu tourne a room_speed (30 i/s pour Undertale), pas a
         * 60 Hz. On attend des vblanks tant qu'il reste assez de temps. */
        {
            unsigned speed = runner->currentRoom != NULL ? runner->currentRoom->speed : 30;
            if (speed < 5 || speed > 60) speed = 30;
            unsigned target = 1000000u / speed;
            unsigned elapsed = us;
            while (elapsed + 8333u < target) {
                swiWaitForVBlank();
                elapsed = timerTicks2usec(cpuGetTiming() - tStart);
            }
        }
        (void)cpuEndTiming();
        frameCount++;
        if (showText && frameCount % 3 == 0) {
            DsiIntroRenderer_textGrid(textGrid, 24, 31);
            printf("\x1b[H");
            for (int row = 0; row < 24; row++) {
                printf("%s", textGrid + row * 32);
                if (row < 23) printf("\n");
            }
        }
        perfSumStep += timerTicks2usec(tStep - tStart);
        perfSumRoom += timerTicks2usec(tRoom - tStep);
        perfSumDraw += timerTicks2usec(tDraw - tVbl);
        if (us > perfMax) perfMax = us;
        perfFrames++;
        if (perfFrames >= 120) {
            if (!showText) {
                mainPrint(stdout, "moy/img: jeu %u dessin %u salle %u ms, max %u ms\n",
                          (unsigned)(perfSumStep / perfFrames / 1000),
                          (unsigned)(perfSumDraw / perfFrames / 1000),
                          (unsigned)(perfSumRoom / perfFrames / 1000),
                          (unsigned)(perfMax / 1000));
            }
            perfSumStep = perfSumRoom = perfSumDraw = 0;
            perfMax = 0;
            perfFrames = 0;
        }
        if (frameCount == 1 &&
            !DsiAudioSystem_start((DsiAudioSystem*)runner->audioSystem)) {
            mainPrint(stderr, "DSi audio initialization failed; audio unavailable\n");
        }
        if (!showText && (frameCount == 1 || frameCount % 300 == 0)) {
            struct mallinfo mi = mallinfo();
            mainPrint(stdout, "image %u: %u Ko, %u ms\n", (unsigned)frameCount,
                      (unsigned)(mi.uordblks / 1024), us / 1000);
            uint32_t ts[5];
            DsiIntroRenderer_textStats(ts);
            mainPrint(stdout, "  texte: %u appels, %u rejetes, %u lettres, %u sans glyphe, %u sans image\n",
                      (unsigned)ts[0], (unsigned)ts[1], (unsigned)ts[2],
                      (unsigned)ts[3], (unsigned)ts[4]);
            mainPrint(stdout, "  textures: %u hits, %u miss, %u vidages%s\n",
                      (unsigned)DsiTexPack_hits(), (unsigned)DsiTexPack_misses(),
                      (unsigned)DsiTexPack_flushes(),
                      DsiTexPack_isOpen() ? "" : " (PNG lent!)");
        }
        if (frameCount == 60) {
            dumpRoomSpritePages(runner);
            mainPrint(stderr, "INITIAL TEST COMPLETE\n");
            mainPrint(stdout, "Jeu toujours actif; Start pour quitter apres game_end\n");
        }
    }
#else
    mainPrint(stdout, "5: 60 images...\n");
    for (int i = 1; i <= 60 && !runner->shouldExit; i++) {
        RunnerKeyboard_beginFrame(runner->keyboard);
        Runner_step(runner);
        Runner_handlePendingRoomChange(runner);
        renderFrame(runner);
        if (i == 1 || i % 10 == 0) {
            struct mallinfo mi = mallinfo();
            mainPrint(stdout, "image %d: %u Ko, 0 ms\n", i,
                      (unsigned)(mi.uordblks / 1024));
        }
    }
    dumpRoomSpritePages(runner);
    mainPrint(stderr, "TEST COMPLETE\n");
    mainPrint(stdout, "REUSSI\n");
#endif
    stop();
    return 0;
}