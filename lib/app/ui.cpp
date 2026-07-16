#include "ui.h"
#include "hal_display.h"
#include "hal_encoder.h"
#include "controle_temp.h"
#include "config.h"
#include <Arduino.h>
#include <string.h>
#include <stdint.h>

// ============================================================
// ESTADOS DA UI
// ============================================================
enum UIState {
    UI_RUN,
    UI_EDIT_SP,
    UI_PID_MENU,
    UI_PID_EDIT_KP,
    UI_PID_EDIT_KI,
    UI_PID_EDIT_KD
};

static UIState state = UI_RUN;
static uint8_t pid_selection = 0;  // 0=Kp, 1=Ki, 2=Kd

// ============================================================
// VARIÁVEIS DE CONTROLE
// ============================================================
// "setpoint"/"kp"/"ki"/"kd" (via controle_get_*) são sempre os valores
// CONFIRMADOS (aplicados de fato ao controlador / persistidos).
// As variáveis "draft_*" abaixo são rascunhos usados apenas enquanto o
// usuário está editando uma tela — só viram valor real ao confirmar
// (clique simples ou pressão longa). Cancelar (duplo clique) descarta
// o rascunho sem tocar no valor confirmado.
static float    setpoint = 250.0f;
static float    draft_setpoint = 250.0f;
static float    draft_kp = 0.0f;
static float    draft_ki = 0.0f;
static float    draft_kd = 0.0f;
static float    fan_speed = 100.0f;
static bool     blink_state = false;
static uint32_t last_blink = 0;

// ============================================================
// VARIÁVEIS PARA DETECÇÃO DE BOTÃO
// ============================================================
static bool     button_was_pressed = false;
static uint32_t button_press_time = 0;
static bool     button_hold_detected = false;
static uint32_t last_click_time = 0;
static int      pending_clicks = 0;

// Feedback visual imediato: o clique simples só é confirmado ~300ms
// depois do release (para dar tempo de detectar um possível duplo
// clique). Para a UI não parecer travada nesse intervalo, acendemos
// um indicador no instante em que o botão é PRESSIONADO, antes de
// sabermos que gesto será.
static bool     press_feedback_active = false;
static uint32_t press_feedback_time = 0;
#define PRESS_FEEDBACK_DURATION_MS 150

// ============================================================
// PROTÓTIPOS DAS FUNÇÕES
// ============================================================
static void draw_str(int x, int y, const char* s);
static void draw_int_small(int x, int y, int val, int digits);
static void draw_bar(int x, int y, int w, int h, int value, int segments);
static void draw_base_layout(int big_value, const char* status, bool blink);
static void draw_run_screen();
static void draw_edit_sp_screen();
static void draw_pid_menu_screen();
static void draw_pid_edit_screen(const char* name, float value);

static void on_single_click();
static void on_double_click();
static void on_long_press();
static void update_button_state();
static void process_encoder_delta(int delta);
static void handle_input();

// ============================================================
// AUXILIARES DE DESENHO
// ============================================================
static void draw_str(int x, int y, const char* s) {
    hal_display_font_small();
    hal_display_print_str(x, y, s);
}

static void draw_int_small(int x, int y, int val, int digits) {
    hal_display_font_small();
    char buf[8];
    int v = val;
    for (int i = digits-1; i >= 0; i--) {
        buf[i] = '0' + (v % 10);
        v /= 10;
    }
    buf[digits] = '\0';
    hal_display_print_str(x, y, buf);
}

