#ifndef DSI_INTRO_RENDERER_H
#define DSI_INTRO_RENDERER_H

#include "renderer.h"

#include <stdint.h>
#include <stdbool.h>
void DsiIntroRenderer_install(Renderer* renderer);
/* Diagnostic texte : appels, rejetes, glyphes dessines, sans glyphe, sans texture. */
void DsiIntroRenderer_textStats(uint32_t out[5]);

/* Miroir du texte du jeu pour l'ecran du bas (combinaison L+R). */
void DsiIntroRenderer_setTextCapture(bool on);
bool DsiIntroRenderer_textCapture(void);
void DsiIntroRenderer_textGrid(char* grid, int rows, int cols);

#endif