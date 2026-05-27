/*
 * iffliction.h - unified Amiga IFF / icon decoding library.
 *
 * Handles four formats:
 *   - Classic IFF ILBM/PBM images (.iff, .ilbm)
 *   - Classic .info icons (MagicWB profile is just depth-3 classic)
 *   - NewIcons (image data in ToolTypes of a .info file)
 *   - GlowIcons (IFF FORM ICON appended to a .info file)
 *
 * Every TEST function returns 1 if the file matches that format, 0
 * otherwise, and -1 on I/O error.
 *
 * Every INFORMATION function fills an iffliction_info_t struct and
 * returns 0 on success, -1 on error. The struct is plain-old-data and
 * needs no freeing.
 *
 * Every SAVE_AS_PNG function writes one or two PNG files next to the
 * source (or at out_prefix if non-NULL). Icon files produce
 * <prefix>_1.png (normal) and optionally <prefix>_2.png (selected).
 *
 * Every CONVERT_TO_SDL_SURFACE function returns the normal image as a
 * freshly-allocated SDL_Surface in SDL_PIXELFORMAT_RGBA32 (caller frees
 * with SDL_FreeSurface). For icons with both images, use the *_decode
 * functions which expose both.
 *
 * Build:    make
 * Link as:  -liffliction -lpng -lSDL2
 */

#ifndef IFFLICTION_H
#define IFFLICTION_H

#include <stdint.h>
#include <stddef.h>

#ifdef IFFLICTION_WITH_SDL
#include <SDL2/SDL.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------- */
/* Types                                                                      */
/* -------------------------------------------------------------------------- */

typedef enum {
    IFFLICTION_TYPE_UNKNOWN       = 0,
    IFFLICTION_TYPE_IFF_IMAGE     = 1,  /* FORM ILBM/PBM */
    IFFLICTION_TYPE_CLASSIC_ICON  = 2,  /* generic classic .info */
    IFFLICTION_TYPE_MAGICWB_ICON  = 3,  /* classic .info, image depth 3 */
    IFFLICTION_TYPE_NEW_ICON      = 4,  /* .info with IM1= in ToolTypes */
    IFFLICTION_TYPE_GLOW_ICON     = 5   /* .info with FORM ICON appended */
} iffliction_type_t;

typedef struct {
    iffliction_type_t type;
    int  width;
    int  height;
    int  depth;            /* bitplanes for icons, planes for IFF ILBM */
    int  num_colors;       /* 0 if not applicable (e.g. 24-bit IFF) */
    int  num_images;       /* 1 = normal only, 2 = normal + selected */
    int  has_transparency;
    /* Format-specific extras (filled where meaningful) */
    uint32_t camg;         /* IFF: CAMG bits; 0 if absent */
    int  is_ham;           /* IFF only */
    int  is_ehb;           /* IFF only */
    int  is_24bit;         /* IFF: nPlanes == 24 */
    uint8_t  icon_type;    /* .info icon: 1=Disk 2=Drawer 3=Tool ... */
    int  has_drawer_data;  /* .info icon */
    int  n_imag_chunks;    /* GlowIcons: number of IMAG chunks (1 or 2) */
    char form_type[5];     /* IFF: "ILBM" / "PBM " */
} iffliction_info_t;

typedef struct {
    uint8_t *pixels;   /* RGBA8, w*h*4 bytes; malloc'd, free with
                          iffliction_free_image() or free() directly. */
    int      width;
    int      height;
} iffliction_image_t;

/* -------------------------------------------------------------------------- */
/* TEST                                                                       */
/* -------------------------------------------------------------------------- */

int iffliction_is_iff_image     (const char *file_path);
int iffliction_is_magicwb_icon  (const char *file_path);
int iffliction_is_new_icon      (const char *file_path);
int iffliction_is_glow_icon     (const char *file_path);

/* Auto-detect: returns the most specific match.
 * Priority (most specific first): GLOW > NEW > MAGICWB > CLASSIC_ICON > IFF_IMAGE.
 * Returns IFFLICTION_TYPE_UNKNOWN if none match or on I/O error. */
iffliction_type_t iffliction_detect_type(const char *file_path);