// Formata um valor de ganho PID (0.00–99.99) como string, usando só
// aritmética inteira — sem dtostrf/sprintf("%f"). Em alguns toolchains
// embarcados (newlib-nano sem suporte a float no formatador de string,
// comum nesse tipo de core RISC-V/ARM para economizar flash), a
// formatação de float falha silenciosamente e só os caracteres literais
// do template (ex.: o ".") aparecem na tela — os dígitos somem. Essa
// função nunca depende disso.
static void format_gain(float value, char* buf, size_t bufsize) {
    if (value < 0) value = 0; // ganhos nunca são negativos (já garantido no clamp do encoder)
    if (value > 99.99f) value = 99.99f; // preserva o layout de 2 casas decimais
    int32_t scaled = (int32_t)(value * 100.0f + 0.5f); // arredonda para centésimos
    int32_t whole = scaled / 100;
    int32_t frac  = scaled % 100;

    char tmp[8];
    int i = 0;
    if (whole == 0) {
        tmp[i++] = '0';
    } else {
        char rev[6];
        int r = 0;
        while (whole > 0 && r < 5) {
            rev[r++] = '0' + (whole % 10);
            whole /= 10;
        }
        while (r > 0) tmp[i++] = rev[--r];
    }
    tmp[i++] = '.';
    tmp[i++] = '0' + (frac / 10);
    tmp[i++] = '0' + (frac % 10);
    tmp[i] = '\0';

    strncpy(buf, tmp, bufsize - 1);
    buf[bufsize - 1] = '\0';
}

static void draw_bar(int x, int y, int w, int h, int value, int segments) {
    int seg_w = (w - (segments-1)) / segments;
    int filled = (value * segments) / 100;
    for (int i = 0; i < segments; i++) {
        int bx = x + i*(seg_w+1);
        if (i < filled)
            hal_display_fill_rect(bx, y, seg_w, h);
        else
            hal_display_draw_rect(bx, y, seg_w, h);
    }
}

// Desenha o símbolo de grau (°) como um pequeno círculo vazado, pixel
// a pixel, no lugar do glifo da fonte. x,y = canto superior esquerdo
// do símbolo, no mesmo referencial de topo usado por hal_display_draw_char.
// "large" escolhe entre o tamanho usado junto à fonte grande do
// cabeçalho (6x6) e o usado junto à fonte pequena do rodapé (4x3).
static void draw_degree(int x, int y, bool large) {
    if (large) {
        hal_display_draw_pixel(x + 2, y);
        hal_display_draw_pixel(x + 3, y);
        hal_display_draw_pixel(x + 1, y + 1);
        hal_display_draw_pixel(x + 4, y + 1);
        hal_display_draw_pixel(x,     y + 2);
        hal_display_draw_pixel(x + 5, y + 2);
        hal_display_draw_pixel(x,     y + 3);
        hal_display_draw_pixel(x + 5, y + 3);
        hal_display_draw_pixel(x + 1, y + 4);
        hal_display_draw_pixel(x + 4, y + 4);
        hal_display_draw_pixel(x + 2, y + 5);
        hal_display_draw_pixel(x + 3, y + 5);
    } else {
        hal_display_draw_pixel(x + 1, y);
        hal_display_draw_pixel(x + 2, y);
        hal_display_draw_pixel(x,     y + 1);
        hal_display_draw_pixel(x + 3, y + 1);
        hal_display_draw_pixel(x + 1, y + 2);
        hal_display_draw_pixel(x + 2, y + 2);
    }
}

// ============================================================
// DESENHO DAS TELAS
// ============================================================
static void draw_base_layout(int big_value, const char* status, bool blink) {
    // ==================== METADE SUPERIOR ====================
    if (!blink || blink_state) {
        hal_display_set_font_scale(8);
        char buf[4];
        int v = big_value;
        for (int i = 2; i >= 0; i--) {
            buf[i] = '0' + (v % 10);
            v /= 10;
        }
        buf[3] = '\0';
        hal_display_print_str(2, 8, buf);
    }

    hal_display_set_font_scale(4);
    draw_degree(100, 2, true);
    hal_display_draw_char(112, 2, 'C');

    hal_display_font_small();
    int status_w = strlen(status) * 6;
    draw_str(128 - status_w - 2, 44, status);

    hal_display_draw_hline(0, 52, 128);

    // ==================== RODAPÉ ====================
    draw_int_small(1, 55, (int)setpoint, 3);
    draw_degree(18, 55, false);
    hal_display_draw_char(24, 55, 'C');

    hal_display_set_dimmed(true);
    hal_display_draw_vline(35, 53, 11);
    hal_display_set_dimmed(false);

    hal_display_draw_char(38, 55, 'P');
    draw_bar(45, 55, 38, 7, (int)controle_get_power(), 5);

    hal_display_set_dimmed(true);
    hal_display_draw_vline(88, 53, 11);
    hal_display_set_dimmed(false);

    hal_display_draw_char(91, 55, 'F');
    draw_bar(98, 55, 29, 7, (int)fan_speed, 5);

    hal_display_set_font_scale(1);
}

