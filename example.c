/*
 * example.c - tiny demo of the iffliction library.
 *
 * Usage:  ./example <file>
 *
 * Detects the file type, prints information, saves PNG(s), and (if
 * built with SDL) loads the normal image into an SDL_Surface and prints
 * its dimensions.
 */

#include "iffliction.h"

#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s <file>\n", argv[0]);
        return 1;
    }
    const char *path = argv[1];

    iffliction_type_t t = iffliction_detect_type(path);
    printf("Detected: %s\n", iffliction_type_name(t));

    iffliction_info_t info;
    int rc = -1;
    switch (t) {
        case IFFLICTION_TYPE_GLOW_ICON:
            rc = iffliction_get_glow_icon_information(path, &info); break;
        case IFFLICTION_TYPE_NEW_ICON:
            rc = iffliction_get_new_icon_information(path, &info); break;
        case IFFLICTION_TYPE_MAGICWB_ICON:
        case IFFLICTION_TYPE_CLASSIC_ICON:
            rc = iffliction_get_magicwb_icon_information(path, &info); break;
        case IFFLICTION_TYPE_IFF_IMAGE:
            rc = iffliction_get_iff_image_information(path, &info); break;
        default:
            fprintf(stderr, "unsupported file\n"); return 2;
    }
    if (rc != 0) {
        fprintf(stderr, "info failed: %s\n", iffliction_last_error());
        return 2;
    }
    printf("  %dx%d, %d colors, %d image(s), depth=%d, transp=%d\n",
           info.width, info.height, info.num_colors,
           info.num_images, info.depth, info.has_transparency);

    int written = 0;
    switch (t) {
        case IFFLICTION_TYPE_GLOW_ICON:
            written = iffliction_glow_icon_save_as_png(path, NULL); break;
        case IFFLICTION_TYPE_NEW_ICON:
            written = iffliction_new_icon_save_as_png(path, NULL); break;
        case IFFLICTION_TYPE_MAGICWB_ICON:
        case IFFLICTION_TYPE_CLASSIC_ICON:
            written = iffliction_magicwb_icon_save_as_png(path, NULL); break;
        case IFFLICTION_TYPE_IFF_IMAGE:
            written = iffliction_iff_save_as_png(path, NULL); break;
        default: break;
    }
    if (written < 0) {
        fprintf(stderr, "save failed: %s\n", iffliction_last_error());
        return 2;
    }
    printf("Wrote %d PNG file(s)\n", written);

#ifdef IFFLICTION_WITH_SDL
    SDL_Surface *s = NULL;
    switch (t) {
        case IFFLICTION_TYPE_GLOW_ICON:
            s = iffliction_glow_icon_convert_to_sdl_surface(path); break;
        case IFFLICTION_TYPE_NEW_ICON:
            s = iffliction_new_icon_convert_to_sdl_surface(path); break;
        case IFFLICTION_TYPE_MAGICWB_ICON:
        case IFFLICTION_TYPE_CLASSIC_ICON:
            s = iffliction_magicwb_icon_convert_to_sdl_surface(path); break;
        case IFFLICTION_TYPE_IFF_IMAGE:
            s = iffliction_iff_convert_to_sdl_surface(path); break;
        default: break;
    }
    if (s) {
        printf("SDL_Surface: %dx%d, %d bpp\n",
               s->w, s->h, s->format->BitsPerPixel);
        SDL_FreeSurface(s);
    } else {
        fprintf(stderr, "SDL surface failed: %s\n", iffliction_last_error());
    }
#endif
    return 0;
}
