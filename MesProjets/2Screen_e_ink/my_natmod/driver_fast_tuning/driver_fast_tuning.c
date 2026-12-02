// Driver différentiel (FastEPD like) en natmod, version tuning. ABI HAL v5.
// Affiche la différence entre le framebuffer et un buffer de référence (état supposé de l'écran).
// Aucune dépendance ESP-IDF : tout passe par la table d'ABI du HAL.

#include "py/dynruntime.h"
#include "epd_abi.h"

#define EPD_WIDTH   960
#define EPD_HEIGHT  540
#define ROW_BYTES   (EPD_WIDTH / 2)               // 480 octets par ligne 4bpp
#define ROW_WORDS   (ROW_BYTES / 4)               // 120 mots de 8 pixels
#define FB_BYTES    (ROW_BYTES * EPD_HEIGHT)

enum { BLACK = 0, WHITE = 1, WHITE_BLACK = 2 };

typedef struct { int32_t x, y, width, height; } Rect_t;
typedef struct { int32_t y0, y1, j0, j1; } Box_t;  // y inclusif, j = groupes de 16 pixels [j0, j1[

// ---------- help ----------
static const char HELP_TEXT[] =
"driver e-ink pour t547 différentiel (ancien->nouveau), sans repasser par le blanc\n"
"\n"
"  init() initialise le driver, nécéssite le conneteur du hal de l'écran :init(screen.get_connector())\n"
"  deinit() libère la mémoire lier au table LUT de lécran, et eteint l'écran. l'écran, hal, reste actif pour monter un autre drivers par exemple \n"
"  get_context() renvoie les infos du buffer, de la largeur et hauteur physique de l'écran et de l'orientation initial) \n"
"  show() affiche le buffer, passer par le hal via le connecteur, ou par un buffer externe passer au hal. \n"
"  show([x,y,h,w][mode]) en options, on peut passer la zone a afficher, et aussi le mode, black_on_white, white_on_black \n"
"  width() renvoie la largeur, tiens compte de l'orientation passer \n"
"  height() renvoie la hauteur, tiens compte de l'orientation passer \n"
"  clean_screen([x,y,w,h][color]) nettoie l'écran le x,y,w,h sont en options pour une zone préçise, color pour juste du blanc=WHITE=1, noir=BLACK=0, les 2, WHITE_BLACK=2 \n"
"  clean_buffer([x,y,w,h][color]) nettoie le buffer, le x,y,w,h sont en options pour une zone préçise, la couleur pour l'arrière plan, si vide tous le buffer est remis sur blanc \n"
"  push(time_us, color [, x, y, w, h]) remplissage direct, la référence devient inconnue (prochain show = clean complet)\n"
"  set_clean_every(n) clean complet toutes les n show, 0 = jamais, par defaut 10\n"
"Tuning:\n"
"  set_contrast(durees[, white]) 2..15 valeurs, durée de chaque passe (1/10 us par ligne, 1..32767) le white est pour la compatibilité avec la version wave mais ne sert a rien\n"
"  get_contrast([ white]) renvoie la table de constrast, le white est pour la compatibilité avec la version wave mais ne sert a rien\n";

/* libc minimale : dynruntime ne fournit plus memset/memcpy. */
#define NOPAT __attribute__((optimize("no-tree-loop-distribute-patterns")))

NOPAT void *memset(void *s, int c, size_t n)
{
    uint8_t *p = (uint8_t *)s;
    uint8_t b = (uint8_t)c;
    while (n && ((uintptr_t)p & 3)) { *p++ = b; n--; }
    uint32_t w = (uint32_t)b * 0x01010101u;
    uint32_t *q = (uint32_t *)p;
    while (n >= 4) { *q++ = w; n -= 4; }
    p = (uint8_t *)q;
    while (n--) { *p++ = b; }
    return s;
}

NOPAT void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    if ((((uintptr_t)dp | (uintptr_t)sp) & 3) == 0) {
        uint32_t *dq = (uint32_t *)dp;
        const uint32_t *sq = (const uint32_t *)sp;
        while (n >= 4) { *dq++ = *sq++; n -= 4; }
        dp = (uint8_t *)dq;
        sp = (const uint8_t *)sq;
    }
    while (n--) { *dp++ = *sp++; }
    return d;
}

