//
// Based on https://github.com/russhughes/lilygo_t547
// Patched for ESP32-S3 + LilyGo-EPD47 driver (https://github.com/Xinyuan-LilyGO/LilyGo-EPD47/tree/esp32s3)
// - Removed epd_highlevel / epd_internals dependencies
// - Removed rotation support (fixed landscape)
// - Removed back_fb / difference_fb / dirty_lines / waveform / lut
// - Fixed mp_obj_type_t API for MicroPython >= 1.20
// - Fixed mp_raise_ValueError API for MicroPython >= 1.20
// - EpdRect -> Rect_t
// - epd_draw_rect / epd_fill_rect signature updated
// - epd_fullclear -> epd_clear
// - epd_hl_update_area -> epd_draw_grayscale_image
// - copy_bitmap et show retirés : show() est fourni par le natmod (epd_wave / epd_fast)
// - power, push, clear, orientation retirés : pilotés par le driver (natmod)
// - get_connector() ajouté : adresse de la table d'ABI HAL
//

#include <string.h>
#include <math.h>
#include "py/runtime.h"
#include "py/objstr.h"

#include "esp_heap_caps.h"

#include "definition.h"
#include "ed047tc1.h"
#include "epd_fill.h"
#include "epd_abi.h"
#include "t547.h"

//
// Method Implementations
//
extern const mp_obj_type_t t547_type;


Background_t screen_background= WHITE;

// ---------- help ----------
static const char HELP_TEXT[] =
"t547 hal fonction"
"\n"
"Fonctions:\n"
"  le t547 est le pont hal (hardware layer) vers le natmod driver compatible le natmod ce compile 100fois plus vite sans flash du fw ce qui est plus pratique\n"
"  A l'intanciation de la class screen)t5470.T547() on peut mettre un buffer externe compatible: screen.t5470.T547()\n"
"  Sinon il est automatiquement construit\n"
"  init() initialise le hal. \n"
"  t547.get_connector() récupère la table de connexion pour le driver: drv.init(t547.connector()) \n"
"  deinit() déconnecte la partie i2s/lcd et rmt. \n";

// init()
static mp_obj_t t547_init(size_t n_args, const mp_obj_t *args) {
    epd_screen_base_init(EPD_WIDTH);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(t547_init_obj, 1, 2, t547_init);

// deinit()
static mp_obj_t t547_deinit(mp_obj_t self_in) {
    t547_obj_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->owns_fb && self->front_fb != NULL) {
        heap_caps_free(self->front_fb);  // libère seulement si on l'a alloué
        self->front_fb = NULL;
    }
    epd_hal_set_fb(NULL, 0);
    epd_screen_poweroff_all();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(t547_deinit_obj, t547_deinit);

// get_connector() : adresse de la table d'ABI (connecteur), a passer a init() du driver
static mp_obj_t t547_get_connector(void) {
    return mp_obj_new_int_from_uint(epd_hal_table());
}
static MP_DEFINE_CONST_FUN_OBJ_0(t547_get_connector_obj, t547_get_connector);

// ---------- help ----------
static mp_obj_t py_help(void) {
    return mp_obj_new_str(HELP_TEXT, strlen(HELP_TEXT));
}
static MP_DEFINE_CONST_FUN_OBJ_0(help_obj, py_help);

//
// Module
//

static const mp_rom_map_elem_t t547_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR_init),          MP_ROM_PTR(&t547_init_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit),        MP_ROM_PTR(&t547_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_help),          MP_OBJ_FROM_PTR(&help_obj)},

    {MP_ROM_QSTR(MP_QSTR_BLACK),          MP_ROM_INT(BLACK)},
    {MP_ROM_QSTR(MP_QSTR_WHITE),          MP_ROM_INT(WHITE)},
    {MP_ROM_QSTR(MP_QSTR_WIDTH),          MP_ROM_INT(EPD_WIDTH)},
    {MP_ROM_QSTR(MP_QSTR_HEIGHT),         MP_ROM_INT(EPD_HEIGHT)},

};
static MP_DEFINE_CONST_DICT(t547_locals_dict, t547_locals_dict_table);

static void t547_print(const mp_print_t *print, mp_obj_t self_in, mp_print_kind_t kind) {
    (void) kind;
    mp_printf(print, "<t547>");
}

mp_obj_t t547_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *all_args) {
    mp_arg_check_num(n_args, n_kw, 0, 1, false);
    //version acceptant un buffer externe plus simple pour du débug notament. permet aussi si besoin d'init via un buffer interne si rien n'st passer.
    //on peut aussi récupérr le buffer interne via get_buffer.

    const int fb_size = EPD_WIDTH / 2 * EPD_HEIGHT;
    t547_obj_t *self  = m_new_obj(t547_obj_t);
    self->base.type   = &t547_type;
    self->owns_fb     = false;

    if (n_args == 1) {
        mp_buffer_info_t bufinfo;
        mp_get_buffer_raise(all_args[0], &bufinfo, MP_BUFFER_RW);
        if (bufinfo.len < fb_size)
            mp_raise_ValueError(MP_ERROR_TEXT("buffer too small"));
        self->front_fb = bufinfo.buf;
    } else {
        self->front_fb = heap_caps_malloc(fb_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (self->front_fb == NULL)
            mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("out of memory"));
        self->owns_fb = true;
        memset(self->front_fb, 0xFF, fb_size);
    }

    epd_hal_set_fb(self->front_fb, fb_size); // le driver lit le framebuffer via le connecteur

    return MP_OBJ_FROM_PTR(self);
}

MP_DEFINE_CONST_OBJ_TYPE(
    t547_type,
    MP_QSTR_t547,
    MP_TYPE_FLAG_NONE,
    print, t547_print,
    make_new, t547_make_new,
    locals_dict, &t547_locals_dict
);

static const mp_rom_map_elem_t t547_module_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_t547)},
    {MP_ROM_QSTR(MP_QSTR_T547),     (mp_obj_t) &t547_type},
    {MP_ROM_QSTR(MP_QSTR_get_connector), MP_ROM_PTR(&t547_get_connector_obj)},
};
static MP_DEFINE_CONST_DICT(t547_module_globals, t547_module_globals_table);

const mp_obj_module_t t547_user_cmodule = {
    .base    = {&mp_type_module},
    .globals = (mp_obj_dict_t *) &t547_module_globals,
};

MP_REGISTER_MODULE(MP_QSTR_t547, t547_user_cmodule);
