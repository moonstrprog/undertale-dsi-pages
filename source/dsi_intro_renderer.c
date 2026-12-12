#include "dsi_intro_renderer.h"

#ifdef ARM9

#include "log.h"
#include "miniz.h"
#include "text_utils.h"
#include "dsi_texpack.h"
#include <math.h>
#include <float.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <nds.h>

#define DSI_SCREEN_WIDTH 256
#define DSI_SCREEN_HEIGHT 192
#define BITMAP_STRIDE 256

typedef struct {
    int32_t surfaceWidth;
    int32_t surfaceHeight;
    int32_t framebufferWidth;
    int32_t framebufferHeight;
    int32_t viewX;
    int32_t viewY;
    int32_t viewWidth;
    int32_t viewHeight;
    int32_t portX;
    int32_t portY;
    int32_t portWidth;
    int32_t portHeight;
    int32_t backgroundId;
    uint32_t cacheWidth;
    uint32_t cacheHeight;
    int32_t cachedTpagIndex;
    int32_t failedTpagIndex;
    bool ready;
    bool packTried;
} DsiIntroRenderState;

typedef struct {
    const uint8_t* data;
    FILE* file;
    size_t fileOffset;
    size_t size;
    long filePosition;
} PngSource;

typedef struct {
    size_t cursor;
    uint32_t chunkRemaining;
    bool needsCrc;
} PngIdatReader;

static DsiIntroRenderState state;

static uint16_t* textureCachePixels(void)
{
    return (uint16_t*)((uint8_t*)BG_GFX + 0x20000);
}

static uint32_t readBigEndian32(const uint8_t* bytes)
{
    return ((uint32_t)bytes[0] << 24) |
           ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) |
           (uint32_t)bytes[3];
}

static int paethPredictor(int left, int above, int upperLeft)
{
    int estimate = left + above - upperLeft;
    int leftDistance = abs(estimate - left);
    int aboveDistance = abs(estimate - above);
    int upperLeftDistance = abs(estimate - upperLeft);

    if (leftDistance <= aboveDistance && leftDistance <= upperLeftDistance) return left;
    if (aboveDistance <= upperLeftDistance) return above;
    return upperLeft;
}

static bool pngSourceReadAt(PngSource* source, size_t offset,
                            void* destination, size_t size)
{
    if (offset > source->size || size > source->size - offset) return false;
    if (source->data != NULL) {
        memcpy(destination, source->data + offset, size);
        return true;
    }
    if (source->file == NULL || offset > (size_t)LONG_MAX ||
        source->fileOffset > (size_t)LONG_MAX - offset) return false;
    long absoluteOffset = (long)(source->fileOffset + offset);
    if (source->filePosition != absoluteOffset) {
        if (fseek(source->file, absoluteOffset, SEEK_SET) != 0) return false;
        source->filePosition = absoluteOffset;
    }
    size_t read = fread(destination, 1, size, source->file);
    source->filePosition += (long)read;
    return read == size;
}