NOPAT void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    if (dp <= sp || dp >= sp + n) {
        while (n--) { *dp++ = *sp++; }
    } else {
        dp += n; sp += n;
        while (n--) { *--dp = *--sp; }
    }
    return d;
}

/* état du module (.bss) */
static const epd_abi_t *hal;
static uint8_t  *conversion_lut;     // 64 Ko, index (nouveau<<8)|ancien (2 pixels), 4 bits utiles
static uint8_t  *ref;                // buffer de référence physique, même format que le framebuffer
static bool      ref_valid;
static int32_t   rotation;
static uint32_t  shows;
static uint32_t  clean_every;

static uint16_t  pass_t[15];         // durée de chaque passe (1/10 us)
static uint32_t  nbr_cycle;          // nombre de passes
static uint32_t  drive[16];          // pilotage cumulé voulu par amplitude, drive[0] = 0
static uint32_t  wf[256];            // (ancien<<4)|nouveau -> 2 bits par passe (01 noir, 10 blanc)
static uint32_t  used_mask;          // OU de toute la table, sert à stopper les passes vides

/* défauts = ancienne waveform 15 passes depuis le blanc */
static const int32_t def_pass[15]  = {12, 12, 8, 8, 12, 12, 12, 16, 16, 20, 20, 20, 40, 80, 120};
static const int32_t def_drive[15] = {12, 24, 32, 40, 52, 64, 76, 92, 108, 128, 148, 168, 208, 288, 408};

/******************************************************************************/
/***        waveform                                                        ***/
/******************************************************************************/

// régénère wf depuis pass_t et drive : à la passe f, la transition est pilotée tant que le cumul avant la passe < drive[d]
static void regen(void)
{
    uint32_t used = 0;
    for (uint32_t o = 0; o < 16; o++) {
        for (uint32_t n = 0; n < 16; n++) {
            uint32_t w = 0;
            if (n != o) {
                uint32_t d = (n > o) ? n - o : o - n;
                uint32_t cmd = (n < o) ? 1 : 2;
                uint32_t cum = 0;
                for (uint32_t f = 0; f < nbr_cycle; f++) {
                    if (cum < drive[d]) w |= cmd << (2 * f);
                    cum += pass_t[f];
                }
            }
            wf[(o << 4) | n] = w;      // wf[o][o] = 0 impose le saut des mots inchangés
            used |= w;
        }
    }
    used_mask = used;
}

// reconstruit la LUT 2 pixels pour la passe f
static void build_lut(uint32_t f)
{
    uint8_t c[256];                    // (ancien<<4)|nouveau -> commande 2 bits
    for (uint32_t i = 0; i < 256; i++) c[i] = (wf[i] >> (2 * f)) & 3;

    for (uint32_t nb = 0; nb < 256; nb++) {
        uint32_t nl = nb & 15, nh = nb >> 4;
        uint8_t *row = conversion_lut + (nb << 8);
        for (uint32_t ob = 0; ob < 256; ob++) {
            row[ob] = c[((ob & 15) << 4) | nl] | (c[((ob >> 4) << 4) | nh] << 2);
        }
    }
}

// 8 pixels (un mot) -> 16 bits de commandes
static inline uint32_t half(const uint8_t *lut, uint32_t n, uint32_t o)
{
    return  lut[((n & 0xFF) << 8)  | (o & 0xFF)]
         | (lut[(n & 0xFF00)       | ((o >> 8) & 0xFF)]  << 4)
         | (lut[((n >> 8) & 0xFF00) | ((o >> 16) & 0xFF)] << 8)
         | (lut[((n >> 16) & 0xFF00) | (o >> 24)]         << 12);
}

/******************************************************************************/
/***        différence et affichage                                         ***/
/******************************************************************************/