static void draw_run_screen() {
    int temp = (int)controle_get_temp();
    const char* status;
    if (controle_tem_falha_termopar()) {
        status = "ERR";
    } else if (controle_is_standby()) {
        status = "STOP";
    } else {
        status = "RUN";
    }
    draw_base_layout(temp, status, controle_tem_falha_termopar());
}

static void draw_edit_sp_screen() {
    // Mostra o RASCUNHO sendo editado (draft_setpoint) piscando no número
    // grande. O rodapé, desenhado por draw_base_layout a partir de
    // "setpoint", continua mostrando o valor CONFIRMADO até o usuário
    // clicar para confirmar — assim dá pra comparar valor antigo x novo
    // e cancelar (2x clique) não deixa a tela "mentindo" sobre o setpoint.
    draw_base_layout((int)draft_setpoint, "SET", true);
}

static void draw_pid_menu_screen() {
    draw_str(5, 10, "AJUSTAR PID");
    hal_display_draw_hline(0, 20, 128);

    const char* names[] = {"Kp", "Ki", "Kd"};

    // Usar escala 4 (profont22) que contém letras
    hal_display_set_font_scale(4);
    int name_w = strlen(names[pid_selection]) * 11; // largura aprox. por caractere
    int name_x = (128 - name_w) / 2;
    hal_display_print_str(name_x, 34, names[pid_selection]);

    hal_display_font_small();
    // y=53 fica dentro dos 64px do OLED (fonte pequena tem ascent de
    // 7px, então baseline=60) e logo abaixo do nome do parâmetro
    // (que termina em ~y=52). Texto limitado a 20 caracteres (120px)
    // para caber nos 128px de largura, a partir de x=2.
    draw_str(2, 53, "Clique:edita 2x:sai");
}

static void draw_pid_edit_screen(const char* name, float value) {
    draw_str(10, 10, "EDITAR ");
    draw_str(50, 10, name);
    hal_display_draw_hline(0, 20, 128);

    hal_display_font_large();
    int x = (128 - 70)/2;
    char buf[10];
    format_gain(value, buf, sizeof(buf));
    // Essa fonte (logisoso24) tem ascent de 24px + descent de 6px
    // (30px de altura total). y=22 (logo após a linha em y=20) deixa
    // o glifo terminar em y=52, com espaço suficiente para o rodapé
    // (~9px) abaixo dele.
    hal_display_print_str(x, 22, buf);
    hal_display_font_small();

    // Mesmo layout de rodapé do menu PID: y=53, texto limitado a 20
    // caracteres (120px) para caber na largura do display.
    draw_str(2, 53, "Clique:ok 2x:cancela");
}

// ============================================================
// AÇÕES DOS CLIQUES
// ============================================================
static void on_single_click() {
    DBG_PRINTLN("[ui] clique simples");
    switch (state) {
        case UI_RUN:
            draft_setpoint = setpoint;   // inicia o rascunho a partir do valor confirmado
            state = UI_EDIT_SP;
            break;
        case UI_EDIT_SP:
            // CONFIRMA: só agora o rascunho vira o valor de verdade.
            setpoint = draft_setpoint;
            controle_set_temp(setpoint);
            state = UI_RUN;
            break;
        case UI_PID_MENU:
            if (pid_selection == 0) {
                draft_kp = controle_get_kp();
                state = UI_PID_EDIT_KP;
            } else if (pid_selection == 1) {
                draft_ki = controle_get_ki();
                state = UI_PID_EDIT_KI;
            } else {
                draft_kd = controle_get_kd();
                state = UI_PID_EDIT_KD;
            }
            break;
        case UI_PID_EDIT_KP:
            // CONFIRMA Kp.
            controle_set_kp(draft_kp);
            state = UI_PID_MENU;
            break;
        case UI_PID_EDIT_KI:
            // CONFIRMA Ki.
            controle_set_ki(draft_ki);
            state = UI_PID_MENU;
            break;
        case UI_PID_EDIT_KD:
            // CONFIRMA Kd.
            controle_set_kd(draft_kd);
            state = UI_PID_MENU;
            break;
    }
    DBG_PRINT("[ui] novo estado=");
    DBG_PRINTLN(state);
}

