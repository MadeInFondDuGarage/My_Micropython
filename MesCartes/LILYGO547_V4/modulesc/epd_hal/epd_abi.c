#include "epd_abi.h"
#include "ed047tc1.h"
#include "epd_fill.h"
#include "definition.h"

#include <esp_heap_caps.h>
#include <esp_rom_sys.h>

// Un natmod ne peut pas appeler heap_caps_malloc : le HAL le fait pour lui.
static void *hal_alloc(uint32_t size, int internal)
{
    uint32_t first  = internal ? MALLOC_CAP_INTERNAL : MALLOC_CAP_SPIRAM;
    uint32_t second = internal ? MALLOC_CAP_SPIRAM   : MALLOC_CAP_INTERNAL;
    void *p = heap_caps_malloc(size, first | MALLOC_CAP_8BIT);
    if (p == NULL) p = heap_caps_malloc(size, second | MALLOC_CAP_8BIT);
    return p;
}

static void hal_free(void *ptr)
{
    heap_caps_free(ptr);
}

// wrapper en arguments scalaires (évite de passer Rect_t par valeur à travers l'ABI)
static void hal_push_pixels(int32_t x, int32_t y, int32_t w, int32_t h, int32_t time_us, int32_t color)
{
    Rect_t area = {.x = x, .y = y, .width = w, .height = h};
    epd_screen_push_pixels(area, (int16_t)time_us, (int8_t)color);
}

static void hal_clean_buffer(int32_t x, int32_t y, int32_t w, int32_t h, int32_t color, uint8_t *fb)
{
    Rect_t area = {.x = x, .y = y, .width = w, .height = h};
    epd_buf_clean(area, color, fb);
}


static epd_abi_t abi_table = {
    .version     = EPD_ABI_VERSION,
    .width       = EPD_WIDTH,
    .height      = EPD_HEIGHT,
    .fb          = NULL,
    .fb_size     = 0,
    .poweron     = epd_screen_poweron,
    .poweroff    = epd_screen_poweroff,
    .start_frame = epd_screen_start_frame,
    .end_frame   = epd_screen_end_frame,
    .write_row   = write_row,
    .skip_row    = skip_row,
    .line_buffer = epd_screen_line_buffer,
    .delay_us    = esp_rom_delay_us,
    .push_pixels = hal_push_pixels,
    .alloc       = hal_alloc,
    .free        = hal_free,
    .clean_buffer = hal_clean_buffer,
};

uintptr_t epd_hal_table(void)
{
    return (uintptr_t)&abi_table;
}

void epd_hal_set_fb(uint8_t *fb, uint32_t size)
{
    abi_table.fb = fb;
    abi_table.fb_size = size;
}
