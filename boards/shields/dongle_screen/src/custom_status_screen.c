/*
 * Tela do dongle (paisagem, 280x240; ou 240x135 com CONFIG_DONGLE_SCREEN_SMALL), colorida.
 *
 * Estrutura de eventos baseada no YADS (janpfischer/zmk-dongle-screen) e no ZMK, ambos MIT.
 * O visual (cartões, cores por camada, chips de modificador, barras de bateria) é nosso.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#include <ctype.h>
#include <lvgl.h>

#include <zmk/battery.h>
#include <zmk/split/central.h>
#include <zmk/display.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/events/wpm_state_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/usb.h>
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/keymap.h>
#include <zmk/hid.h>

#include "custom_status_screen.h"
#include "brightness.h"

/* ---------- paleta ---------- */
#define C_BG 0x0B1020
#define C_CARD 0x141B2E
#define C_DIM 0x2A3350
#define C_TEXT 0xE8ECF5
#define C_MUTED 0x7A86A6
#define C_GREEN 0x2EE6A6
#define C_AMBER 0xFFB020
#define C_RED 0xFF4D4D
#define C_BLUE 0x4DA3FF
#define C_PINK 0xFF5C8A
#define C_VIOLET 0xB07CFF

/* Paletas: cor das camadas 0..3 e das demais (índice 4). As 4 primeiras também pintam os chips GUI/CTL/ALT/SFT. */
#define N_PAL 5
#define N_PAL_COLORS 5
static const char *pal_names[N_PAL] = {"NEON", "OCEANO", "FOGO", "FLORESTA", "MONO"};
static const uint32_t palettes[N_PAL][N_PAL_COLORS] = {
    {C_BLUE, C_AMBER, C_GREEN, C_PINK, C_VIOLET},           /* NEON (original) */
    {0x2EC4FF, 0x5B8CFF, 0x2EE6D6, 0x8E7CFF, 0x6FE7FF},     /* OCEANO */
    {0xFF5C3A, 0xFFB020, 0xFF8A3D, 0xFF4D7A, 0xFFD166},     /* FOGO */
    {0x2EE6A6, 0x8BE04E, 0x2FB36B, 0xC6E85A, 0x4FD1C5},     /* FLORESTA */
    {0xE8ECF5, 0xB8C2DA, 0x8FA0C4, 0x6B7DA8, 0xFFFFFF},     /* MONO */
};
static uint8_t palette;
static volatile bool palette_changed;
static uint8_t cur_layer;

static inline uint32_t pal_color(int idx) /* idx 0..3 = camadas/chips; 4 = demais camadas */
{
    return palettes[palette][idx < N_PAL_COLORS ? idx : N_PAL_COLORS - 1];
}

#define N_BAT 2
#define N_MOD 4

/* ---------- objetos ---------- */
static lv_obj_t *transport_dot, *transport_label;
static lv_obj_t *wpm_label;
static lv_obj_t *layer_card, *layer_strip, *layer_label, *layer_small;
static lv_obj_t *mod_chip[N_MOD], *mod_text[N_MOD];
static lv_obj_t *bat_bar[N_BAT], *bat_label[N_BAT];
static int8_t last_bat_level[N_BAT] = {-1, -1};

static const char *mod_names[N_MOD] = {"GUI", "CTL", "ALT", "SFT"};
static const uint8_t mod_masks[N_MOD] = {
    MOD_LGUI | MOD_RGUI, MOD_LCTL | MOD_RCTL, MOD_LALT | MOD_RALT, MOD_LSFT | MOD_RSFT};

/* ---------- estado das animações ---------- */
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_SMALL)
/* tela 1,14" em paisagem: 240x135 */
#define SCR_W 240
#define SCR_H 135
#define N_EQ 10
#define EQ_MIN_H 3
#define EQ_MAX_H 36
#define EQ_BASE_Y 58 /* relativo ao cartão da camada (66 px de altura) */
#else
#define SCR_W 280
#define SCR_H 240
#define N_EQ 12
#define EQ_MIN_H 4
#define EQ_MAX_H 84
#define EQ_BASE_Y 98 /* relativo ao cartão da camada (104 px de altura) */
#endif
static lv_obj_t *eq_bar[N_EQ];
static uint8_t eq_h[N_EQ];
static int wpm_now;
static lv_color_t accent_now; /* cor atual (meio da transição) da camada */
static struct
{
    lv_color_t from, to;
} layer_fade;
static uint8_t mod_t[N_MOD];      /* 0 = apagado, 255 = aceso (para o fade) */
static uint8_t mod_target[N_MOD]; /* destino do fade */
static uint32_t eq_rng = 0x1234ABCD;
static uint16_t pulse_phase;
static bool conn_ok;
static lv_opa_t last_pulse_opa = 255;