// boîte englobante des différences fb/ref dans la zone a (physique). false si rien ne change
static bool find_diff(const uint8_t *fb, Rect_t a, Box_t *b)
{
    const uint32_t *n = (const uint32_t *)fb;
    const uint32_t *o = (const uint32_t *)ref;
    int32_t wa = a.x / 8;
    int32_t wb = (a.x + a.width + 7) / 8;
    if (wb > ROW_WORDS) wb = ROW_WORDS;
    int32_t ya = a.y, yb = a.y + a.height;
    if (yb > EPD_HEIGHT) yb = EPD_HEIGHT;

    int32_t miny = -1, maxy = -1, minw = ROW_WORDS, maxw = -1;
    for (int32_t y = ya; y < yb; y++) {
        const uint32_t *nr = n + y * ROW_WORDS;
        const uint32_t *orr = o + y * ROW_WORDS;
        int32_t first = -1;
        for (int32_t w = wa; w < wb; w++) {
            if (nr[w] != orr[w]) { first = w; break; }
        }
        if (first < 0) continue;
        int32_t last = first;
        for (int32_t w = wb - 1; w > first; w--) {
            if (nr[w] != orr[w]) { last = w; break; }
        }
        if (miny < 0) miny = y;
        maxy = y;
        if (first < minw) minw = first;
        if (last > maxw) maxw = last;
    }
    if (miny < 0) return false;
    b->y0 = miny; b->y1 = maxy;
    b->j0 = minw / 2;           // groupes de 16 pixels = 2 mots
    b->j1 = maxw / 2 + 1;
    return true;
}

static void draw(const uint8_t *fb, Box_t b)
{
    const uint8_t *lut = conversion_lut;
    for (uint32_t f = 0; f < nbr_cycle; f++) {
        if (((used_mask >> (2 * f)) & 3) == 0) break;   // seuils croissants: plus rien à piloter ensuite
        build_lut(f);

        const uint16_t contrast = pass_t[f];
        uint32_t *out = (uint32_t *)hal->line_buffer();
        memset(out, 0, EPD_WIDTH / 4);                  // hors boîte: 0 = rien

        hal->start_frame();
        for (int32_t y = 0; y < EPD_HEIGHT; y++) {
            if (y < b.y0 || y > b.y1) {
                hal->skip_row(contrast);
                continue;
            }
            const uint32_t *nr = (const uint32_t *)(fb  + y * ROW_BYTES);
            const uint32_t *orr = (const uint32_t *)(ref + y * ROW_BYTES);
            for (int32_t j = b.j0; j < b.j1; j++) {
                uint32_t n0 = nr[2 * j], n1 = nr[2 * j + 1];
                uint32_t o0 = orr[2 * j], o1 = orr[2 * j + 1];
                if (n0 == o0 && n1 == o1) { out[j] = 0; continue; }
                out[j] = half(lut, n0, o0) | (half(lut, n1, o1) << 16);
            }
            hal->write_row(contrast);
        }
        if (b.y1 >= EPD_HEIGHT - 1) hal->write_row(contrast);   // pipeline en retard d'une ligne
        hal->end_frame();
        hal->delay_us(100);
    }

    // la référence suit l'écran, uniquement sur la boîte
    for (int32_t y = b.y0; y <= b.y1; y++) {
        memcpy(ref + y * ROW_BYTES + b.j0 * 8, fb + y * ROW_BYTES + b.j0 * 8, (b.j1 - b.j0) * 8);
    }
}

/******************************************************************************/
/***        helpers MicroPython                                             ***/
/******************************************************************************/

static void check_ready(void)
{
    if (hal == NULL || conversion_lut == NULL || ref == NULL) mp_raise_ValueError(MP_ERROR_TEXT("not init"));
}

