#ifndef PHONEMIC_QR_UTIL_H
#define PHONEMIC_QR_UTIL_H

#include <gdk/gdk.h>

/* Generates a crisp black-on-white GdkTexture QR code for the given text. */
GdkTexture *qr_create_texture(const char *text, int scale_px);

#endif /* PHONEMIC_QR_UTIL_H */