const char *iffliction_type_name(iffliction_type_t t);

/* -------------------------------------------------------------------------- */
/* INFORMATION                                                                */
/* -------------------------------------------------------------------------- */

int iffliction_get_iff_image_information   (const char *file_path,
                                            iffliction_info_t *out);
int iffliction_get_magicwb_icon_information(const char *file_path,
                                            iffliction_info_t *out);
int iffliction_get_new_icon_information    (const char *file_path,
                                            iffliction_info_t *out);
int iffliction_get_glow_icon_information   (const char *file_path,
                                            iffliction_info_t *out);

/* -------------------------------------------------------------------------- */
/* DECODE  (returns RGBA buffer(s) in iffliction_image_t)                     */
/* -------------------------------------------------------------------------- */

/* For icons: returns the number of images decoded (1 or 2), or -1 on error.
 * out_normal must be non-NULL; out_selected may be NULL.
 * Caller frees with iffliction_free_image(). */
int iffliction_magicwb_icon_decode(const char *file_path,
                                   iffliction_image_t *out_normal,
                                   iffliction_image_t *out_selected);
int iffliction_new_icon_decode    (const char *file_path,
                                   iffliction_image_t *out_normal,
                                   iffliction_image_t *out_selected);
int iffliction_glow_icon_decode   (const char *file_path,
                                   iffliction_image_t *out_normal,
                                   iffliction_image_t *out_selected);
/* IFF image: a single picture. Returns 0 on success, -1 on error. */
int iffliction_iff_decode         (const char *file_path,
                                   iffliction_image_t *out);

void iffliction_free_image(iffliction_image_t *img);

/* -------------------------------------------------------------------------- */
/* SAVE AS PNG                                                                */
/* -------------------------------------------------------------------------- */
/*
 * For icon formats (one or two images), out_prefix is the path prefix
 * to which "_1.png" / "_2.png" are appended. If out_prefix is NULL the
 * source path's .info suffix is stripped and used as the prefix.
 *
 * For IFF images, out_path is the destination PNG path. If NULL, the
 * extension of file_path is replaced with ".png".
 *
 * Returns the number of PNGs written, or -1 on error.
 */
int iffliction_magicwb_icon_save_as_png(const char *file_path,
                                        const char *out_prefix);
int iffliction_new_icon_save_as_png    (const char *file_path,
                                        const char *out_prefix);
int iffliction_glow_icon_save_as_png   (const char *file_path,
                                        const char *out_prefix);
int iffliction_iff_save_as_png         (const char *file_path,
                                        const char *out_path);

/* Save a raw RGBA buffer to a PNG. Returns 0 on success, -1 on error. */
int iffliction_save_rgba_as_png(const char *out_path,
                                const uint8_t *rgba, int w, int h);

/* -------------------------------------------------------------------------- */
/* SDL                                                                        */
/* -------------------------------------------------------------------------- */
#ifdef IFFLICTION_WITH_SDL

/* Returns the *normal* image as a freshly-allocated SDL_Surface in
 * SDL_PIXELFORMAT_RGBA32 (caller frees with SDL_FreeSurface).
 * Returns NULL on error. */
SDL_Surface *iffliction_magicwb_icon_convert_to_sdl_surface(const char *file_path);
SDL_Surface *iffliction_new_icon_convert_to_sdl_surface    (const char *file_path);
SDL_Surface *iffliction_glow_icon_convert_to_sdl_surface   (const char *file_path);
SDL_Surface *iffliction_iff_convert_to_sdl_surface         (const char *file_path);

/* Wrap (copy) a raw RGBA buffer into a fresh SDL_Surface. */
SDL_Surface *iffliction_rgba_to_sdl_surface(const uint8_t *rgba, int w, int h);

#endif /* IFFLICTION_WITH_SDL */

/* -------------------------------------------------------------------------- */
/* Error reporting                                                            */
/* -------------------------------------------------------------------------- */

/* Returns the most recent error message from this library, or NULL if
 * none has been set since the last successful call. Single-threaded. */
const char *iffliction_last_error(void);

#ifdef __cplusplus
}
#endif

#endif /* IFFLICTION_H */