static void on_double_click() {
    DBG_PRINTLN("[ui] clique duplo");
    switch (state) {
        case UI_RUN:
            state = UI_PID_MENU;
            break;
        case UI_EDIT_SP:
            // CANCELA: o rascunho (draft_setpoint) é descartado.
            // "setpoint" (confirmado) nunca foi tocado, então a tela
            // RUN volta a mostrar o valor de antes, coerente com o que
            // está de fato no controlador.
            state = UI_RUN;
            break;
        case UI_PID_MENU:
            state = UI_RUN;
            break;
        case UI_PID_EDIT_KP:
        case UI_PID_EDIT_KI:
        case UI_PID_EDIT_KD:
            // CANCELA: draft_kp/ki/kd descartado, controle_set_* nunca
            // é chamado aqui.
            state = UI_PID_MENU;
            break;
    }
    DBG_PRINT("[ui] novo estado=");
    DBG_PRINTLN(state);
}

static void on_long_press() {
    DBG_PRINTLN("[ui] pressao longa");
    switch (state) {
        case UI_RUN:
            break;
        case UI_EDIT_SP:
            // CONFIRMA (forma alternativa ao clique simples).
            setpoint = draft_setpoint;
            controle_set_temp(setpoint);
            state = UI_RUN;
            break;
        case UI_PID_MENU:
            state = UI_RUN;
            break;
        case UI_PID_EDIT_KP:
            // CONFIRMA Kp (forma alternativa ao clique simples).
            controle_set_kp(draft_kp);
            state = UI_PID_MENU;
            break;
        case UI_PID_EDIT_KI:
            controle_set_ki(draft_ki);
            state = UI_PID_MENU;
            break;
        case UI_PID_EDIT_KD:
            controle_set_kd(draft_kd);
            state = UI_PID_MENU;
            break;
    }
    DBG_PRINT("[ui] novo estado=");
    DBG_PRINTLN(state);
}

// ============================================================
// ATUALIZAÇÃO DO ESTADO DO BOTÃO (usa HAL)
// ============================================================
static void update_button_state() {
    bool button_is_pressed = hal_encoder_button_is_pressed();

    if (button_is_pressed && !button_was_pressed) {
        button_press_time = millis();
        button_hold_detected = false;
        // Acende o indicador imediatamente ao detectar o toque, antes
        // de sabermos se será clique simples, duplo ou longo.
        press_feedback_active = true;
        press_feedback_time = millis();
    }
    else if (!button_is_pressed && button_was_pressed) {
        uint32_t duration = millis() - button_press_time;
        
        if (duration < 500) {
            uint32_t now = millis();
            if (now - last_click_time < 300) {
                pending_clicks = 0;
                on_double_click();
            } else {
                pending_clicks = 1;
                last_click_time = now;
            }
        } else {
            on_long_press();
        }
    }
    else if (button_is_pressed && button_was_pressed) {
        if (!button_hold_detected && (millis() - button_press_time >= 500)) {
            button_hold_detected = true;
        }
    }

    button_was_pressed = button_is_pressed;

    if (pending_clicks == 1 && (millis() - last_click_time > 300)) {
        pending_clicks = 0;
        on_single_click();
    }
}