static bool validatePng(PngSource* source,
                        uint32_t* width, uint32_t* height,
                        size_t* idatCursor, const char** failureReason)
{
    static const uint8_t signature[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    size_t cursor = sizeof(signature);
    size_t idatSize = 0;
    bool hasHeader = false;
    bool hasIdat = false;
    bool hasEnd = false;
    uint8_t header[8];

    uint8_t actualSignature[sizeof(signature)];
    if (source->size < sizeof(signature) ||
        !pngSourceReadAt(source, 0, actualSignature, sizeof(actualSignature)) ||
        memcmp(actualSignature, signature, sizeof(signature)) != 0) {
        *failureReason = "signature mismatch";
        return false;
    }

    while (cursor <= source->size && source->size - cursor >= 12) {
        if (!pngSourceReadAt(source, cursor, header, sizeof(header))) {
            *failureReason = "truncated PNG chunk header";
            return false;
        }
        uint32_t chunkLength = readBigEndian32(header);
        const uint8_t* chunkType = header + 4;

        if ((size_t)chunkLength > source->size - cursor - 12) {
            *failureReason = "chunk exceeds PNG blob";
            return false;
        }
        if (memcmp(chunkType, "IHDR", 4) == 0) {
            if (hasHeader || chunkLength != 13) {
                *failureReason = "invalid IHDR chunk";
                return false;
            }
            uint8_t headerData[13];
            if (!pngSourceReadAt(source, cursor + 8, headerData, sizeof(headerData))) {
                *failureReason = "truncated IHDR chunk";
                return false;
            }
            *width = readBigEndian32(headerData);
            *height = readBigEndian32(headerData + 4);
            if (headerData[8] != 8 || headerData[9] != 6 ||
                headerData[10] != 0 || headerData[11] != 0 || headerData[12] != 0) {
                *failureReason = "unsupported IHDR format";
                return false;
            }
            hasHeader = true;
        } else if (memcmp(chunkType, "IDAT", 4) == 0) {
            if (idatSize > UINT32_MAX - (size_t)chunkLength) {
                *failureReason = "IDAT data is too large";
                return false;
            }
            idatSize += chunkLength;
            hasIdat = true;
        } else if (memcmp(chunkType, "IEND", 4) == 0) {
            hasEnd = true;
            break;
        }

        cursor += (size_t)chunkLength + 12;
    }

    if (!hasHeader || !hasIdat || !hasEnd || idatSize == 0 || idatSize > UINT32_MAX) {
        *failureReason = "missing IHDR, IDAT, or IEND";
        return false;
    }

    *idatCursor = sizeof(signature);
    return true;
}

static bool supplyNextPngIdat(PngSource* source, PngIdatReader* reader,
                              mz_stream* stream, uint8_t* inputBuffer,
                              size_t inputBufferSize)
{
    while (true) {
        if (reader->chunkRemaining > 0) {
            size_t bytesToRead = reader->chunkRemaining;
            if (bytesToRead > inputBufferSize) bytesToRead = inputBufferSize;
            if (!pngSourceReadAt(source, reader->cursor, inputBuffer, bytesToRead)) return false;
            reader->cursor += bytesToRead;
            reader->chunkRemaining -= (uint32_t)bytesToRead;
            stream->next_in = inputBuffer;
            stream->avail_in = (unsigned int)bytesToRead;
            return true;
        }
        if (reader->needsCrc) {
            if (reader->cursor > source->size ||
                source->size - reader->cursor < 4) return false;
            reader->cursor += 4;
            reader->needsCrc = false;
        }
        if (reader->cursor > source->size || source->size - reader->cursor < 12) return false;

        uint8_t header[8];
        if (!pngSourceReadAt(source, reader->cursor, header, sizeof(header))) return false;
        uint32_t chunkLength = readBigEndian32(header);
        const uint8_t* chunkType = header + 4;
        if ((size_t)chunkLength > source->size - reader->cursor - 12) return false;
        reader->cursor += 8;

        if (memcmp(chunkType, "IDAT", 4) == 0) {
            reader->chunkRemaining = chunkLength;
            reader->needsCrc = true;
            continue;
        }

        if (memcmp(chunkType, "IEND", 4) == 0) return false;
        reader->cursor += (size_t)chunkLength + 4;
    }
}

static bool decodeTexturePageItem(Renderer* renderer, int32_t tpagIndex)
{
    DataWin* dw = renderer->dataWin;
    if (dw == NULL || tpagIndex < 0 || (uint32_t)tpagIndex >= dw->tpag.count ||
        dw->txtr.textures == NULL) {
        logWarn("DSi renderer: texture metadata is unavailable for TPAG %d\n", tpagIndex);
        return false;
    }

    TexturePageItem* item = &dw->tpag.items[tpagIndex];
    if (!item->present || item->texturePageId < 0 ||
        (uint32_t)item->texturePageId >= dw->txtr.count ||
        item->sourceWidth == 0 || item->sourceHeight == 0) {
        logWarn("DSi renderer: invalid texture-page item %d\n", tpagIndex);
        return false;
    }

    uint32_t texturePageId = (uint32_t)item->texturePageId;
    Texture* texture = &dw->txtr.textures[texturePageId];
    if (texture->blobSize == 0) {
        logWarn("DSi renderer: texture page %u could not be loaded\n", (unsigned)texturePageId);
        return false;
    }

    PngSource source = { 0 };
    bool freeTextureBlob = texture->blobData != NULL && !texture->mapped;
    long originalFilePosition = -1;
    if (texture->blobData != NULL) {
        source.data = texture->blobData;
        source.size = texture->blobSize;
    } else if (dw->mappedFile != NULL &&
               texture->blobOffset <= dw->fileSize &&
               texture->blobSize <= dw->fileSize - texture->blobOffset) {
        source.data = dw->mappedFile + texture->blobOffset;
        source.size = texture->blobSize;
    } else if (dw->lazyLoadFile != NULL) {
        originalFilePosition = ftell(dw->lazyLoadFile);
        if (originalFilePosition < 0) {
            logWarn("DSi renderer: could not read current data.win file position\n");
            return false;
        }
        source.file = dw->lazyLoadFile;
        source.fileOffset = texture->blobOffset;
        source.size = texture->blobSize;
        source.filePosition = originalFilePosition;
    } else {
        logWarn("DSi renderer: texture page %u has no readable data source\n",
                (unsigned)texturePageId);
        return false;
    }

    uint8_t* filteredRow = NULL;
    uint8_t* previousRow = NULL;
    uint8_t* currentRow = NULL;
    uint8_t inputBuffer[2048];
    bool inflaterInitialized = false;
    bool streamEnded = false;
    size_t idatCursor = 0;
    PngIdatReader idatReader = { 0 };
    mz_stream stream;
    memset(&stream, 0, sizeof(stream));

    uint32_t pngWidth = 0;
    uint32_t pngHeight = 0;
    const char* parseFailureReason = "unknown parser error";
    bool decoded = false;
    uint32_t cacheWidth = item->sourceWidth;
    uint32_t cacheHeight = item->sourceHeight;
    if (cacheWidth > DSI_SCREEN_WIDTH) cacheWidth = DSI_SCREEN_WIDTH;
    if (cacheHeight > DSI_SCREEN_HEIGHT) cacheHeight = DSI_SCREEN_HEIGHT;
    state.cacheWidth = cacheWidth;
    state.cacheHeight = cacheHeight;
    memset(textureCachePixels(), 0,
           DSI_SCREEN_WIDTH * DSI_SCREEN_HEIGHT * sizeof(uint16_t));

    if (!validatePng(&source,
                     &pngWidth, &pngHeight, &idatCursor, &parseFailureReason)) {
        uint8_t header[8] = { 0 };
        size_t headerSize = source.size < sizeof(header)
            ? source.size
            : sizeof(header);
        pngSourceReadAt(&source, 0, header, headerSize);
        logWarn("DSi renderer: invalid PNG page (%s, header=%02X%02X%02X%02X%02X%02X%02X%02X, size=%u)\n",
                parseFailureReason,
                (unsigned)header[0], (unsigned)header[1],
                (unsigned)header[2], (unsigned)header[3],
                (unsigned)header[4], (unsigned)header[5],
                (unsigned)header[6], (unsigned)header[7],
                (unsigned)texture->blobSize);
        goto cleanup;
    }
    idatReader.cursor = idatCursor;

    if (pngWidth == 0 || pngHeight == 0 || pngWidth > 4096 || pngHeight > 4096 ||
        (uint32_t)item->sourceX + item->sourceWidth > pngWidth ||
        (uint32_t)item->sourceY + item->sourceHeight > pngHeight) {
        logWarn("DSi renderer: TPAG %d is outside its PNG page\n", tpagIndex);
        goto cleanup;
    }

    size_t stride = (size_t)pngWidth * 4;
    size_t filteredRowSize = stride + 1;
    if (filteredRowSize > UINT_MAX) {
        logWarn("DSi renderer: PNG scanline is too large\n");
        goto cleanup;
    }

    filteredRow = (uint8_t*)malloc(filteredRowSize);
    previousRow = (uint8_t*)calloc(stride, 1);
    currentRow = (uint8_t*)malloc(stride);
    if (filteredRow == NULL || previousRow == NULL || currentRow == NULL) {
        logWarn("DSi renderer: not enough memory to decode PNG row\n");
        goto cleanup;
    }

    if (mz_inflateInit(&stream) != MZ_OK) {
        logWarn("DSi renderer: could not initialize PNG inflater\n");
        goto cleanup;
    }
    inflaterInitialized = true;

    for (uint32_t y = 0; y < pngHeight; y++) {
        stream.next_out = filteredRow;
        stream.avail_out = (unsigned int)filteredRowSize;
        while (stream.avail_out > 0) {
            if (stream.avail_in == 0 &&
                !supplyNextPngIdat(&source, &idatReader, &stream,
                                   inputBuffer, sizeof(inputBuffer))) {
                logWarn("DSi renderer: PNG IDAT data ended before all rows were decoded\n");
                goto cleanup;
            }
            unsigned int oldIn = stream.avail_in;
            unsigned int oldOut = stream.avail_out;
            int status = mz_inflate(&stream, MZ_NO_FLUSH);
            if (status == MZ_BUF_ERROR && stream.avail_in == 0) continue;
            if (status != MZ_OK && status != MZ_STREAM_END) {
                logWarn("DSi renderer: PNG inflate failed (%d)\n", status);
                goto cleanup;
            }
            if (status == MZ_STREAM_END) streamEnded = true;
            if (status == MZ_STREAM_END && stream.avail_out != 0) {
                logWarn("DSi renderer: PNG ended before all rows were decoded\n");
                goto cleanup;
            }
            if (oldIn == stream.avail_in && oldOut == stream.avail_out) {
                logWarn("DSi renderer: PNG inflater made no progress\n");
                goto cleanup;
            }
        }

        uint8_t filter = filteredRow[0];
        if (filter > 4) {
            logWarn("DSi renderer: unsupported PNG row filter %u\n", filter);
            goto cleanup;
        }

        for (size_t x = 0; x < stride; x++) {
            int left = x >= 4 ? currentRow[x - 4] : 0;
            int above = previousRow[x];
            int upperLeft = x >= 4 ? previousRow[x - 4] : 0;
            int predictor = 0;
            if (filter == 1) predictor = left;
            else if (filter == 2) predictor = above;
            else if (filter == 3) predictor = (left + above) / 2;
            else if (filter == 4) predictor = paethPredictor(left, above, upperLeft);
            currentRow[x] = (uint8_t)(filteredRow[x + 1] + predictor);
        }

        if (y >= item->sourceY && y < (uint32_t)item->sourceY + item->sourceHeight) {
            uint32_t targetY = y - item->sourceY;
            for (uint32_t outputY = 0; outputY < cacheHeight; outputY++) {
                if (targetY != outputY * item->sourceHeight / cacheHeight) continue;
                for (uint32_t x = 0; x < cacheWidth; x++) {
                    uint32_t sourceX = x * item->sourceWidth / cacheWidth;
                    size_t sourceOffset = ((size_t)item->sourceX + sourceX) * 4;
                    uint8_t red = currentRow[sourceOffset];
                    uint8_t green = currentRow[sourceOffset + 1];
                    uint8_t blue = currentRow[sourceOffset + 2];
                    uint8_t alpha = currentRow[sourceOffset + 3];
                    uint16_t pixel = (uint16_t)((red >> 3) |
                                                ((green >> 3) << 5) |
                                                ((blue >> 3) << 10));
                    if (alpha >= 128) pixel |= BIT(15);
                    textureCachePixels()[outputY * DSI_SCREEN_WIDTH + x] = pixel;
                }
            }
        }

        uint8_t* swap = previousRow;
        previousRow = currentRow;
        currentRow = swap;
    }

    if (!streamEnded) {
        uint8_t extraByte;
        stream.next_out = &extraByte;
        stream.avail_out = 1;
        while (true) {
            if (stream.avail_in == 0 &&
                !supplyNextPngIdat(&source, &idatReader, &stream,
                                   inputBuffer, sizeof(inputBuffer))) {
                logWarn("DSi renderer: PNG stream has invalid trailing data\n");
                goto cleanup;
            }
            unsigned int oldIn = stream.avail_in;
            unsigned int oldOut = stream.avail_out;
            int status = mz_inflate(&stream, MZ_NO_FLUSH);
            if (status == MZ_STREAM_END) {
                streamEnded = true;
                break;
            }
            if (status == MZ_BUF_ERROR && stream.avail_in == 0) continue;
            if (status != MZ_OK || stream.avail_out == 0) {
                logWarn("DSi renderer: PNG stream has invalid trailing data\n");
                goto cleanup;
            }
            if (oldIn == stream.avail_in && oldOut == stream.avail_out) {
                logWarn("DSi renderer: PNG inflater made no progress at end of stream\n");
                goto cleanup;
            }
        }
    }

    if (!streamEnded) {
        logWarn("DSi renderer: PNG stream did not terminate cleanly\n");
        goto cleanup;
    }

    decoded = true;
    logInfo("DSi renderer: decoded TPAG %d from texture page %u\n",
            tpagIndex, (unsigned)texturePageId);

cleanup:
    if (inflaterInitialized) mz_inflateEnd(&stream);
    free(filteredRow);
    free(previousRow);
    free(currentRow);
    if (originalFilePosition >= 0) {
        fseek(dw->lazyLoadFile, originalFilePosition, SEEK_SET);
    }
    if (freeTextureBlob) {
        free(texture->blobData);
        texture->blobData = NULL;
    }
    return decoded;
}

#define CAP_MAX 64
#define CAP_LEN 64
static struct {
    bool on;
    uint32_t count;
    struct { uint8_t col, row; char text[CAP_LEN]; } e[CAP_MAX];
} cap;

void DsiIntroRenderer_setTextCapture(bool on)
{
    cap.on = on;
    cap.count = 0;
}

bool DsiIntroRenderer_textCapture(void) { return cap.on; }

/* Remplit grille[rows][cols+1] (chaque ligne terminee par 0) avec le texte
 * dessine pendant la derniere image, a sa position relative a l'ecran. */
void DsiIntroRenderer_textGrid(char* grid, int rows, int cols)
{
    for (int r = 0; r < rows; r++) {
        memset(grid + (size_t)r * (cols + 1), ' ', (size_t)cols);
        grid[(size_t)r * (cols + 1) + cols] = 0;
    }
    for (uint32_t i = 0; i < cap.count; i++) {
        int r = cap.e[i].row, c = cap.e[i].col;
        if (r < 0 || r >= rows || c < 0) continue;
        for (const char* p = cap.e[i].text; *p && c < cols; p++, c++) {
            grid[(size_t)r * (cols + 1) + c] = *p;
        }
    }
}

static void captureLine(const char* s, int32_t len, float x, float y)
{
    if (!cap.on || cap.count >= CAP_MAX || len <= 0) return;
    if (state.surfaceWidth <= 0 || state.surfaceHeight <= 0) return;
    int col = (int)(x * 31.0f / (float)state.surfaceWidth + 0.5f);
    int row = (int)(y * 24.0f / (float)state.surfaceHeight + 0.5f);
    if (col < 0) col = 0;
    if (row < 0 || row > 23) return;
    uint32_t n = cap.count++;
    cap.e[n].col = (uint8_t)col;
    cap.e[n].row = (uint8_t)row;
    int32_t m = len < CAP_LEN - 1 ? len : CAP_LEN - 1;
    for (int32_t k = 0; k < m; k++) {
        unsigned char ch = (unsigned char)s[k];
        cap.e[n].text[k] = (ch >= 32 && ch < 127) ? (char)ch : '?';
    }
    cap.e[n].text[m] = 0;
}

static void dsiBeginFrame(Renderer* renderer, int32_t gameW, int32_t gameH,
                          int32_t windowW, int32_t windowH)
{
    (void)renderer;
    (void)windowW;
    (void)windowH;
    state.surfaceWidth = gameW;
    state.surfaceHeight = gameH;
    state.framebufferWidth = DSI_SCREEN_WIDTH;
    state.framebufferHeight = DSI_SCREEN_HEIGHT;
    state.viewX = 0;
    state.viewY = 0;
    state.viewWidth = gameW;
    state.viewHeight = gameH;
    state.portX = 0;
    state.portY = 0;
    state.portWidth = gameW;
    state.portHeight = gameH;
    cap.count = 0;
}

static void dsiClearScreen(Renderer* renderer, uint32_t color, float alpha)
{
    (void)renderer;
    (void)alpha;
    uint16_t* display = bgGetGfxPtr(state.backgroundId);
    uint16_t pixel = (uint16_t)(((color & 0xFF) >> 3) |
                                (((color >> 8) & 0xFF) >> 3 << 5) |
                                (((color >> 16) & 0xFF) >> 3 << 10) |
                                BIT(15));
    dmaFillHalfWords(pixel, display,
                     (uint32_t)DSI_SCREEN_HEIGHT * BITMAP_STRIDE * sizeof(uint16_t));
}

static void dsiBeginView(Renderer* renderer, int32_t viewX, int32_t viewY,
                         int32_t viewW, int32_t viewH,
                         int32_t portX, int32_t portY, int32_t portW, int32_t portH,
                         float viewAngle)
{
    (void)renderer;
    (void)viewAngle;
    state.viewX = viewX;
    state.viewY = viewY;
    state.viewWidth = viewW;
    state.viewHeight = viewH;
    state.portX = portX;
    state.portY = portY;
    state.portWidth = portW;
    state.portHeight = portH;
}

static uint16_t blendPixel(uint16_t source, uint16_t destination, float alpha)
{
    if (alpha >= 1.0f) return source;
    if (alpha <= 0.0f) return destination;

    unsigned int sourceRed = source & 31;
    unsigned int sourceGreen = (source >> 5) & 31;
    unsigned int sourceBlue = (source >> 10) & 31;
    unsigned int destRed = destination & 31;
    unsigned int destGreen = (destination >> 5) & 31;
    unsigned int destBlue = (destination >> 10) & 31;

    unsigned int red = (unsigned int)(sourceRed * alpha + destRed * (1.0f - alpha));
    unsigned int green = (unsigned int)(sourceGreen * alpha + destGreen * (1.0f - alpha));
    unsigned int blue = (unsigned int)(sourceBlue * alpha + destBlue * (1.0f - alpha));
    return (uint16_t)(red | (green << 5) | (blue << 10) | BIT(15));
}

static uint16_t tintPixel(uint16_t pixel, uint32_t color)
{
    unsigned int red = (pixel & 31) * (color & 0xFF) / 255;
    unsigned int green = ((pixel >> 5) & 31) * ((color >> 8) & 0xFF) / 255;
    unsigned int blue = ((pixel >> 10) & 31) * ((color >> 16) & 0xFF) / 255;
    return (uint16_t)(red | (green << 5) | (blue << 10) | BIT(15));
}

static uint16_t colorToPixel(uint32_t color)
{
    return (uint16_t)(((color & 0xFF) >> 3) |
                      ((((color >> 8) & 0xFF) >> 3) << 5) |
                      ((((color >> 16) & 0xFF) >> 3) << 10) |
                      BIT(15));
}

static uint32_t interpolateColor(uint32_t a, uint32_t b, float t)
{
    if (t <= 0.0f) return a;
    if (t >= 1.0f) return b;
    uint32_t result = 0;
    for (unsigned int shift = 0; shift <= 16; shift += 8) {
        float av = (float)((a >> shift) & 0xFF);
        float bv = (float)((b >> shift) & 0xFF);
        uint32_t component = (uint32_t)(av + (bv - av) * t);
        result |= component << shift;
    }
    return result;
}

static bool worldToScreen(float x, float y, float* screenX, float* screenY)
{
    if (state.viewWidth <= 0 || state.viewHeight <= 0 ||
        state.surfaceWidth <= 0 || state.surfaceHeight <= 0) return false;
    float viewScaleX = (float)state.portWidth / (float)state.viewWidth;
    float viewScaleY = (float)state.portHeight / (float)state.viewHeight;
    float outputScaleX = (float)state.framebufferWidth / (float)state.surfaceWidth;
    float outputScaleY = (float)state.framebufferHeight / (float)state.surfaceHeight;
    *screenX = ((float)state.portX + (x - state.viewX) * viewScaleX) * outputScaleX;
    *screenY = ((float)state.portY + (y - state.viewY) * viewScaleY) * outputScaleY;
    return isfinite(*screenX) && isfinite(*screenY);
}

static void drawScreenPixel(int32_t x, int32_t y, uint32_t color, float alpha)
{
    if (x < 0 || x >= DSI_SCREEN_WIDTH || y < 0 || y >= DSI_SCREEN_HEIGHT ||
        alpha <= 0.0f) return;
    uint16_t* display = bgGetGfxPtr(state.backgroundId);
    size_t index = (size_t)y * BITMAP_STRIDE + x;
    display[index] = blendPixel(colorToPixel(color), display[index], alpha);
}

static void dsiDrawRectangleColor(Renderer* renderer,
                                  float x1, float y1, float x2, float y2,
                                  uint32_t color1, uint32_t color2,
                                  uint32_t color3, uint32_t color4,
                                  float alpha, bool outline)
{
    (void)renderer;
    float sx1, sy1, sx2, sy2;
    if (!worldToScreen(x1, y1, &sx1, &sy1) ||
        !worldToScreen(x2, y2, &sx2, &sy2)) return;
    bool flipX = sx2 < sx1;
    bool flipY = sy2 < sy1;
    float left = fminf(sx1, sx2);
    float right = fmaxf(sx1, sx2);
    float top = fminf(sy1, sy2);
    float bottom = fmaxf(sy1, sy2);
    if (right <= 0.0f || bottom <= 0.0f ||
        left >= DSI_SCREEN_WIDTH || top >= DSI_SCREEN_HEIGHT) return;
    int32_t x0 = (int32_t)floorf(fmaxf(left, 0.0f));
    int32_t y0 = (int32_t)floorf(fmaxf(top, 0.0f));
    int32_t xEnd = (int32_t)ceilf(fminf(right, DSI_SCREEN_WIDTH));
    int32_t yEnd = (int32_t)ceilf(fminf(bottom, DSI_SCREEN_HEIGHT));
    float width = right - left;
    float height = bottom - top;
    for (int32_t py = y0; py < yEnd; py++) {
        float v = height > 0.0f ? ((float)py + 0.5f - top) / height : 0.0f;
        if (flipY) v = 1.0f - v;
        for (int32_t px = x0; px < xEnd; px++) {
            if (outline && px != x0 && px != xEnd - 1 &&
                py != y0 && py != yEnd - 1) continue;
            float u = width > 0.0f ? ((float)px + 0.5f - left) / width : 0.0f;
            if (flipX) u = 1.0f - u;
            uint32_t topColor = interpolateColor(color1, color2, u);
            uint32_t bottomColor = interpolateColor(color4, color3, u);
            drawScreenPixel(px, py, interpolateColor(topColor, bottomColor, v), alpha);
        }
    }
}

static void dsiDrawRectangle(Renderer* renderer, float x1, float y1,
                             float x2, float y2, uint32_t color,
                             float alpha, bool outline)
{
    dsiDrawRectangleColor(renderer, x1, y1, x2, y2,
                          color, color, color, color, alpha, outline);
}

static void dsiDrawLineColor(Renderer* renderer,
                             float x1, float y1, float x2, float y2,
                             float width, uint32_t color1, uint32_t color2,
                             float alpha)
{
    (void)renderer;
    float x0, y0, xEnd, yEnd;
    if (!worldToScreen(x1, y1, &x0, &y0) ||
        !worldToScreen(x2, y2, &xEnd, &yEnd) || alpha <= 0.0f) return;
    float dx = xEnd - x0;
    float dy = yEnd - y0;
    float lengthSquared = dx * dx + dy * dy;
    float viewScaleX = (float)state.portWidth / (float)state.viewWidth *
                       (float)state.framebufferWidth / (float)state.surfaceWidth;
    float viewScaleY = (float)state.portHeight / (float)state.viewHeight *
                       (float)state.framebufferHeight / (float)state.surfaceHeight;
    float pixelWidth = width * (fabsf(viewScaleX) + fabsf(viewScaleY)) * 0.5f;
    if (!isfinite(pixelWidth)) return;
    if (pixelWidth < 1.0f) pixelWidth = 1.0f;
    float radius = pixelWidth * 0.5f;
    int32_t left = (int32_t)floorf(fmaxf(fminf(x0, xEnd) - radius, 0.0f));
    int32_t top = (int32_t)floorf(fmaxf(fminf(y0, yEnd) - radius, 0.0f));
    int32_t right = (int32_t)ceilf(fminf(fmaxf(x0, xEnd) + radius, DSI_SCREEN_WIDTH));
    int32_t bottom = (int32_t)ceilf(fminf(fmaxf(y0, yEnd) + radius, DSI_SCREEN_HEIGHT));

    for (int32_t py = top; py < bottom; py++) {
        for (int32_t px = left; px < right; px++) {
            float t = lengthSquared > 0.0f
                ? (((float)px + 0.5f - x0) * dx + ((float)py + 0.5f - y0) * dy) /
                  lengthSquared
                : 0.0f;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            float nearestX = x0 + t * dx;
            float nearestY = y0 + t * dy;
            float distX = (float)px + 0.5f - nearestX;
            float distY = (float)py + 0.5f - nearestY;
            if (distX * distX + distY * distY <= radius * radius) {
                drawScreenPixel(px, py, interpolateColor(color1, color2, t), alpha);
            }
        }
    }
}

static void dsiDrawLine(Renderer* renderer, float x1, float y1,
                        float x2, float y2, float width,
                        uint32_t color, float alpha)
{
    dsiDrawLineColor(renderer, x1, y1, x2, y2, width, color, color, alpha);
}

static float edgeFunction(float ax, float ay, float bx, float by, float px, float py)
{
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

static void dsiDrawTriangle(Renderer* renderer,
                            float x1, float y1, float x2, float y2,
                            float x3, float y3, uint32_t color1,
                            uint32_t color2, uint32_t color3,
                            float alpha, bool outline)
{
    (void)renderer;
    float ax, ay, bx, by, cx, cy;
    if (!worldToScreen(x1, y1, &ax, &ay) ||
        !worldToScreen(x2, y2, &bx, &by) ||
        !worldToScreen(x3, y3, &cx, &cy)) return;
    if (outline) {
        dsiDrawLineColor(renderer, x1, y1, x2, y2, 1.0f, color1, color2, alpha);
        dsiDrawLineColor(renderer, x2, y2, x3, y3, 1.0f, color2, color3, alpha);
        dsiDrawLineColor(renderer, x3, y3, x1, y1, 1.0f, color3, color1, alpha);
        return;
    }

    float area = edgeFunction(ax, ay, bx, by, cx, cy);
    if (area == 0.0f || !isfinite(area)) return;
    float minX = fminf(ax, fminf(bx, cx));
    float maxX = fmaxf(ax, fmaxf(bx, cx));
    float minY = fminf(ay, fminf(by, cy));
    float maxY = fmaxf(ay, fmaxf(by, cy));
    if (maxX <= 0.0f || maxY <= 0.0f ||
        minX >= DSI_SCREEN_WIDTH || minY >= DSI_SCREEN_HEIGHT) return;
    int32_t left = (int32_t)floorf(fmaxf(minX, 0.0f));
    int32_t top = (int32_t)floorf(fmaxf(minY, 0.0f));
    int32_t right = (int32_t)ceilf(fminf(maxX, DSI_SCREEN_WIDTH));
    int32_t bottom = (int32_t)ceilf(fminf(maxY, DSI_SCREEN_HEIGHT));
    for (int32_t py = top; py < bottom; py++) {
        for (int32_t px = left; px < right; px++) {
            float sampleX = (float)px + 0.5f;
            float sampleY = (float)py + 0.5f;
            float wa = edgeFunction(bx, by, cx, cy, sampleX, sampleY) / area;
            float wb = edgeFunction(cx, cy, ax, ay, sampleX, sampleY) / area;
            float wc = 1.0f - wa - wb;
            if (wa < 0.0f || wb < 0.0f || wc < 0.0f) continue;
            uint32_t color = interpolateColor(
                interpolateColor(color1, color2, wb / (wa + wb + 0.000001f)),
                color3, wc);
            drawScreenPixel(px, py, color, alpha);
        }
    }
}

static bool ensureTexturePageItemCache(Renderer* renderer, int32_t tpagIndex)
{
    if (renderer->dataWin == NULL || tpagIndex < 0 ||
        (uint32_t)tpagIndex >= renderer->dataWin->tpag.count) return false;
    if (state.cachedTpagIndex == tpagIndex) return true;
    if (state.failedTpagIndex == tpagIndex) return false;

    state.cachedTpagIndex = -1;
    if (!decodeTexturePageItem(renderer, tpagIndex)) {
        state.failedTpagIndex = tpagIndex;
        return false;
    }

    state.cachedTpagIndex = tpagIndex;
    state.failedTpagIndex = -1;
    return true;
}

#ifndef DSI_TEXPACK_ARENA_BYTES
#define DSI_TEXPACK_ARENA_BYTES (384u * 1024u)
#endif

static void tryOpenTexturePack(Renderer* renderer)
{
    static const char* const paths[] = { "nitro:/textures.bin", "fat:/undertale/textures.bin" };
    state.packTried = true;
    if (renderer->dataWin == NULL) return;
    if (DsiTexPack_open(paths, 2, renderer->dataWin->tpag.count,
                        textureCachePixels(), DSI_SCREEN_WIDTH,
                        DSI_SCREEN_WIDTH, DSI_SCREEN_HEIGHT,
                        DSI_TEXPACK_ARENA_BYTES)) {
        logInfo("DSi renderer: textures.bin ouvert (%u images)\n",
                (unsigned)renderer->dataWin->tpag.count);
    } else {
        logWarn("DSi renderer: textures.bin absent ou different du data.win; "
                "decodage PNG lent utilise a la place\n");
    }
}

/* Region (sx,sy,sw,sh) d'un element TPAG, en pixels pretes a copier. */
static bool acquireRegion(Renderer* renderer, int32_t tpagIndex,
                          uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh,
                          DsiTexRegion* region)
{
    if (renderer->dataWin == NULL || tpagIndex < 0 ||
        (uint32_t)tpagIndex >= renderer->dataWin->tpag.count) return false;
    if (!state.packTried) tryOpenTexturePack(renderer);
    if (DsiTexPack_isOpen()) {
        return DsiTexPack_getRegion(tpagIndex, sx, sy, sw, sh, region);
    }

    /* Secours : decodage PNG de la page (tres lent). */
    if (!ensureTexturePageItemCache(renderer, tpagIndex)) return false;
    const TexturePageItem* item = &renderer->dataWin->tpag.items[tpagIndex];
    if (item->sourceWidth == 0 || item->sourceHeight == 0 ||
        state.cacheWidth == 0 || state.cacheHeight == 0) return false;
    uint32_t x0 = sx * state.cacheWidth / item->sourceWidth;
    uint32_t y0 = sy * state.cacheHeight / item->sourceHeight;
    uint32_t rw = sw * state.cacheWidth / item->sourceWidth;
    uint32_t rh = sh * state.cacheHeight / item->sourceHeight;
    if (rw == 0) rw = 1;
    if (rh == 0) rh = 1;
    if (x0 + rw > state.cacheWidth) { x0 = state.cacheWidth - rw; }
    if (y0 + rh > state.cacheHeight) { y0 = state.cacheHeight - rh; }
    region->base = textureCachePixels() + (size_t)y0 * DSI_SCREEN_WIDTH + x0;
    region->stride = DSI_SCREEN_WIDTH;
    region->rw = rw;
    region->rh = rh;
    return true;
}

static uint16_t blendPixelFixed(uint16_t source, uint16_t destination, int32_t alpha256)
{
    int32_t inverse = 256 - alpha256;
    int32_t red = ((source & 31) * alpha256 + (destination & 31) * inverse) >> 8;
    int32_t green = (((source >> 5) & 31) * alpha256 + ((destination >> 5) & 31) * inverse) >> 8;
    int32_t blue = (((source >> 10) & 31) * alpha256 + ((destination >> 10) & 31) * inverse) >> 8;
    return (uint16_t)(red | (green << 5) | (blue << 10) | BIT(15));
}

static void dsiDrawSpriteRegion(Renderer* renderer, int32_t tpagIndex,
                                float sourceX, float sourceY, float sourceWidth, float sourceHeight,
                                float x, float y, float originX, float originY,
                                float xscale, float yscale, float angleDeg,
                                float pivotX, float pivotY, bool includeTrimOffset,
                                uint32_t color, float alpha)
{
    if (renderer->dataWin == NULL || tpagIndex < 0 ||
        (uint32_t)tpagIndex >= renderer->dataWin->tpag.count) return;
    if (state.viewWidth <= 0 || state.viewHeight <= 0 ||
        state.surfaceWidth <= 0 || state.surfaceHeight <= 0 ||
        xscale == 0.0f || yscale == 0.0f || alpha <= 0.0f ||
        sourceWidth <= 0.0f || sourceHeight <= 0.0f) return;

    TexturePageItem* item = &renderer->dataWin->tpag.items[tpagIndex];
    if (sourceX < 0.0f || sourceY < 0.0f ||
        sourceX + sourceWidth > item->sourceWidth ||
        sourceY + sourceHeight > item->sourceHeight) return;

    float viewScaleX = (float)state.portWidth / (float)state.viewWidth;
    float viewScaleY = (float)state.portHeight / (float)state.viewHeight;
    float outputScaleX = (float)state.framebufferWidth / (float)state.surfaceWidth;
    float outputScaleY = (float)state.framebufferHeight / (float)state.surfaceHeight;
    float left = x - originX * xscale;
    float top = y - originY * yscale;
    if (includeTrimOffset) {
        left += item->targetX * xscale;
        top += item->targetY * yscale;
    }
    float worldWidth = sourceWidth * fabsf(xscale);
    float worldHeight = sourceHeight * fabsf(yscale);
    if (!isfinite(left) || !isfinite(top) ||
        !isfinite(worldWidth) || !isfinite(worldHeight) ||
        worldWidth <= 0.0f || worldHeight <= 0.0f ||
        viewScaleX == 0.0f || viewScaleY == 0.0f ||
        outputScaleX == 0.0f || outputScaleY == 0.0f) return;

    float radians = angleDeg * 0.01745329251994329577f;
    float cosine = cosf(radians);
    float sine = sinf(radians);
    float cornerX[4] = { left, left + worldWidth, left + worldWidth, left };
    float cornerY[4] = { top, top, top + worldHeight, top + worldHeight };
    float minX = FLT_MAX;
    float minY = FLT_MAX;
    float maxX = -FLT_MAX;
    float maxY = -FLT_MAX;
    for (int i = 0; i < 4; i++) {
        float offsetX = cornerX[i] - pivotX;
        float offsetY = cornerY[i] - pivotY;
        float rotatedX = pivotX + offsetX * cosine + offsetY * sine;
        float rotatedY = pivotY - offsetX * sine + offsetY * cosine;
        float screenX = ((float)state.portX +
                         (rotatedX - state.viewX) * viewScaleX) * outputScaleX;
        float screenY = ((float)state.portY +
                         (rotatedY - state.viewY) * viewScaleY) * outputScaleY;
        if (!isfinite(screenX) || !isfinite(screenY)) return;
        if (screenX < minX) minX = screenX;
        if (screenX > maxX) maxX = screenX;
        if (screenY < minY) minY = screenY;
        if (screenY > maxY) maxY = screenY;
    }

    if (maxX <= 0.0f || maxY <= 0.0f ||
        minX >= DSI_SCREEN_WIDTH || minY >= DSI_SCREEN_HEIGHT) return;
    int32_t x0 = (int32_t)floorf(fmaxf(minX, 0.0f));
    int32_t y0 = (int32_t)floorf(fmaxf(minY, 0.0f));
    int32_t x1 = (int32_t)ceilf(fminf(maxX, DSI_SCREEN_WIDTH));
    int32_t y1 = (int32_t)ceilf(fminf(maxY, DSI_SCREEN_HEIGHT));
    if (x0 >= x1 || y0 >= y1) return;

    /* On ne charge la texture que si le sprite est visible a l'ecran. */
    uint32_t regionSx = (uint32_t)sourceX;
    uint32_t regionSy = (uint32_t)sourceY;
    uint32_t regionSw = (uint32_t)(sourceWidth + 0.5f);
    uint32_t regionSh = (uint32_t)(sourceHeight + 0.5f);
    if (regionSx + regionSw > item->sourceWidth) regionSw = item->sourceWidth - regionSx;
    if (regionSy + regionSh > item->sourceHeight) regionSh = item->sourceHeight - regionSy;
    if (regionSw == 0 || regionSh == 0) return;
    DsiTexRegion region;
    if (!acquireRegion(renderer, tpagIndex, regionSx, regionSy, regionSw, regionSh, &region)) return;

    uint16_t* display = bgGetGfxPtr(state.backgroundId);
    const bool sameWidth = region.rw == regionSw;
    const bool sameHeight = region.rh == regionSh;
    const uint32_t scaleToCacheX = sameWidth ? 0 : (uint32_t)(((uint64_t)region.rw << 16) / regionSw) + 1u;
    const uint32_t scaleToCacheY = sameHeight ? 0 : (uint32_t)(((uint64_t)region.rh << 16) / regionSh) + 1u;

    if (angleDeg == 0.0f) {
        /* Voie rapide : pas de rotation, tout en entiers 16.16 par pixel. */
        const float spanX = (float)regionSw * 65536.0f;
        const float spanY = (float)regionSh * 65536.0f;
        const float ax = 1.0f / (outputScaleX * viewScaleX * worldWidth);
        const float ay = 1.0f / (outputScaleY * viewScaleY * worldHeight);
        const float bx = (((0.5f / outputScaleX) - (float)state.portX) / viewScaleX +
                          (float)state.viewX - left) / worldWidth;
        const float by = (((0.5f / outputScaleY) - (float)state.portY) / viewScaleY +
                          (float)state.viewY - top) / worldHeight;
        const int32_t stepX = (int32_t)floorf(ax * spanX + 0.5f);
        const int32_t stepY = (int32_t)floorf(ay * spanY + 0.5f);
        const int32_t startX = (int32_t)floorf((bx + ax * (float)x0) * spanX);
        const int32_t startY = (int32_t)floorf((by + ay * (float)y0) * spanY);
        const uint32_t limitX = regionSw << 16;
        const uint32_t limitY = regionSh << 16;
        const bool flipX = xscale < 0.0f;
        const bool flipY = yscale < 0.0f;
        const bool tinted = (color & 0xFFFFFFu) != 0xFFFFFFu;
        const int32_t alpha256 = alpha >= 1.0f ? 256 : (int32_t)(alpha * 256.0f + 0.5f);

        for (int32_t dy = y0; dy < y1; dy++) {
            int32_t posY = startY + (dy - y0) * stepY;
            if ((uint32_t)posY >= limitY) continue;
            uint32_t regionY = flipY ? ((limitY - 1u - (uint32_t)posY) >> 16)
                                     : ((uint32_t)posY >> 16);
            if (regionY >= regionSh) regionY = regionSh - 1;
            uint32_t cacheY = sameHeight ? regionY : ((regionY * scaleToCacheY) >> 16);
            if (cacheY >= region.rh) cacheY = region.rh - 1;
            const uint16_t* sourceRow = region.base + (size_t)cacheY * region.stride;
            uint16_t* destinationRow = display + (size_t)dy * BITMAP_STRIDE;

            int32_t posX = startX;
            for (int32_t dx = x0; dx < x1; dx++, posX += stepX) {
                if ((uint32_t)posX >= limitX) continue;
                uint32_t regionX = flipX ? ((limitX - 1u - (uint32_t)posX) >> 16)
                                         : ((uint32_t)posX >> 16);
                if (regionX >= regionSw) regionX = regionSw - 1;
                uint32_t cacheX = sameWidth ? regionX : ((regionX * scaleToCacheX) >> 16);
                if (cacheX >= region.rw) cacheX = region.rw - 1;
                uint16_t pixel = sourceRow[cacheX];
                if ((pixel & BIT(15)) == 0) continue;
                if (tinted) pixel = tintPixel(pixel, color);
                destinationRow[dx] = alpha256 >= 256
                    ? pixel
                    : blendPixelFixed(pixel, destinationRow[dx], alpha256);
            }
        }
        return;
    }

    for (int32_t dy = y0; dy < y1; dy++) {
        for (int32_t dx = x0; dx < x1; dx++) {
            float worldX = state.viewX +
                (((float)dx + 0.5f) / outputScaleX - state.portX) / viewScaleX;
            float worldY = state.viewY +
                (((float)dy + 0.5f) / outputScaleY - state.portY) / viewScaleY;
            float offsetX = worldX - pivotX;
            float offsetY = worldY - pivotY;
            float unrotatedX = pivotX + offsetX * cosine - offsetY * sine;
            float unrotatedY = pivotY + offsetX * sine + offsetY * cosine;
            float fractionX = (unrotatedX - left) / worldWidth;
            float fractionY = (unrotatedY - top) / worldHeight;
            if (fractionX < 0.0f || fractionX >= 1.0f ||
                fractionY < 0.0f || fractionY >= 1.0f) continue;
            if (xscale < 0.0f) fractionX = 1.0f - fractionX;
            if (yscale < 0.0f) fractionY = 1.0f - fractionY;
            uint32_t regionX = (uint32_t)(fractionX * (float)regionSw);
            uint32_t regionY = (uint32_t)(fractionY * (float)regionSh);
            if (regionX >= regionSw) regionX = regionSw - 1;
            if (regionY >= regionSh) regionY = regionSh - 1;
            uint32_t cacheX = sameWidth ? regionX : ((regionX * scaleToCacheX) >> 16);
            uint32_t cacheY = sameHeight ? regionY : ((regionY * scaleToCacheY) >> 16);
            if (cacheX >= region.rw) cacheX = region.rw - 1;
            if (cacheY >= region.rh) cacheY = region.rh - 1;

            uint16_t pixel = region.base[(size_t)cacheY * region.stride + cacheX];
            if ((pixel & BIT(15)) == 0) continue;
            pixel = tintPixel(pixel, color);
            size_t destinationIndex = (size_t)dy * BITMAP_STRIDE + dx;
            display[destinationIndex] = blendPixel(pixel, display[destinationIndex], alpha);
        }
    }
}

static void dsiDrawSprite(Renderer* renderer, int32_t tpagIndex, float x, float y,
                          float originX, float originY, float xscale, float yscale,
                          float angleDeg, uint32_t color, float alpha)
{
    if (renderer->dataWin == NULL || tpagIndex < 0 ||
        (uint32_t)tpagIndex >= renderer->dataWin->tpag.count) return;
    TexturePageItem* item = &renderer->dataWin->tpag.items[tpagIndex];
    dsiDrawSpriteRegion(renderer, tpagIndex, 0.0f, 0.0f,
                        (float)item->sourceWidth, (float)item->sourceHeight,
                        x, y, originX, originY, xscale, yscale, angleDeg,
                        x, y, true, color, alpha);
}

static void dsiDrawSpritePart(Renderer* renderer, int32_t tpagIndex,
                              float srcOffX, float srcOffY, float srcW, float srcH,
                              float x, float y, float xscale, float yscale,
                              float angleDeg, float pivotX, float pivotY,
                              uint32_t color, float alpha)
{
    dsiDrawSpriteRegion(renderer, tpagIndex, srcOffX, srcOffY, srcW, srcH,
                        x, y, 0.0f, 0.0f, xscale, yscale, angleDeg,
                        pivotX, pivotY, false, color, alpha);
}

static void dsiDrawSpritePartColor(Renderer* renderer, int32_t tpagIndex,
                                   float srcOffX, float srcOffY, float srcW, float srcH,
                                   float x, float y, float xscale, float yscale,
                                   float angleDeg, float pivotX, float pivotY,
                                   uint32_t color1, uint32_t color2,
                                   uint32_t color3, uint32_t color4, float alpha)
{
    (void)color2;
    (void)color3;
    (void)color4;
    dsiDrawSpritePart(renderer, tpagIndex, srcOffX, srcOffY, srcW, srcH,
                      x, y, xscale, yscale, angleDeg, pivotX, pivotY, color1, alpha);
}

static void dsiDrawSpriteTiled(Renderer* renderer, int32_t tpagIndex,
                               float originX, float originY, float x, float y,
                               float xscale, float yscale, bool tileX, bool tileY,
                               float roomW, float roomH, uint32_t color, float alpha)
{
    if (renderer->dataWin == NULL || tpagIndex < 0 ||
        (uint32_t)tpagIndex >= renderer->dataWin->tpag.count) return;
    TexturePageItem* item = &renderer->dataWin->tpag.items[tpagIndex];
    if (item->boundingWidth == 0 || item->boundingHeight == 0 ||
        xscale == 0.0f || yscale == 0.0f) return;
    DsiTexRegion probe;
    if (!acquireRegion(renderer, tpagIndex, 0, 0, item->sourceWidth, item->sourceHeight, &probe)) return;

    float tileWidth = (float)item->boundingWidth * fabsf(xscale);
    float tileHeight = (float)item->boundingHeight * fabsf(yscale);
    if (!isfinite(tileWidth) || !isfinite(tileHeight) ||
        tileWidth <= 0.0f || tileHeight <= 0.0f) return;

    float startX = x;
    float startY = y;
    if (tileX) {
        startX = fmodf(startX, tileWidth);
        if (startX > 0.0f) startX -= tileWidth;
    }
    if (tileY) {
        startY = fmodf(startY, tileHeight);
        if (startY > 0.0f) startY -= tileHeight;
    }

    for (int32_t row = 0; row < 128; row++) {
        float drawY = startY + row * tileHeight;
        if (row > 0 && (!tileY || drawY >= roomH)) break;
        for (int32_t column = 0; column < 128; column++) {
            float drawX = startX + column * tileWidth;
            if (column > 0 && (!tileX || drawX >= roomW)) break;
            dsiDrawSpriteRegion(renderer, tpagIndex, 0.0f, 0.0f,
                                (float)item->sourceWidth, (float)item->sourceHeight,
                                drawX, drawY, originX, originY, xscale, yscale, 0.0f,
                                drawX, drawY, true, color, alpha);
        }
    }
}

static uint32_t textCalls, textRejected, textGlyphs, textNoGlyph, textNoTpag;

void DsiIntroRenderer_textStats(uint32_t out[5])
{
    out[0] = textCalls; out[1] = textRejected; out[2] = textGlyphs;
    out[3] = textNoGlyph; out[4] = textNoTpag;
}

static int32_t resolveGlyphTpag(const DataWin* dw, const Font* font,
                                const FontGlyph* glyph, float* sourceX, float* sourceY)
{
    int32_t tpagIndex = font->tpagIndex;
    *sourceX = glyph->sourceX;
    *sourceY = glyph->sourceY;

    if (font->isSpriteFont) {
        if (font->spriteIndex < 0 || (uint32_t)font->spriteIndex >= dw->sprt.count) return -1;
        const Sprite* sprite = &dw->sprt.sprites[font->spriteIndex];
        ptrdiff_t frameIndex = glyph - font->glyphs;
        if (frameIndex < 0 || (uint32_t)frameIndex >= sprite->textureCount) return -1;
        tpagIndex = sprite->tpagIndices[frameIndex];
        *sourceX = 0.0f;
        *sourceY = 0.0f;
    }

    if (tpagIndex < 0 || (uint32_t)tpagIndex >= dw->tpag.count) return -1;
    const TexturePageItem* item = &dw->tpag.items[tpagIndex];
    if (!font->isSpriteFont) {
        if (*sourceX >= item->sourceX && *sourceY >= item->sourceY &&
            *sourceX + glyph->sourceWidth <= item->sourceX + item->sourceWidth &&
            *sourceY + glyph->sourceHeight <= item->sourceY + item->sourceHeight) {
            *sourceX -= item->sourceX;
            *sourceY -= item->sourceY;
        } else if (*sourceX + glyph->sourceWidth > item->sourceWidth ||
                   *sourceY + glyph->sourceHeight > item->sourceHeight) {
            return -1;
        }
    }
    return tpagIndex;
}

static void dsiDrawTextColor(Renderer* renderer, const char* text,
                             float x, float y, float xscale, float yscale,
                             float angleDeg, int32_t color1, int32_t color2,
                             int32_t color3, int32_t color4, float alpha,
                             float lineSpacing)
{
    (void)color2;
    (void)color3;
    (void)color4;
    if (renderer->dataWin == NULL || text == NULL ||
        renderer->drawFont < 0 ||
        (uint32_t)renderer->drawFont >= renderer->dataWin->font.count ||
        xscale == 0.0f || yscale == 0.0f || alpha <= 0.0f) {
        textRejected++;
        return;
    }
    textCalls++;

    Font* font = &renderer->dataWin->font.fonts[renderer->drawFont];
    if (font->glyphs == NULL || font->glyphCount == 0) {
        textRejected++;
        return;
    }

    float scaledX = font->scaleX * xscale;
    float scaledY = font->scaleY * yscale;
    float stride = lineSpacing >= 0.0f
        ? lineSpacing * fabsf(yscale)
        : TextUtils_lineStride(font) * fabsf(scaledY);
    if (!isfinite(scaledX) || !isfinite(scaledY) || !isfinite(stride)) return;

    int32_t textLength = (int32_t)strlen(text);
    int32_t lineCount = 1;
    for (int32_t i = 0; i < textLength; i++) {
        if (text[i] == '\r' || text[i] == '\n') {
            lineCount++;
            if (text[i] == '\r' && i + 1 < textLength && text[i + 1] == '\n') i++;
        }
    }

    float lineHeight = TextUtils_lineStride(font) * fabsf(scaledY);
    float totalHeight = lineHeight + (float)(lineCount - 1) * stride;
    float firstLineY = y;
    if (renderer->drawValign == 1) firstLineY -= totalHeight * 0.5f;
    else if (renderer->drawValign == 2) firstLineY -= totalHeight;

    int32_t lineStart = 0;
    int32_t lineNumber = 0;
    while (lineStart <= textLength) {
        int32_t lineEnd = lineStart;
        while (lineEnd < textLength && text[lineEnd] != '\r' && text[lineEnd] != '\n') lineEnd++;
        float lineWidth = TextUtils_measureLineWidth(font, text + lineStart,
                                                     lineEnd - lineStart) * scaledX;
        float cursorX = x;
        if (renderer->drawHalign == 1) cursorX -= lineWidth * 0.5f;
        else if (renderer->drawHalign == 2) cursorX -= lineWidth;
        float lineY = firstLineY + lineNumber * stride;
        captureLine(text + lineStart, lineEnd - lineStart, cursorX, lineY);

        int32_t position = lineStart;
        while (position < lineEnd) {
            uint16_t codepoint = TextUtils_decodeUtf8(text, lineEnd, &position);
            FontGlyph* glyph = TextUtils_findGlyph(font, codepoint);
            if (glyph == NULL) { textNoGlyph++; continue; }

            if (glyph->sourceWidth > 0 && glyph->sourceHeight > 0) {
                float glyphSourceX = 0.0f;
                float glyphSourceY = 0.0f;
                int32_t tpagIndex = resolveGlyphTpag(renderer->dataWin, font, glyph,
                                                     &glyphSourceX, &glyphSourceY);
                if (tpagIndex < 0) textNoTpag++;
                if (tpagIndex >= 0) {
                    textGlyphs++;
                    float glyphY = lineY + font->ascenderOffset * scaledY;
                    if (font->isSpriteFont) {
                        glyphY -= font->spriteOriginYAdjust * scaledY;
                    }
                    dsiDrawSpriteRegion(renderer, tpagIndex,
                                        glyphSourceX, glyphSourceY,
                                        glyph->sourceWidth, glyph->sourceHeight,
                                        cursorX + glyph->offset * scaledX, glyphY,
                                        0.0f, 0.0f, scaledX, scaledY, angleDeg,
                                        x, y, false, (uint32_t)color1, alpha);
                }
            }

            cursorX += glyph->shift * scaledX;
            if (position < lineEnd) {
                int32_t nextPosition = position;
                uint16_t nextCodepoint = TextUtils_decodeUtf8(text, lineEnd, &nextPosition);
                cursorX += TextUtils_getKerningOffset(glyph, nextCodepoint) * scaledX;
            }
        }

        if (lineEnd >= textLength) break;
        lineStart = lineEnd + 1;
        if (text[lineEnd] == '\r' && lineStart < textLength && text[lineStart] == '\n') {
            lineStart++;
        }
        lineNumber++;
    }
}

static void dsiDrawText(Renderer* renderer, const char* text, float x, float y,
                        float xscale, float yscale, float angleDeg, float lineSpacing)
{
    dsiDrawTextColor(renderer, text, x, y, xscale, yscale, angleDeg,
                     (int32_t)renderer->drawColor, (int32_t)renderer->drawColor,
                     (int32_t)renderer->drawColor, (int32_t)renderer->drawColor,
                     renderer->drawAlpha, lineSpacing);
}

static void dsiEndFrameEnd(Renderer* renderer)
{
    (void)renderer;
}

void DsiIntroRenderer_install(Renderer* renderer)
{
    if (renderer == NULL || renderer->vtable == NULL) return;

    memset(&state, 0, sizeof(state));
    state.cachedTpagIndex = -1;
    state.failedTpagIndex = -1;
    videoSetMode(MODE_5_2D);
    vramSetBankA(VRAM_A_MAIN_BG);
    vramSetBankB(VRAM_B_MAIN_BG_0x06020000);
    state.backgroundId = bgInit(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    bgSetPriority(state.backgroundId, 0);
    lcdMainOnTop();
    state.ready = true;

    renderer->vtable->beginFrame = dsiBeginFrame;
    renderer->vtable->beginView = dsiBeginView;
    renderer->vtable->clearScreen = dsiClearScreen;
    renderer->vtable->drawSprite = dsiDrawSprite;
    renderer->vtable->drawSpritePart = dsiDrawSpritePart;
    renderer->vtable->drawSpritePartColor = dsiDrawSpritePartColor;
    renderer->vtable->drawSpriteTiled = dsiDrawSpriteTiled;
    renderer->vtable->drawRectangle = dsiDrawRectangle;
    renderer->vtable->drawRectangleColor = dsiDrawRectangleColor;
    renderer->vtable->drawLine = dsiDrawLine;
    renderer->vtable->drawLineColor = dsiDrawLineColor;
    renderer->vtable->drawTriangle = dsiDrawTriangle;
    renderer->vtable->drawText = dsiDrawText;
    renderer->vtable->drawTextColor = dsiDrawTextColor;
    renderer->vtable->drawTextUI = dsiDrawTextColor;
    renderer->vtable->drawTile = NULL;
    renderer->vtable->drawTiledPart = NULL;
    renderer->vtable->endFrameEnd = dsiEndFrameEnd;
}

#endif