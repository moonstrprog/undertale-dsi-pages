#ifndef DSI_INTRO_RENDERER_H
#define DSI_INTRO_RENDERER_H

#include "renderer.h"

#include <stdint.h>
void DsiIntroRenderer_install(Renderer* renderer);
/* Diagnostic texte : appels, rejetes, glyphes dessines, sans glyphe, sans texture. */
void DsiIntroRenderer_textStats(uint32_t out[5]);

#endif