// ============================================================
// PROCESSAMENTO DO ENCODER
// ============================================================
static void process_encoder_delta(int delta) {
    DBG_PRINT("[ui] encoder delta=");
    DBG_PRINT(delta);
    DBG_PRINT(" estado=");
    DBG_PRINTLN(state);

    switch (state) {
        case UI_RUN: {
            float novo_desejado = controle_get_fan_desejado() + delta * 5.0f;
            if (novo_desejado < FAN_MIN_SPEED_ENCODER) novo_desejado = FAN_MIN_SPEED_ENCODER;
            if (novo_desejado > 100.0f) novo_desejado = 100.0f;
            controle_set_fan(novo_desejado);
            break;
        }

        case UI_EDIT_SP:
            draft_setpoint += delta * 5.0f;
            if (draft_setpoint < 50) draft_setpoint = 50;
            if (draft_setpoint > 450) draft_setpoint = 450;
            break;

        case UI_PID_MENU:
            {
                int new_sel = (int)pid_selection + delta;
                new_sel = new_sel % 3;
                if (new_sel < 0) new_sel += 3;
                pid_selection = (uint8_t)new_sel;
            }
            break;

        case UI_PID_EDIT_KP: {
            draft_kp += delta * 0.1f;
            if (draft_kp < 0.0f) draft_kp = 0.0f;
            break;
        }
        case UI_PID_EDIT_KI: {
            draft_ki += delta * 0.01f;
            if (draft_ki < 0.0f) draft_ki = 0.0f;
            break;
        }
        case UI_PID_EDIT_KD: {
            draft_kd += delta * 0.01f;
            if (draft_kd < 0.0f) draft_kd = 0.0f;
            break;
        }
    }
}

static void handle_input() {
    update_button_state();

    if (press_feedback_active && (millis() - press_feedback_time > PRESS_FEEDBACK_DURATION_MS)) {
        press_feedback_active = false;
    }

    int delta = hal_encoder_get_delta();
    if (delta != 0) {
        process_encoder_delta(delta);
    }

    if (millis() - last_blink > 500) {
        last_blink = millis();
        blink_state = !blink_state;
    }
}

// ============================================================
// INIT / LOOP
// ============================================================
void ui_init() {
    hal_display_init();
    hal_encoder_init();
    setpoint = controle_get_setpoint();
    draft_setpoint = setpoint;
    draft_kp = controle_get_kp();
    draft_ki = controle_get_ki();
    draft_kd = controle_get_kd();
    fan_speed = controle_get_fan();
    state = UI_RUN;
    button_was_pressed = hal_encoder_button_is_pressed();
    DBG_PRINT("[ui] init concluido, setpoint=");
    DBG_PRINT(setpoint);
    DBG_PRINT(" fan=");
    DBG_PRINTLN(fan_speed);
}

void ui_update() {
    // fan_speed é só o valor exibido na barra da tela principal: sempre
    // o fan efetivamente aplicado (controle_get_fan()), já considerando
    // as travas de segurança vigentes. A intenção do usuário (o que ele
    // pediu no encoder) vive separada em controle_get_fan_desejado() e
    // é a base usada em process_encoder_delta() para novos ajustes —
    // por isso um ajuste do usuário nunca se perde mesmo quando uma
    // trava de segurança está fazendo o fan real divergir do pedido.
    fan_speed = controle_get_fan();

    handle_input();

    hal_display_begin();
    do {
        switch (state) {
            case UI_RUN:
                draw_run_screen();
                break;
            case UI_EDIT_SP:
                draw_edit_sp_screen();
                break;
            case UI_PID_MENU:
                draw_pid_menu_screen();
                break;
            case UI_PID_EDIT_KP:
                draw_pid_edit_screen("Kp", draft_kp);
                break;
            case UI_PID_EDIT_KI:
                draw_pid_edit_screen("Ki", draft_ki);
                break;
            case UI_PID_EDIT_KD:
                draw_pid_edit_screen("Kd", draft_kd);
                break;
        }

        // Indicador de "toque recebido": um quadradinho numa faixa
        // livre em TODAS as telas (x=118-127, y=24-32) — confirmado
        // contra as métricas reais das fontes U8g2 usadas aqui para
        // não sobrepor o "°C" (que ocupa x=100-124, y=2-20) nem o
        // status RUN/SET/ERR (x=108-126, y=44-53). Aceso por
        // PRESS_FEEDBACK_DURATION_MS a partir do instante em que o
        // botão foi pressionado.
        if (press_feedback_active) {
            hal_display_fill_rect(120, 26, 6, 6);
        }
    } while (hal_display_next());
}