static lv_obj_t *make_box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

/* ---------- camada ---------- */
struct layer_state
{
    uint8_t index;
    const char *name;
};

static struct layer_state layer_get_state(const zmk_event_t *eh)
{
    uint8_t idx = zmk_keymap_highest_layer_active();
    return (struct layer_state){.index = idx, .name = zmk_keymap_layer_name(idx)};
}

static void apply_accent(lv_color_t c)
{
    accent_now = c;
    lv_obj_set_style_text_color(layer_label, c, 0);
    lv_obj_set_style_bg_color(layer_strip, c, 0);
    lv_obj_set_style_border_color(layer_card, c, 0);
    for (int i = 0; i < N_EQ; i++)
    {
        lv_obj_set_style_bg_color(eq_bar[i], c, 0);
    }
}

static void layer_fade_exec(void *var, int32_t v)
{
    apply_accent(lv_color_mix(layer_fade.to, layer_fade.from, (uint8_t)v));
}

static void layer_slide_exec(void *var, int32_t v)
{
    /* v: 0..255 -> o nome sobe 10 px e aparece */
    lv_obj_set_style_translate_y(layer_label, ((255 - v) * 10) / 255, 0);
    lv_obj_set_style_text_opa(layer_label, (lv_opa_t)v, 0);
}

static void layer_update_cb(struct layer_state s)
{
    cur_layer = s.index;
    uint32_t color = pal_color(s.index);
    char text[16];

    if (s.name != NULL && s.name[0] != '\0')
    {
        size_t i = 0;
        for (; s.name[i] != '\0' && i < sizeof(text) - 1; i++)
        {
            text[i] = (char)toupper((unsigned char)s.name[i]);
        }
        text[i] = '\0';
    }
    else
    {
        snprintf(text, sizeof(text), "%u", s.index);
    }

    lv_label_set_text(layer_label, text);
    lv_label_set_text_fmt(layer_small, "CAMADA %u", s.index);

    layer_fade.from = accent_now;
    layer_fade.to = lv_color_hex(color);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, layer_strip);
    lv_anim_set_exec_cb(&a, layer_fade_exec);
    lv_anim_set_values(&a, 0, 255);
    lv_anim_set_duration(&a, 300);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);

    lv_anim_t b;
    lv_anim_init(&b);
    lv_anim_set_var(&b, layer_label);
    lv_anim_set_exec_cb(&b, layer_slide_exec);
    lv_anim_set_values(&b, 0, 255);
    lv_anim_set_duration(&b, 260);
    lv_anim_set_path_cb(&b, lv_anim_path_ease_out);
    lv_anim_start(&b);
}

ZMK_DISPLAY_WIDGET_LISTENER(wk_layer, struct layer_state, layer_update_cb, layer_get_state)
ZMK_SUBSCRIPTION(wk_layer, zmk_layer_state_changed);

/* ---------- WPM ---------- */
struct wpm_state
{
    int wpm;
};

static struct wpm_state wpm_get_state(const zmk_event_t *eh)
{
    const struct zmk_wpm_state_changed *ev = as_zmk_wpm_state_changed(eh);
    return (struct wpm_state){.wpm = ev ? ev->state : 0};
}

static void wpm_update_cb(struct wpm_state s)
{
    wpm_now = s.wpm;
    lv_label_set_text_fmt(wpm_label, "%d WPM", s.wpm);
}

ZMK_DISPLAY_WIDGET_LISTENER(wk_wpm, struct wpm_state, wpm_update_cb, wpm_get_state)
ZMK_SUBSCRIPTION(wk_wpm, zmk_wpm_state_changed);

