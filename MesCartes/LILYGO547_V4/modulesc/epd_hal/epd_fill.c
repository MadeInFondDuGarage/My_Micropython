#include "epd_fill.h"
#include "ed047tc1.h"

#include <string.h>

Rect_t epd_full_screen() //définition d'une area par défaut. de la taille de l'écran
{
    Rect_t area = {.x = 0, .y = 0, .width = EPD_WIDTH, .height = EPD_HEIGHT};
    return area;
}


void epd_screen_push_pixels(Rect_t area, int16_t time, int8_t color) //ici je construit et pousse les lignes sur une zone avec une couleur. comme on ne travaille pas avec le buffer on écrase le visuel
{// cette fonction sert surtout pour nettoyer une zone ou tous l'écran. elle n'a pas vocation a servir pour dessiner -> voir buffer si on veut desiner.
    uint8_t row[EPD_LINE_BYTES]; //construction d'une ligne vide 0 étant noir.
    memset(row, 0, EPD_LINE_BYTES);
    const uint8_t color_choice[4] = { DARK_BYTE, CLEAR_BYTE, 0x00, 0xFF };

    int16_t xxx=area.x;
    int16_t yyy=area.y;
    int16_t areaH=area.height;
    int16_t areaW=area.width;


    for (uint32_t i = 0; i < areaW; i++) //sur la largeur de la zone
    {
        uint32_t position = i + (xxx % 4); // décalage pour trouver le premier pixel sur la ligne (4 pixels par octet en 2 bits)
        uint8_t mask = color_choice[color] & (0b00000011 << (2 * (position % 4)));//masque en fonction de la couleur
        row[xxx / 4 + position / 4] |= mask;//j'applique le masque sur la zone de la ligne prévue
    }

    epd_screen_start_frame(); //je lance le remplissage de l'écran

    for (int32_t i = 0; i < EPD_HEIGHT; i++) //je balaye toutes les lignes
    {
        if (i < yyy)
        {   //je ne suis pas dans la zone je saute les lignes
            skip_row(time);
        }
        else if (i == yyy) //je suis au début de la zone
        {
            memcpy(epd_screen_line_buffer(), row, EPD_LINE_BYTES); //je copie en mémoire ma ligne
            write_row(time * 10); //et j'écris
        }
        else if (i >= yyy + areaH) //si je suis sortie je skip les lignes
        {
            skip_row(time * 10);
        }
        else
        {
            write_row(time * 10); // entre le début et la fin de la zone je remplis de lignes
        }
    }

    if (yyy + areaH >= EPD_HEIGHT) skip_row(time * 10);
    epd_screen_end_frame();
}

void epd_screen_clear_area_cycles(Rect_t area, int32_t cycles, int32_t cycle_time) // je nettoie l'écran sur une surface dédiée avec un nombre de cycles dédié
{
    const int16_t white_time = cycle_time; //durée de maintien de charge des pixels, durée longue = augmentation du contraste
    const int16_t dark_time = cycle_time;

    for (int c = 0; c < cycles; c++) {
        for (int i = 0; i < 5; i++) {
            epd_screen_push_pixels(area, dark_time, 0);
        }
        for (int i = 0; i < 10; i++) {
            epd_screen_push_pixels(area, white_time, 1);
        }
        for (int i = 0; i < 2; i++) {
            epd_screen_push_pixels(area, white_time, 2);
        }
    }
}

void epd_screen_clear_area(Rect_t area) // je nettoie l'écran sur une zone précise. uniquement l'écran pas le buffer
{
    epd_screen_clear_area_cycles(area, 2, 20);
}

void epd_screen_clear() //ici on éfface tout l'écran
{
    epd_screen_clear_area(epd_full_screen());
}

void epd_buf_clean(Rect_t area, uint8_t color ,uint8_t *framebuffer) //je nettoie le buffer sur la zone prévue
{
    int8_t backcolor = 255 - color;
    for (uint32_t i = 0; i < area.width * area.height; i++)
    {
        int32_t xx = area.x + i % area.width;
        int32_t yy = area.y + i / area.width;


        if (xx < 0 || xx >= EPD_WIDTH)
        {
            continue;
        }
        if (yy < 0 || yy >= EPD_HEIGHT)
        {
            continue;
        }
        uint8_t *buf_ptr = &framebuffer[yy * EPD_WIDTH / 2 + xx / 2];
        if (xx % 2)
        {
            *buf_ptr = (*buf_ptr & 0x0F) | (backcolor << 4);
        }
        else
        {
            *buf_ptr = (*buf_ptr & 0xF0) | backcolor;
        }
    }
}
