#include "qr_util.h"

#include <qrencode.h>
#include <stdlib.h>
#include <string.h>

GdkTexture *qr_create_texture(const char *text, int scale_px) {
    if (!text || !text[0]) return NULL;
    if (scale_px < 2) scale_px = 6;

    QRcode *qr = QRcode_encodeString(text, 0, QR_ECLEVEL_M, QR_MODE_8, 1);
    if (!qr) return NULL;

    int margin = 2;
    int modules = qr->width + margin * 2;
    int size = modules * scale_px;
    size_t stride = (size_t)size * 4;
    uint8_t *rgba = malloc(stride * (size_t)size);
    if (!rgba) {
        QRcode_free(qr);
        return NULL;
    }

    /* White background */
    memset(rgba, 0xFF, stride * (size_t)size);

    for (int y = 0; y < qr->width; y++) {
        for (int x = 0; x < qr->width; x++) {
            uint8_t val = qr->data[y * qr->width + x];
            if (val & 1) {
                int px0 = (x + margin) * scale_px;
                int py0 = (y + margin) * scale_px;
                for (int dy = 0; dy < scale_px; dy++) {
                    uint8_t *row = rgba + (size_t)(py0 + dy) * stride + (size_t)px0 * 4;
                    for (int dx = 0; dx < scale_px; dx++) {
                        row[dx * 4 + 0] = 0x11;
                        row[dx * 4 + 1] = 0x13;
                        row[dx * 4 + 2] = 0x18;
                        row[dx * 4 + 3] = 0xFF;
                    }
                }
            }
        }
    }

    QRcode_free(qr);

    GBytes *bytes = g_bytes_new_take(rgba, stride * (size_t)size);
    GdkMemoryTexture *tex = (GdkMemoryTexture *)gdk_memory_texture_new(
        size, size, GDK_MEMORY_R8G8B8A8, bytes, stride);
    g_bytes_unref(bytes);
    return GDK_TEXTURE(tex);
}
