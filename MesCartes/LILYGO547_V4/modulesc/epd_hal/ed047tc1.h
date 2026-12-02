#ifndef _ED047TC1_H_
#define _ED047TC1_H_

#include <driver/gpio.h>
#include <esp_attr.h>
#include <stdint.h>

#include "definition.h"

void epd_screen_base_init(uint32_t epd_row_width);
void epd_screen_poweron();
void epd_screen_poweroff();
void epd_screen_poweroff_all();

/** Start / end a draw cycle. */
void epd_screen_start_frame();
void epd_screen_end_frame();

/**
 * @brief output row data (latch + pulse CKV de output_time_dus/10 us + envoi i80).
 */
void epd_screen_print_row(uint32_t output_time_dus);

/** Skip a row without writing to it. */
void epd_screen_skip_row();

/** Get the currently writable line buffer. */
uint8_t * epd_screen_line_buffer();

/** Ecrit une ligne (ex epd_driver.c). Remet le compteur de skip a 0. */
void write_row(uint32_t output_time_dus);

/** Saute une ligne avec la machine a etats skipping (ex epd_driver.c). */
void skip_row(uint16_t pipeline_finish_time);

#endif