// logique -> physique, borné sur les dimensions logiques
static void get_area(size_t n_args, const mp_obj_t *args, size_t first, Rect_t *area)
{
    if (n_args < first + 4) return;
    int32_t x = mp_obj_get_int(args[first]);
    int32_t y = mp_obj_get_int(args[first + 1]);
    int32_t w = mp_obj_get_int(args[first + 2]);
    int32_t h = mp_obj_get_int(args[first + 3]);

    int32_t width  = (rotation == 90 || rotation == 270) ? EPD_HEIGHT : EPD_WIDTH;
    int32_t height = (rotation == 90 || rotation == 270) ? EPD_WIDTH  : EPD_HEIGHT;

    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > width)  x = width;
    if (y > height) y = height;
    if (x + w > width)  w = width - x;
    if (y + h > height) h = height - y;

    switch (rotation) {
        case 90:
            area->x = y;                      area->y = EPD_HEIGHT - x - w;
            area->width = h;                  area->height = w;
            break;
        case 180:
            area->x = EPD_WIDTH - x - w;      area->y = EPD_HEIGHT - y - h;
            area->width = w;                  area->height = h;
            break;
        case 270:
            area->x = EPD_WIDTH - y - h;      area->y = x;
            area->width = h;                  area->height = w;
            break;
        default:
            area->x = x;                      area->y = y;
            area->width = w;                  area->height = h;
            break;
    }
}

static void ref_fill(Rect_t a, uint8_t c)
{
    for (int32_t y = a.y; y < a.y + a.height && y < EPD_HEIGHT; y++) {
        for (int32_t x = a.x; x < a.x + a.width && x < EPD_WIDTH; x++) {
            uint8_t *p = ref + y * ROW_BYTES + x / 2;
            if (x & 1) *p = (*p & 0x0F) | (c << 4);
            else       *p = (*p & 0xF0) | c;
        }
    }
}

static void clear_cycles(int32_t x, int32_t y, int32_t w, int32_t h, int32_t cycles, int32_t cycle_time, int32_t color)
{
    for (int32_t c = 0; c < cycles; c++) {
        if (color == BLACK || color == WHITE_BLACK) { for (int i = 0; i < 5; i++)  hal->push_pixels(x, y, w, h, cycle_time, 0); }
        if (color == WHITE || color == WHITE_BLACK) { for (int i = 0; i < 10; i++) hal->push_pixels(x, y, w, h, cycle_time, 1); }
        for (int i = 0; i < 2; i++) hal->push_pixels(x, y, w, h, cycle_time, 2);
    }
}

// clean écran (zone physique) + mise à jour de la référence
static void do_clean(Rect_t a, int32_t color)
{
    hal->poweron();
    hal->delay_us(1000);
    clear_cycles(a.x, a.y, a.width, a.height, 1, 10, color);
    hal->delay_us(1000);
    hal->poweroff();

    uint8_t v = (color == BLACK) ? 0x0 : 0xF;
    bool full = (a.x == 0 && a.y == 0 && a.width == EPD_WIDTH && a.height == EPD_HEIGHT);
    if (full) {
        memset(ref, v * 0x11, FB_BYTES);
        ref_valid = true;
        shows = 0;
    } else {
        ref_fill(a, v);
    }
}

static void full_refresh(void)
{
    Rect_t full = {0, 0, EPD_WIDTH, EPD_HEIGHT};
    do_clean(full, WHITE_BLACK);
}

/******************************************************************************/
/***        API MicroPython                                                 ***/
/******************************************************************************/

static mp_obj_t epd_init(mp_obj_t table_in)
{
    hal = (const epd_abi_t *)(uintptr_t)mp_obj_get_int(table_in);
    if (hal->version != EPD_ABI_VERSION) { hal = NULL; mp_raise_ValueError(MP_ERROR_TEXT("abi version")); }
    if (hal->width != EPD_WIDTH || hal->height != EPD_HEIGHT) { hal = NULL; mp_raise_ValueError(MP_ERROR_TEXT("screen size")); }

    if (conversion_lut != NULL) { hal->free(conversion_lut); conversion_lut = NULL; }
    if (ref != NULL)            { hal->free(ref); ref = NULL; }

    conversion_lut = (uint8_t *)hal->alloc(1 << 16, 1);   // RAM interne si possible
    if (conversion_lut == NULL) mp_raise_ValueError(MP_ERROR_TEXT("lut alloc"));
    ref = (uint8_t *)hal->alloc(FB_BYTES, 0);             // PSRAM
    if (ref == NULL) {
        hal->free(conversion_lut);
        conversion_lut = NULL;
        mp_raise_ValueError(MP_ERROR_TEXT("ref alloc"));
    }

    nbr_cycle = 15;
    for (int i = 0; i < 15; i++) {
        pass_t[i] = def_pass[i];
        drive[i + 1] = def_drive[i];
    }
    drive[0] = 0;
    regen();

    rotation = 0;
    ref_valid = false;       // état de l'écran inconnu: le 1er show fait un clean complet
    shows = 0;
    clean_every = 10;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epd_init_obj, epd_init);