/* ---------- conexão (USB / BLE) ---------- */
struct output_state
{
    struct zmk_endpoint_instance endpoint;
    int profile;
    bool connected;
    bool bonded;
    bool usb_ready;
};

static struct output_state output_get_state(const zmk_event_t *eh)
{
    return (struct output_state){
        .endpoint = zmk_endpoint_get_selected(),
        .profile = zmk_ble_active_profile_index(),
        .connected = zmk_ble_active_profile_is_connected(),
        .bonded = !zmk_ble_active_profile_is_open(),
        .usb_ready = zmk_usb_is_hid_ready(),
    };
}

static void output_update_cb(struct output_state s)
{
    uint32_t color;

    if (s.endpoint.transport == ZMK_TRANSPORT_USB)
    {
        color = s.usb_ready ? C_GREEN : C_RED;
        lv_label_set_text(transport_label, "USB");
    }
    else
    {
        color = s.connected ? C_GREEN : (s.bonded ? C_BLUE : C_MUTED);
        lv_label_set_text_fmt(transport_label, "BT %d", s.profile + 1);
    }

    conn_ok = (color == C_GREEN);
    lv_obj_set_style_bg_color(transport_dot, lv_color_hex(color), 0);
    lv_obj_set_style_text_color(transport_label, lv_color_hex(C_TEXT), 0);
}

ZMK_DISPLAY_WIDGET_LISTENER(wk_output, struct output_state, output_update_cb, output_get_state)
ZMK_SUBSCRIPTION(wk_output, zmk_endpoint_changed);
ZMK_SUBSCRIPTION(wk_output, zmk_ble_active_profile_changed);
ZMK_SUBSCRIPTION(wk_output, zmk_usb_conn_state_changed);

/* ---------- estilos de animação (trocados por uma tecla do teclado) ---------- */
#define N_STYLE 4
static const char *style_names[N_STYLE] = {"EQUALIZADOR", "ONDAS", "EQ + ONDAS", "NENHUMA"};
static uint8_t anim_style; /* 0 eq, 1 ondas, 2 os dois, 3 nenhuma */
static volatile bool style_changed;
static lv_obj_t *toast_label;
static int toast_ticks;

/* ---------- reação a cada tecla ---------- */
#define N_RIP 6
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_SMALL)
#define RIP_MAX_R 40
#else
#define RIP_MAX_R 72
#endif
static struct
{
    lv_obj_t *obj;
    int cx, cy, r;
    bool on;
} rip[N_RIP];

static volatile uint8_t key_kick;
static volatile int16_t pos_q[8];
static volatile uint8_t pq_w, pq_r;

/* Posição da tecla (0..59, ordem do keymap do Sofle) -> ponto na tela 280x240. */
static void pos_to_xy(int pos, int *x, int *y)
{
    int row, idx, fx;

#if IS_ENABLED(CONFIG_DONGLE_SCREEN_SMALL)
    /* wk42: 0..35 = 3 fileiras de 12, 36..38 polegares esq., 39..41 polegares dir., 42 = dial */
    if (pos < 36) { row = pos / 12; idx = pos % 12; }
    else if (pos < 39) { row = 3; idx = pos - 36 + 3; }
    else if (pos < 42) { row = 3; idx = pos - 39 + 6; }
    else { row = 3; idx = 6; }
    fx = (2 * idx + 1) * 1000 / 24;
    *x = fx * SCR_W / 1000;
    *y = 12 + row * 36;
#else

    if (pos < 12) { row = 0; idx = pos; }
    else if (pos < 24) { row = 1; idx = pos - 12; }
    else if (pos < 36) { row = 2; idx = pos - 24; }
    else if (pos < 50) { row = 3; idx = pos - 36; }
    else { row = 4; idx = pos - 50; }

    if (row < 3)
    {
        fx = (2 * idx + 1) * 1000 / 24;
    }
    else if (row == 3)
    {
        if (idx < 6) { fx = (2 * idx + 1) * 1000 / 24; }
        else if (idx < 8) { fx = idx == 6 ? 440 : 560; }
        else { fx = (2 * (idx - 2) + 1) * 1000 / 24; }
    }
    else
    {
        if (idx < 5) { fx = (5 + 2 * idx) * 1000 / 24; }
        else { fx = 1000 - (5 + 2 * (9 - idx)) * 1000 / 24; }
    }

    *x = fx * 280 / 1000;
    *y = 30 + row * 45;
#endif
}

