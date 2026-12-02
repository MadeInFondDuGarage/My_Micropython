#ifndef _EPD_FILL_H_
#define _EPD_FILL_H_

#include <stdint.h>
#include "definition.h"

/** Rectangle representant l'ecran entier. */
Rect_t epd_full_screen();

/** Remplit une zone d'une couleur (0 noir, 1 blanc, 2/3 selon color_choice) pendant time us. Ecran seulement. */
void epd_screen_push_pixels(Rect_t area, int16_t time, int8_t color);

/** Nettoyage ecran par cycles noir/blanc. */
void epd_screen_clear_area_cycles(Rect_t area, int32_t cycles, int32_t cycle_time);
void epd_screen_clear_area(Rect_t area);
void epd_screen_clear();

/** Nettoie le framebuffer sur la zone. */
void epd_buf_clean(Rect_t area, uint8_t color, uint8_t *framebuffer);

#endif
