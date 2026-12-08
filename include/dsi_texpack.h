#ifndef DSI_TEXPACK_H
#define DSI_TEXPACK_H

/*
 * Lecteur du fichier textures.bin (cree sur le PC du joueur par l'outil dstex
 * a partir de SON data.win). Evite de decompresser une page PNG entiere a
 * chaque changement de sprite.
 *
 * Format (little endian) :
 *   en-tete : "UTDS", version(u32)=1, nombre de TPAG (u32), reserve (u32)
 *   index   : par TPAG { offset u32 (0 = absent), largeur u16, hauteur u16 }
 *   donnees : pixels u16 (R5 | G5<<5 | B5<<10 | opaque<<15), ligne par ligne
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint16_t* base; /* premier pixel de la region */
    uint32_t stride;      /* ecart entre deux lignes, en pixels */
    uint32_t rw, rh;      /* taille stockee (peut etre reduite si la region est grande) */
} DsiTexRegion;

/* Ouvre le premier fichier qui existe dans paths. expectedCount doit egaler le
 * nombre de TPAG du data.win. bigSlot (stride*bigH pixels) sert aux grandes
 * regions, reduites a bigW x bigH. */
bool DsiTexPack_open(const char* const* paths, int pathCount,
                     uint32_t expectedCount,
                     uint16_t* bigSlot, uint32_t bigStride,
                     uint32_t bigW, uint32_t bigH,
                     size_t arenaBytes);
bool DsiTexPack_isOpen(void);

/* Region (sx,sy,sw,sh) en coordonnees de l'element TPAG. Le pointeur reste
 * valable jusqu'au prochain appel. */
bool DsiTexPack_getRegion(int32_t tpag, uint32_t sx, uint32_t sy,
                          uint32_t sw, uint32_t sh, DsiTexRegion* out);
void DsiTexPack_close(void);

/* Statistiques (diagnostic) */
uint32_t DsiTexPack_hits(void);
uint32_t DsiTexPack_misses(void);
uint32_t DsiTexPack_flushes(void);

#endif