static mp_obj_t epd_deinit(void)
{
    if (hal != NULL) {
        hal->poweroff();
        if (conversion_lut != NULL) hal->free(conversion_lut);
        if (ref != NULL) hal->free(ref);
    }
    conversion_lut = NULL;
    ref = NULL;
    ref_valid = false;
    hal = NULL;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_deinit_obj, epd_deinit);

static mp_obj_t epd_get_context(void)
{
    check_ready();
    if (hal->fb == NULL || hal->fb_size < FB_BYTES) mp_raise_ValueError(MP_ERROR_TEXT("no framebuffer"));
    mp_obj_t tuple[4] = {
        mp_obj_new_bytearray_by_ref(FB_BYTES, hal->fb),
        mp_obj_new_int(EPD_WIDTH),
        mp_obj_new_int(EPD_HEIGHT),
        mp_obj_new_int(rotation)
    };
    return mp_obj_new_tuple(4, tuple);
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_get_context_obj, epd_get_context);

// show([x, y, w, h])
static mp_obj_t epd_show(size_t n_args, const mp_obj_t *args)
{
    check_ready();
    const uint8_t *fb = hal->fb;   // relu à chaque appel
    if (fb == NULL || hal->fb_size < FB_BYTES) mp_raise_ValueError(MP_ERROR_TEXT("no framebuffer"));

    Rect_t full = {0, 0, EPD_WIDTH, EPD_HEIGHT};
    Rect_t a = full;
    get_area(n_args, args, 0, &a);

    bool refreshed = false;
    if (!ref_valid || (clean_every && ++shows >= clean_every)) {
        full_refresh();
        refreshed = true;
        a = full;                  // l'écran est vide: on redessine tout le framebuffer
    }

    Box_t b;
    if (!find_diff(fb, a, &b)) return mp_const_none;

    if (!refreshed && (b.j1 - b.j0) * 16 * (b.y1 - b.y0 + 1) > (EPD_WIDTH * EPD_HEIGHT) / 2) {
        full_refresh();            // plus de 50% de l'écran: autant repartir du blanc
        a = full;
        if (!find_diff(fb, a, &b)) return mp_const_none;
    }

    hal->poweron();
    hal->delay_us(1000);
    draw(fb, b);
    hal->poweroff();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(epd_show_obj, 0, 4, epd_show);

// clean_screen([x, y, w, h][color])
static mp_obj_t epd_clean_screen(size_t n_args, const mp_obj_t *args)
{
    check_ready();
    Rect_t a = {0, 0, EPD_WIDTH, EPD_HEIGHT};
    get_area(n_args, args, 0, &a);

    int32_t color = WHITE_BLACK;
    if (n_args == 1) color = mp_obj_get_int(args[0]);
    if (n_args == 5) color = mp_obj_get_int(args[4]);
    if (color != BLACK && color != WHITE && color != WHITE_BLACK) {
        mp_raise_ValueError(MP_ERROR_TEXT("color 0,1,2"));
    }
    do_clean(a, color);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(epd_clean_screen_obj, 0, 5, epd_clean_screen);

// clean_buffer([x, y, w, h][color]) : framebuffer seulement
static mp_obj_t epd_clean_buffer(size_t n_args, const mp_obj_t *args)
{
    check_ready();
    Rect_t area = {0, 0, EPD_WIDTH, EPD_HEIGHT};
    int32_t color = 0;
    if (n_args == 1) color = mp_obj_get_int(args[0]);
    if (n_args >= 4) get_area(n_args, args, 0, &area);
    if (n_args == 5) color = mp_obj_get_int(args[4]);
    if (color > 254) color = 254;

    hal->clean_buffer(area.x, area.y, area.width, area.height, color, hal->fb);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(epd_clean_buffer_obj, 0, 5, epd_clean_buffer);

// push(time_us, color [, x, y, w, h])
static mp_obj_t epd_push(size_t n_args, const mp_obj_t *args)
{
    check_ready();
    Rect_t a = {0, 0, EPD_WIDTH, EPD_HEIGHT};
    get_area(n_args, args, 2, &a);

    hal->poweron();
    hal->delay_us(1000);
    hal->push_pixels(a.x, a.y, a.width, a.height, mp_obj_get_int(args[0]), mp_obj_get_int(args[1]));
    hal->delay_us(1000);
    hal->poweroff();
    ref_valid = false;             // l'écran ne correspond plus à la référence
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(epd_push_obj, 2, 6, epd_push);

static mp_obj_t epd_set_orientation(mp_obj_t deg_in)
{
    check_ready();
    uint32_t deg = mp_obj_get_int(deg_in);
    if (deg < 90)       rotation = 0;
    else if (deg < 180) rotation = 90;
    else if (deg < 270) rotation = 180;
    else if (deg < 360) rotation = 270;
    else                rotation = 0;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epd_set_orientation_obj, epd_set_orientation);

static mp_obj_t epd_get_orientation(void)
{
    return mp_obj_new_int(rotation);
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_get_orientation_obj, epd_get_orientation);

static mp_obj_t epd_width(void)
{
    check_ready();
    return mp_obj_new_int((rotation == 90 || rotation == 270) ? hal->height : hal->width);
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_width_obj, epd_width);

static mp_obj_t epd_height(void)
{
    check_ready();
    return mp_obj_new_int((rotation == 90 || rotation == 270) ? hal->width : hal->height);
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_height_obj, epd_height);

static mp_obj_t epd_set_clean_every(mp_obj_t n_in)
{
    int32_t n = mp_obj_get_int(n_in);
    clean_every = n > 0 ? (uint32_t)n : 0;
    shows = 0;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epd_set_clean_every_obj, epd_set_clean_every);

// set_passes(durees) : 2..15 durées de passe
static mp_obj_t epd_set_contrast(mp_obj_t list_in)//todo réjouter un element en plus pour la compatibilité avec wave
{
    check_ready();
    size_t len;
    mp_obj_t *items;
    mp_obj_get_array(list_in, &len, &items);
    if (len < 2 || len > 15) mp_raise_ValueError(MP_ERROR_TEXT("2..15 values"));
    uint16_t tmp[15];
    for (size_t i = 0; i < len; i++) {
        mp_int_t v = mp_obj_get_int(items[i]);
        if (v < 1 || v > 32767) mp_raise_ValueError(MP_ERROR_TEXT("range"));
        tmp[i] = (uint16_t)v;
    }
    for (size_t i = 0; i < len; i++) pass_t[i] = tmp[i];
    nbr_cycle = len;
    regen();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epd_set_contrast_obj, epd_set_contrast);

static mp_obj_t epd_get_contrast(void)//todo réjouter un element en plus pour la compatibilité avec wave
{
    check_ready();
    mp_obj_t items[15];
    for (uint32_t i = 0; i < nbr_cycle; i++) items[i] = mp_obj_new_int(pass_t[i]);
    return mp_obj_new_list(nbr_cycle, items);
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_get_contrast_obj, epd_get_contrast);

// set_drive(valeurs) : 2..15 points, interpolés linéairement sur les 15 amplitudes
static mp_obj_t epd_set_drive(mp_obj_t list_in)
{
    check_ready();
    size_t len;
    mp_obj_t *items;
    mp_obj_get_array(list_in, &len, &items);
    if (len < 2 || len > 15) mp_raise_ValueError(MP_ERROR_TEXT("2..15 values"));
    int32_t v[15];
    for (size_t i = 0; i < len; i++) {
        mp_int_t x = mp_obj_get_int(items[i]);
        if (x < 0 || x > 65535) mp_raise_ValueError(MP_ERROR_TEXT("range"));
        v[i] = x;
    }
    for (int32_t d = 1; d <= 15; d++) {
        int32_t p = (d - 1) * ((int32_t)len - 1);     // position en 14èmes de segment
        int32_t seg = p / 14;
        int32_t frac = p - seg * 14;
        int32_t val;
        if (seg >= (int32_t)len - 1) val = v[len - 1];
        else val = v[seg] + ((v[seg + 1] - v[seg]) * frac) / 14;
        drive[d] = (uint32_t)val;
    }
    drive[0] = 0;
    regen();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epd_set_drive_obj, epd_set_drive);

static mp_obj_t epd_get_drive(void)
{
    check_ready();
    mp_obj_t items[15];
    for (int i = 0; i < 15; i++) items[i] = mp_obj_new_int(drive[i + 1]);
    return mp_obj_new_list(15, items);
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_get_drive_obj, epd_get_drive);

static mp_obj_t py_help(void)
{
    return mp_obj_new_str(HELP_TEXT, strlen(HELP_TEXT));
}
static MP_DEFINE_CONST_FUN_OBJ_0(help_obj, py_help);

mp_obj_t mpy_init(mp_obj_fun_bc_t *self, size_t n_args, size_t n_kw, mp_obj_t *args)
{
    MP_DYNRUNTIME_INIT_ENTRY

    mp_store_global(MP_QSTR_init,            MP_OBJ_FROM_PTR(&epd_init_obj));
    mp_store_global(MP_QSTR_deinit,          MP_OBJ_FROM_PTR(&epd_deinit_obj));
    mp_store_global(MP_QSTR_get_context,     MP_OBJ_FROM_PTR(&epd_get_context_obj));
    mp_store_global(MP_QSTR_show,            MP_OBJ_FROM_PTR(&epd_show_obj));
    mp_store_global(MP_QSTR_width,           MP_OBJ_FROM_PTR(&epd_width_obj));
    mp_store_global(MP_QSTR_height,          MP_OBJ_FROM_PTR(&epd_height_obj));
    mp_store_global(MP_QSTR_clean_screen,    MP_OBJ_FROM_PTR(&epd_clean_screen_obj));
    mp_store_global(MP_QSTR_clean_buffer,    MP_OBJ_FROM_PTR(&epd_clean_buffer_obj));
    mp_store_global(MP_QSTR_push,            MP_OBJ_FROM_PTR(&epd_push_obj));
    mp_store_global(MP_QSTR_set_orientation, MP_OBJ_FROM_PTR(&epd_set_orientation_obj));
    mp_store_global(MP_QSTR_get_orientation, MP_OBJ_FROM_PTR(&epd_get_orientation_obj));
    mp_store_global(MP_QSTR_set_clean_every, MP_OBJ_FROM_PTR(&epd_set_clean_every_obj));
    mp_store_global(MP_QSTR_set_contrast,      MP_OBJ_FROM_PTR(&epd_set_contrast_obj));
    mp_store_global(MP_QSTR_get_contrast,      MP_OBJ_FROM_PTR(&epd_get_contrast_obj));
    mp_store_global(MP_QSTR_set_drive,       MP_OBJ_FROM_PTR(&epd_set_drive_obj));
    mp_store_global(MP_QSTR_get_drive,       MP_OBJ_FROM_PTR(&epd_get_drive_obj));
    mp_store_global(MP_QSTR_help,            MP_OBJ_FROM_PTR(&help_obj));
    mp_store_global(MP_QSTR_BLACK,           MP_OBJ_NEW_SMALL_INT(BLACK));
    mp_store_global(MP_QSTR_WHITE,           MP_OBJ_NEW_SMALL_INT(WHITE));
    mp_store_global(MP_QSTR_WHITE_BLACK,     MP_OBJ_NEW_SMALL_INT(WHITE_BLACK));

    MP_DYNRUNTIME_INIT_EXIT
}