static int keys_listener(const zmk_event_t *eh)
{
    const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);
    if (ev != NULL && ev->state)
    {
        key_kick = 100;
        uint8_t w = pq_w;
        pos_q[w & 7] = (int16_t)ev->position;
        pq_w = w + 1;
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(wk_keys, keys_listener);
ZMK_SUBSCRIPTION(wk_keys, zmk_position_state_changed);

/* Tecla que troca o estilo (padrão F21). O LVGL só é tocado dentro do timer, não aqui. */
static int style_listener(const zmk_event_t *eh)
{
    const struct zmk_keycode_state_changed *ev = as_zmk_keycode_state_changed(eh);
    if (ev != NULL && ev->state && ev->keycode == CONFIG_DONGLE_SCREEN_ANIM_KEYCODE)
    {
        style_changed = true;
    }
    if (ev != NULL && ev->state && ev->keycode == CONFIG_DONGLE_SCREEN_PALETTE_KEYCODE)
    {
        palette_changed = true;
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(wk_style, style_listener);
ZMK_SUBSCRIPTION(wk_style, zmk_keycode_state_changed);

/* ---------- bateria das metades ---------- */
struct bat_state
{
    uint8_t source;
    uint8_t level;
};

static struct bat_state bat_get_state(const zmk_event_t *eh)
{
    const struct zmk_peripheral_battery_state_changed *ev =
        as_zmk_peripheral_battery_state_changed(eh);
    if (ev == NULL)
    {
        /* Chamada de inicialização (sem evento): fonte inválida, o callback ignora. */
        return (struct bat_state){.source = 0xFF, .level = 0};
    }
    return (struct bat_state){.source = ev->source, .level = ev->state_of_charge};
}

static void bat_update_cb(struct bat_state s)
{
    if (s.source >= N_BAT)
    {
        return;
    }

    /* ZMK manda nível < 1 quando a metade desconecta; avisar o brilho quando ela volta. */
    bool reconnecting = (last_bat_level[s.source] < 1) && (s.level >= 1);
    last_bat_level[s.source] = s.level;
#if CONFIG_DONGLE_SCREEN_IDLE_TIMEOUT_S > 0
    if (reconnecting)
    {
        brightness_wake_screen_on_reconnect();
    }
#else
    ARG_UNUSED(reconnecting);
#endif

    uint32_t color;
    if (s.level < 1)
    {
        color = C_RED;
        lv_label_set_text(bat_label[s.source], "--");
        lv_bar_set_value(bat_bar[s.source], 0, LV_ANIM_ON);
    }
    else
    {
        color = s.level > 30 ? C_GREEN : (s.level > 10 ? C_AMBER : C_RED);
        lv_label_set_text_fmt(bat_label[s.source], "%u%%", s.level);
        lv_bar_set_value(bat_bar[s.source], s.level, LV_ANIM_ON);
    }
    lv_obj_set_style_bg_color(bat_bar[s.source], lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_text_color(bat_label[s.source], lv_color_hex(color), 0);
}

ZMK_DISPLAY_WIDGET_LISTENER(wk_bat, struct bat_state, bat_update_cb, bat_get_state)
ZMK_SUBSCRIPTION(wk_bat, zmk_peripheral_battery_state_changed);

#if IS_ENABLED(CONFIG_DONGLE_SCREEN_DEMO)
/* Modo demonstração: simula tudo sem teclado pareado. */
static uint32_t demo_tick;
static uint8_t demo_mods;

static void demo_step(void)
{
    static const char *names[] = {"base", "lower", "raise", "adjust", "extra"};
    static const uint8_t mod_cycle[] = {0, MOD_LGUI, MOD_LCTL | MOD_LSFT, MOD_LALT,
                                        MOD_LGUI | MOD_LSFT, 0};

    demo_tick++;

    if (demo_tick == 2)
    {
        bat_update_cb((struct bat_state){.source = 0, .level = 82});
        bat_update_cb((struct bat_state){.source = 1, .level = 24});
        output_update_cb((struct output_state){
            .endpoint = {.transport = ZMK_TRANSPORT_USB}, .usb_ready = true});
    }
    if (demo_tick == 300)
    {
        bat_update_cb((struct bat_state){.source = 1, .level = 8});
    }
    if (demo_tick % 60 == 0)
    {
        uint8_t i = (demo_tick / 60) % ARRAY_SIZE(names);
        layer_update_cb((struct layer_state){.index = i, .name = names[i]});
    }
    if (demo_tick % 24 == 0)
    {
        demo_mods = mod_cycle[(demo_tick / 24) % ARRAY_SIZE(mod_cycle)];
    }
    if (demo_tick % 10 == 0)
    {
        int32_t sn = lv_trigo_sin((int16_t)((demo_tick * 3) % 360));
        wpm_update_cb((struct wpm_state){.wpm = 65 + ((50 * sn) >> 15)});
    }
}
#endif

/* ---------- timer de animação (50 ms, no contexto do LVGL) ---------- */
static uint32_t eq_next(void)
{
    eq_rng ^= eq_rng << 13;
    eq_rng ^= eq_rng >> 17;
    eq_rng ^= eq_rng << 5;
    return eq_rng;
}

static void anim_timer_cb(lv_timer_t *timer)
{
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_DEMO)
    demo_step();
    uint8_t mods = demo_mods;
#else
    uint8_t mods = zmk_hid_get_keyboard_report()->body.modifiers;
#endif
    /* modificadores: faz o fade de cor até o destino */
    for (int i = 0; i < N_MOD; i++)
    {
        mod_target[i] = (mods & mod_masks[i]) ? 255 : 0;
        if (mod_t[i] != mod_target[i])
        {
            int v = mod_t[i];
            v += (mod_target[i] > v) ? 70 : -70;
            v = CLAMP(v, 0, 255);
            mod_t[i] = (uint8_t)v;
            lv_obj_set_style_bg_color(
                mod_chip[i], lv_color_mix(lv_color_hex(pal_color(i)), lv_color_hex(C_DIM), mod_t[i]),
                0);
            lv_obj_set_style_text_color(
                mod_text[i], lv_color_mix(lv_color_hex(C_BG), lv_color_hex(C_MUTED), mod_t[i]), 0);
        }
    }

    /* troca de paleta pela tecla do teclado: a cor da camada faz transição e os chips são repintados */
    if (palette_changed)
    {
        palette_changed = false;
        palette = (palette + 1) % N_PAL;

        layer_fade.from = accent_now;
        layer_fade.to = lv_color_hex(pal_color(cur_layer));
        lv_anim_t pa;
        lv_anim_init(&pa);
        lv_anim_set_var(&pa, layer_strip);
        lv_anim_set_exec_cb(&pa, layer_fade_exec);
        lv_anim_set_values(&pa, 0, 255);
        lv_anim_set_duration(&pa, 300);
        lv_anim_set_path_cb(&pa, lv_anim_path_ease_in_out);
        lv_anim_start(&pa);

        for (int i = 0; i < N_MOD; i++)
        {
            lv_obj_set_style_bg_color(
                mod_chip[i], lv_color_mix(lv_color_hex(pal_color(i)), lv_color_hex(C_DIM), mod_t[i]), 0);
        }

        char txt[32];
        snprintf(txt, sizeof(txt), "PALETA: %s", pal_names[palette]);
        lv_label_set_text(toast_label, txt);
        lv_obj_clear_flag(toast_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_opa(toast_label, LV_OPA_COVER, 0);
        toast_ticks = 36;
    }

    /* troca de estilo pela tecla do teclado */
    if (style_changed)
    {
        style_changed = false;
        anim_style = (anim_style + 1) % N_STYLE;
        bool eq_on = (anim_style == 0 || anim_style == 2);
        for (int i = 0; i < N_EQ; i++)
        {
            if (eq_on)
            {
                lv_obj_clear_flag(eq_bar[i], LV_OBJ_FLAG_HIDDEN);
            }
            else
            {
                lv_obj_add_flag(eq_bar[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
        lv_label_set_text(toast_label, style_names[anim_style]);
        lv_obj_clear_flag(toast_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_opa(toast_label, LV_OPA_COVER, 0);
        toast_ticks = 36; /* ~1,8 s */
    }
    if (toast_ticks > 0)
    {
        toast_ticks--;
        if (toast_ticks < 10)
        {
            lv_obj_set_style_text_opa(toast_label, (lv_opa_t)(toast_ticks * 25), 0);
        }
        if (toast_ticks == 0)
        {
            lv_obj_add_flag(toast_label, LV_OBJ_FLAG_HIDDEN);
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_SMALL)
            lv_obj_clear_flag(wpm_label, LV_OBJ_FLAG_HIDDEN);
#endif
        }
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_SMALL)
        else
        {
            lv_obj_add_flag(wpm_label, LV_OBJ_FLAG_HIDDEN);
        }
#endif
    }

    /* teclas apertadas: nascem ondas (se o estilo tiver ondas) */
    bool ripples_on = (anim_style == 1 || anim_style == 2);
    if ((uint8_t)(pq_w - pq_r) > 8)
    {
        pq_r = pq_w - 8;
    }
    while (pq_r != pq_w)
    {
        int pos = pos_q[pq_r & 7];
        pq_r++;
        if (!ripples_on)
        {
            continue;
        }
        for (int i = 0; i < N_RIP; i++)
        {
            if (!rip[i].on)
            {
                pos_to_xy(pos, &rip[i].cx, &rip[i].cy);
                rip[i].r = 4;
                rip[i].on = true;
                lv_obj_set_style_border_color(rip[i].obj, accent_now, 0);
                lv_obj_clear_flag(rip[i].obj, LV_OBJ_FLAG_HIDDEN);
                break;
            }
        }
    }
    for (int i = 0; i < N_RIP; i++)
    {
        if (!rip[i].on)
        {
            continue;
        }
        rip[i].r += 5;
        if (rip[i].r >= RIP_MAX_R)
        {
            rip[i].on = false;
            lv_obj_add_flag(rip[i].obj, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_set_size(rip[i].obj, 2 * rip[i].r, 2 * rip[i].r);
        lv_obj_set_pos(rip[i].obj, rip[i].cx - rip[i].r, rip[i].cy - rip[i].r);
        lv_obj_set_style_border_opa(rip[i].obj, (lv_opa_t)(255 - rip[i].r * 255 / RIP_MAX_R), 0);
    }

    /* equalizador do WPM: altura aleatória proporcional à velocidade, suavizada */
    int activity = CLAMP(wpm_now, 0, 120) * 100 / 120; /* 0..100 */
    uint8_t kick = key_kick;
    if (kick > activity)
    {
        activity = kick;
    }
    key_kick = kick > 8 ? kick - 8 : 0; /* decai em ~0,6 s */
    if (anim_style == 0 || anim_style == 2)
    {
        for (int i = 0; i < N_EQ; i++)
        {
            int target = EQ_MIN_H + (activity * (int)(eq_next() % 100) / 100) * (EQ_MAX_H - EQ_MIN_H) / 100;
            int h = (eq_h[i] + target + 1) / 2; /* sobe rápido, desce suave pelo decaimento do pulo */
            if (h != eq_h[i])
            {
                eq_h[i] = (uint8_t)h;
                lv_obj_set_height(eq_bar[i], h);
                lv_obj_set_y(eq_bar[i], EQ_BASE_Y - h);
            }
        }
    }

    /* respiração: faixa da camada pulsa; a bolinha pulsa quando a conexão está ok */
    pulse_phase = (pulse_phase + 6) % 360;
    int32_t sn = lv_trigo_sin((int16_t)pulse_phase); /* -32768..32767 */
    lv_opa_t opa = (lv_opa_t)(175 + ((80 * sn) >> 15));
    if (opa != last_pulse_opa)
    {
        last_pulse_opa = opa;
        lv_obj_set_style_bg_opa(layer_strip, opa, 0);
        lv_obj_set_style_border_opa(layer_card, opa, 0);
        lv_obj_set_style_bg_opa(transport_dot, conn_ok ? opa : LV_OPA_COVER, 0);
    }
}

/* ---------- montagem da tela ---------- */
lv_obj_t *zmk_display_status_screen()
{
    lv_obj_t *screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(screen, lv_color_hex(C_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

#if IS_ENABLED(CONFIG_DONGLE_SCREEN_SMALL)
    /* ---- layout 240x135: conexão + 2 baterias em cima, camada no meio, modificadores embaixo ---- */
    lv_obj_t *conn = make_box(screen, 4, 4, 68, 26, C_CARD, 8);
    transport_dot = make_box(conn, 8, 8, 10, 10, C_MUTED, 5);
    transport_label = make_label(conn, &lv_font_montserrat_14, C_TEXT);
    lv_obj_align(transport_label, LV_ALIGN_LEFT_MID, 24, 0);
    lv_label_set_text(transport_label, "--");

    for (int i = 0; i < N_BAT; i++)
    {
        lv_obj_t *box = make_box(screen, 76 + i * 82, 4, 78, 26, C_CARD, 8);

        bat_bar[i] = lv_bar_create(box);
        lv_obj_set_size(bat_bar[i], 24, 8);
        lv_obj_align(bat_bar[i], LV_ALIGN_LEFT_MID, 6, 0);
        lv_bar_set_range(bat_bar[i], 0, 100);
        lv_bar_set_value(bat_bar[i], 0, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(bat_bar[i], lv_color_hex(C_DIM), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bat_bar[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(bat_bar[i], 4, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bat_bar[i], lv_color_hex(C_MUTED), LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(bat_bar[i], LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_radius(bat_bar[i], 4, LV_PART_INDICATOR);

        bat_label[i] = make_label(box, &lv_font_montserrat_14, C_MUTED);
        lv_label_set_text(bat_label[i], "--");
        lv_obj_align(bat_label[i], LV_ALIGN_RIGHT_MID, -5, 0);
    }

    lv_obj_t *card = make_box(screen, 4, 34, 232, 66, C_CARD, 10);
    layer_card = card;
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(C_BLUE), 0);
    lv_obj_set_style_border_opa(card, LV_OPA_COVER, 0);
    layer_strip = make_box(card, 8, 8, 6, 46, C_BLUE, 3);
    for (int i = 0; i < N_EQ; i++)
    {
        eq_h[i] = EQ_MIN_H;
        eq_bar[i] = make_box(card, 124 + i * 10, EQ_BASE_Y - EQ_MIN_H, 6, EQ_MIN_H, C_BLUE, 3);
    }
    layer_small = make_label(card, &lv_font_montserrat_14, C_MUTED);
    lv_obj_align(layer_small, LV_ALIGN_TOP_LEFT, 22, 3);
    lv_label_set_text(layer_small, "CAMADA 0");
    layer_label = make_label(card, &lv_font_montserrat_28, C_BLUE);
    lv_obj_align(layer_label, LV_ALIGN_LEFT_MID, 22, 9);
    lv_label_set_text(layer_label, "--");
    wpm_label = make_label(card, &lv_font_montserrat_14, C_MUTED);
    lv_obj_align(wpm_label, LV_ALIGN_TOP_RIGHT, -8, 3);
    lv_label_set_text(wpm_label, "0 WPM");

    for (int i = 0; i < N_MOD; i++)
    {
        mod_chip[i] = make_box(screen, 4 + i * 59, 104, 55, 27, C_DIM, 6);
        mod_text[i] = make_label(mod_chip[i], &lv_font_montserrat_14, C_MUTED);
        lv_label_set_text(mod_text[i], mod_names[i]);
        lv_obj_center(mod_text[i]);
    }

    toast_label = make_label(card, &lv_font_montserrat_14, C_TEXT);
    lv_obj_align(toast_label, LV_ALIGN_TOP_RIGHT, -8, 3);
    lv_label_set_text(toast_label, "");
    lv_obj_add_flag(toast_label, LV_OBJ_FLAG_HIDDEN);
#else
    /* barra de cima: conexão (esquerda) e WPM (direita) */
    lv_obj_t *conn = make_box(screen, 10, 8, 110, 34, C_CARD, 10);
    transport_dot = make_box(conn, 12, 12, 10, 10, C_MUTED, 5);
    transport_label = make_label(conn, &lv_font_montserrat_14, C_TEXT);
    lv_obj_align(transport_label, LV_ALIGN_LEFT_MID, 32, 0);
    lv_label_set_text(transport_label, "--");

    lv_obj_t *wpm = make_box(screen, 128, 8, 142, 34, C_CARD, 10);
    wpm_label = make_label(wpm, &lv_font_montserrat_14, C_TEXT);
    lv_obj_center(wpm_label);
    lv_label_set_text(wpm_label, "0 WPM");

    /* cartão da camada */
    lv_obj_t *card = make_box(screen, 10, 52, 260, 104, C_CARD, 16);
    layer_card = card;
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(C_BLUE), 0);
    lv_obj_set_style_border_opa(card, LV_OPA_COVER, 0);
    layer_strip = make_box(card, 14, 14, 8, 76, C_BLUE, 4);
    for (int i = 0; i < N_EQ; i++)
    {
        eq_h[i] = EQ_MIN_H;
        eq_bar[i] = make_box(card, 130 + i * 10, EQ_BASE_Y - EQ_MIN_H, 6, EQ_MIN_H, C_BLUE, 3);
    }
    layer_small = make_label(card, &lv_font_montserrat_14, C_MUTED);
    lv_obj_align(layer_small, LV_ALIGN_TOP_LEFT, 36, 12);
    lv_label_set_text(layer_small, "CAMADA 0");
    layer_label = make_label(card, &lv_font_montserrat_28, C_BLUE);
    lv_obj_align(layer_label, LV_ALIGN_LEFT_MID, 36, 8);
    lv_label_set_text(layer_label, "--");

    /* modificadores */
    for (int i = 0; i < N_MOD; i++)
    {
        mod_chip[i] = make_box(screen, 11 + i * 66, 166, 60, 30, C_DIM, 8);
        mod_text[i] = make_label(mod_chip[i], &lv_font_montserrat_14, C_MUTED);
        lv_label_set_text(mod_text[i], mod_names[i]);
        lv_obj_center(mod_text[i]);
    }

    /* baterias */
    for (int i = 0; i < N_BAT; i++)
    {
        lv_obj_t *box = make_box(screen, 10 + i * 135, 206, 125, 28, C_CARD, 8);

        lv_obj_t *num = make_label(box, &lv_font_montserrat_14, C_MUTED);
        lv_label_set_text_fmt(num, "%d", i + 1);
        lv_obj_align(num, LV_ALIGN_LEFT_MID, 8, 0);

        bat_bar[i] = lv_bar_create(box);
        lv_obj_set_size(bat_bar[i], 52, 8);
        lv_obj_align(bat_bar[i], LV_ALIGN_LEFT_MID, 26, 0);
        lv_bar_set_range(bat_bar[i], 0, 100);
        lv_bar_set_value(bat_bar[i], 0, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(bat_bar[i], lv_color_hex(C_DIM), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bat_bar[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(bat_bar[i], 4, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bat_bar[i], lv_color_hex(C_MUTED), LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(bat_bar[i], LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_radius(bat_bar[i], 4, LV_PART_INDICATOR);

        bat_label[i] = make_label(box, &lv_font_montserrat_14, C_MUTED);
        lv_label_set_text(bat_label[i], "--");
        lv_obj_align(bat_label[i], LV_ALIGN_RIGHT_MID, -8, 0);
    }

    /* aviso curto com o nome do estilo escolhido (canto do cartão) */
    toast_label = make_label(card, &lv_font_montserrat_14, C_TEXT);
    lv_obj_align(toast_label, LV_ALIGN_TOP_RIGHT, -14, 12);
    lv_label_set_text(toast_label, "");
    lv_obj_add_flag(toast_label, LV_OBJ_FLAG_HIDDEN);
#endif

    /* ondas por tecla: círculos só com borda, criados por último para ficarem por cima */
    for (int i = 0; i < N_RIP; i++)
    {
        lv_obj_t *o = lv_obj_create(screen);
        lv_obj_remove_style_all(o);
        lv_obj_set_size(o, 8, 8);
        lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(o, 3, 0);
        lv_obj_set_style_border_color(o, lv_color_hex(C_BLUE), 0);
        lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
        rip[i].obj = o;
    }

    accent_now = lv_color_hex(C_BLUE);
    lv_timer_create(anim_timer_cb, 50, NULL);

    wk_layer_init();
    wk_wpm_init();
    wk_output_init();
    wk_bat_init();

    return screen;
}
