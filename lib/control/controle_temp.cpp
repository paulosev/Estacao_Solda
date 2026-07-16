#include "controle_temp.h"
#include "hal_io.h"
#include "hal_flash.h"
#include "config.h"
#include <QuickPID.h>
#include <Arduino.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

// ============================================================
// PERSISTÊNCIA — layout gravado na página de flash reservada
// (ver hal_flash.h/.cpp e Link_D8.ld).
// ============================================================
#define CONFIG_MAGIC_VALUE  0xA5A5

struct ConfigData {
    uint16_t magic;
    float    setpoint;
    float    kp;
    float    ki;
    float    kd;
    uint32_t crc;   // CRC32 dos campos acima (magic..kd), calculado antes de gravar
};
// fan NÃO entra aqui de propósito — ver comentário na declaração
// de "fan" logo abaixo.

// CRC32 simples (sem tabela, para economizar flash), polinômio
// padrão 0xEDB88320. Usado para detectar gravação incompleta na
// flash (ex.: queda de energia no meio de um hal_flash_write) e
// cair nos valores padrão em vez de carregar lixo.
static uint32_t crc32_calc(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (~(crc & 1u) + 1u));
        }
    }
    return ~crc;
}

// ============================================================
// VARIÁVEIS
// ============================================================
static float temp = 25.0f;
static float temp_filtrada = 25.0f;
static float setpoint = 200.0f;
static float power = 0.0f;
static float kp = 2.0f;
static float ki = 0.5f;
static float kd = 1.0f;

// PID
static float input, output, set;
QuickPID pid(&input, &output, &set, kp, ki, kd, QuickPID::Action::direct);

// Sigma-delta
static float acumulador = 0.0f;

// Fan (0–100%)
// Propositalmente NÃO persistido na flash: é o controle mais ajustado
// da interface (muda a cada detent do encoder, sem tela de confirmação),
// então seria o maior gerador de desgaste de escrita da flash. Como já
// existe uma trava de segurança (TEMP_MIN_FAN_SAFE/FAN_MIN_SPEED_HIGH_TEMP)
// que força o fan ao máximo sempre que a temperatura está alta,
// independente do valor salvo, não persistir o fan não compromete a
// segurança — e cada boot já começa no jeito mais seguro (vazão máxima).
//
// Duas variáveis com papéis distintos:
// - fan_desejado: a vontade do usuário, definida via encoder/controle_set_fan().
//   É a única fonte de verdade da intenção do usuário; nenhuma trava de
//   segurança escreve nela, então o valor pedido nunca se perde.
// - fan: o que de fato sai no PWM. Recalculado do zero a cada ciclo de
//   controle_update() a partir de fan_desejado + as travas de segurança
//   vigentes naquele instante — nunca acumula estado de ciclos anteriores.
//   É o valor exibido na UI (controle_get_fan()).
static float fan_desejado = 100.0f;
static float fan = 100.0f;

// Standby
static bool standby = false;

// Falha do termopar (aberto ou em curto)
static bool falha_termopar = false;

// Debug: temporizador do print periodico de status
static uint32_t debug_last_print = 0;

// ============================================================
// FUNÇÕES INTERNAS DE PERSISTÊNCIA
// ============================================================
static void load_settings() {
    ConfigData cfg;

    if (!hal_flash_read(0, &cfg, sizeof(cfg))) {
        DBG_PRINTLN("[controle] falha ao ler pagina de config, usando valores padrao");
        return;
    }

    if (cfg.magic != CONFIG_MAGIC_VALUE) {
        DBG_PRINTLN("[controle] flash sem configuracao salva, usando valores padrao");
        // Primeira execução (página apagada/nova): mantém os padrões já definidos
        return;
    }

    uint32_t crc_calc = crc32_calc((const uint8_t*)&cfg, offsetof(ConfigData, crc));
    if (crc_calc != cfg.crc) {
        // Gravação incompleta (ex.: queda de energia no meio do write
        // anterior) — não confia em nenhum campo, usa os padrões.
        DBG_PRINTLN("[controle] configuracao na flash com CRC invalido, usando valores padrao");
        return;
    }

    DBG_PRINTLN("[controle] carregando configuracao da flash");

    if (!isnan(cfg.setpoint) && cfg.setpoint >= 50.0f && cfg.setpoint <= 450.0f) setpoint = cfg.setpoint;

    // Fan NÃO é persistido (ver comentário na declaração de "fan" logo
    // acima): sempre inicia no valor padrão definido em código
    // (atualmente 100% — vazão máxima, o boot mais seguro).

    if (!isnan(cfg.kp) && cfg.kp >= 0.0f) kp = cfg.kp;
    if (!isnan(cfg.ki) && cfg.ki >= 0.0f) ki = cfg.ki;
    if (!isnan(cfg.kd) && cfg.kd >= 0.0f) kd = cfg.kd;

    // Atualiza os parâmetros do PID com os valores carregados
    pid.SetTunings(kp, ki, kd);
}

static void save_all_settings() {
    ConfigData cfg;
    memset(&cfg, 0, sizeof(cfg));  // zera padding do struct p/ CRC determinístico
    cfg.magic    = CONFIG_MAGIC_VALUE;
    cfg.setpoint = setpoint;
    // Fan de propósito não é gravado aqui — ver comentário acima.
    cfg.kp = kp;
    cfg.ki = ki;
    cfg.kd = kd;
    cfg.crc = crc32_calc((const uint8_t*)&cfg, offsetof(ConfigData, crc));

    if (!hal_flash_write(&cfg, sizeof(cfg))) {
        DBG_PRINTLN("[controle] falha ao gravar configuracao na flash");
        return;
    }
    DBG_PRINTLN("[controle] configuracao salva na flash");
}

// ============================================================
// CONVERSÕES ADC → TEMPERATURA
// ============================================================
static float adc_to_temp(uint16_t adc) {
    float voltage = (adc / ADC_MAX) * VREF;

    // Remove o offset de saída do amp-op medido com T-Sense em 0V.
    float voltage_corrigida = voltage - TERMOPAR_OFFSET_V;
    if (voltage_corrigida < 0.0f) voltage_corrigida = 0.0f;

    // Converte para °C usando o ganho do amplificador (TERMOPAR_COEF).
    // Este valor é a diferença de temperatura relativa à junção fria;
    // é somado a temp_ntc() em controle_update() para compor a
    // temperatura absoluta.
    float temp = voltage_corrigida * TERMOPAR_COEF;
    return temp;
}

static float ntc_to_temp(uint16_t adc) {
    float voltage = (adc / ADC_MAX) * VREF;

    // Evita divisão por zero/valores inválidos (ADC saturado ou NTC aberto)
    if (voltage <= 0.001f || voltage >= (VREF - 0.001f)) {
        return NAN;
    }

    // Divisor: +3.3V -> R11 (pullup) -> nó lido pelo ADC -> RT1 (NTC) -> GND
    float r_ntc = NTC_PULLUP * voltage / (VREF - voltage);

    // Equação de Beta (Steinhart-Hart simplificada):
    // 1/T = 1/T0 + (1/beta) * ln(R/R0)
    float inv_t = (1.0f / NTC_T0) + (1.0f / NTC_BETA) * logf(r_ntc / NTC_R0);
    float temp_kelvin = 1.0f / inv_t;
    float temp_celsius = temp_kelvin - 273.15f;

    return temp_celsius;
}

// ============================================================
// DETECÇÃO DE FALHA DO TERMOPAR
// ============================================================
// adc_tc > TERMOPAR_ADC_MAX  -> entrada puxada para 3.3V pelo pull-up R11
//                                (termopar aberto/desconectado)
// adc_tc < TERMOPAR_ADC_MIN  -> curto ou inversão de polaridade
static bool checar_falha_termopar(uint16_t adc_tc) {
    return (adc_tc > TERMOPAR_ADC_MAX) || (adc_tc < TERMOPAR_ADC_MIN);
}

// ============================================================
// FILTRO EXPONENCIAL
// ============================================================
static float filtro(float in) {
    const float alpha = 0.1f;
    temp_filtrada += alpha * (in - temp_filtrada);
    return temp_filtrada;
}

// ============================================================
// INIT
// ============================================================
void controle_init() {
    load_settings();   // Carrega configurações salvas na flash
    pid.SetMode(QuickPID::Control::automatic);
    pid.SetOutputLimits(0.0f, 100.0f);

    DBG_PRINTLN("[controle] init concluido");
    DBG_PRINT("[controle] setpoint=");   DBG_PRINT(setpoint);
    DBG_PRINT(" fan=");                  DBG_PRINT(fan);
    DBG_PRINT(" kp=");                   DBG_PRINT(kp);
    DBG_PRINT(" ki=");                   DBG_PRINT(ki);
    DBG_PRINT(" kd=");                   DBG_PRINTLN(kd);
}

// ============================================================
// LOOP PRINCIPAL
// ============================================================
void controle_update() {
    // Leitura ADC
    uint16_t adc_tc  = hal_adc_termopar();
    uint16_t adc_ntc = hal_adc_ntc();

    // Checagem de segurança: termopar aberto ou em curto.
    // Corta o TRIAC imediatamente, antes de qualquer outra lógica, pois
    // uma leitura de temperatura inválida não pode ser usada para
    // decidir se o aquecimento continua ligado.
    bool falha_anterior = falha_termopar;
    falha_termopar = checar_falha_termopar(adc_tc);
    if (falha_termopar != falha_anterior) {
        DBG_PRINT("[controle] falha_termopar mudou para ");
        DBG_PRINT(falha_termopar ? "TRUE" : "FALSE");
        DBG_PRINT(" (adc_tc=");
        DBG_PRINT(adc_tc);
        DBG_PRINTLN(")");
    }
    if (falha_termopar) {
        power = 0.0f;
        acumulador = 0.0f;
        hal_triac_write(false);

        // Mantém o fan ligado para dissipar calor residual com segurança
        fan = 100.0f;
        hal_fan_write(1000);

        // Mantém o último valor válido de 'input' (não atualiza com
        // leitura inválida), para uma transição suave quando o
        // termopar voltar a funcionar.
        return;
    }

    float temp_tc  = adc_to_temp(adc_tc);
    float temp_ntc = ntc_to_temp(adc_ntc);

    // Se o NTC falhar (aberto/curto), assume 25°C em vez de propagar NAN
    if (isnan(temp_ntc)) {
        temp_ntc = 25.0f;
    }

    // Compensação de junta fria
    temp = temp_tc + temp_ntc;

    // Filtro
    input = filtro(temp);

    // Chave magnética do suporte (reed switch, puxa para GND quando fechada):
    // hal_chave_ligada()==true  → pistola ENCAIXADA no suporte → desliga a
    //                              resistência (heater a 0%); o fan continua
    //                              girando e só é cortado pela trava de
    //                              segurança abaixo de TEMP_MIN_FAN_STOP.
    // hal_chave_ligada()==false → pistola EM USO → aquece até o setpoint
    //                              configurado pelo usuário.
    if (hal_chave_ligada()) {
        standby = true;
        set = 0.0f;
    } else {
        standby = false;
        set = setpoint;
    }

    if (standby) {
        // Corte direto: não passa pelo PID nem pelo feedforward. Isso
        // evita que uma leitura ruim de sensor (ex.: NTC desconectado)
        // sature a saída do PID e ligue o heater mesmo com a pistola
        // no suporte. O termo integral do PID fica congelado (não
        // acumula) enquanto standby estiver ativo.
        power = 0.0f;
        acumulador = 0.0f;
        hal_triac_write(false);
    } else {
        // PID
        pid.Compute();
        power = output;

        // Feedforward pelo fan: compensa a perda de calor por fluxo de ar
        // mais forte, escalado pela demanda real do PID — quando o PID
        // pede power=0 (setpoint atingido), o feedforward também vai a
        // zero, evitando aquecimento fora da malha de controle.
        float feedforward = (fan / 100.0f) * FF_K_FAN * 100.0f;
        if (feedforward > FF_MAX) feedforward = FF_MAX;

        float power_comp = power + feedforward * (power / 100.0f);
        if (power_comp > 100.0f) power_comp = 100.0f;

        // Sigma-delta
        acumulador += power_comp;
        if (acumulador >= 100.0f) {
            hal_triac_write(true);
            acumulador -= 100.0f;
        } else {
            hal_triac_write(false);
        }
    }

    // Fan aplicado: recalculado do zero a cada ciclo a partir da vontade
    // do usuário (fan_desejado) e das travas de segurança vigentes neste
    // instante. Nunca acumula estado de ciclos anteriores — assim, assim
    // que uma trava deixa de valer, o fan volta a refletir fan_desejado
    // no ciclo seguinte, sem precisar de nenhuma lógica de "restaurar".
    float fan_calculado = fan_desejado;

    // Acima de TEMP_MIN_FAN_SAFE, o fan não pode cair abaixo do nível
    // máximo (especificação do fabricante do heater).
    if (input > TEMP_MIN_FAN_SAFE && fan_calculado < FAN_MIN_SPEED_HIGH_TEMP)
        fan_calculado = FAN_MIN_SPEED_HIGH_TEMP;

    // Com a pistola no suporte (standby) e já fria (abaixo de
    // TEMP_MIN_FAN_STOP), não há mais nada a dissipar — o fan pode parar.
    // Fora do standby (pistola em uso, heater podendo estar em potência
    // plena) o fan nunca é zerado por temperatura baixa.
    if (standby && input < TEMP_MIN_FAN_STOP)
        fan_calculado = 0.0f;

    fan = fan_calculado;

    uint16_t fan_pwm = (uint16_t)(fan * 10.0f);  // 0..100% → 0..1000 permil
    hal_fan_write(fan_pwm);

    // Print periódico de status (throttled a 500ms para não saturar a serial)
    if (millis() - debug_last_print >= 500) {
        debug_last_print = millis();
        DBG_PRINT("[controle] adc_tc=");   DBG_PRINT(adc_tc);
        DBG_PRINT(" adc_ntc=");            DBG_PRINT(adc_ntc);
        DBG_PRINT(" temp_tc=");            DBG_PRINT(temp_tc);
        DBG_PRINT(" temp_ntc=");           DBG_PRINT(temp_ntc);
        DBG_PRINT(" temp=");               DBG_PRINT(temp);
        DBG_PRINT(" input=");              DBG_PRINT(input);
        DBG_PRINT(" set=");                DBG_PRINT(set);
        DBG_PRINT(" power=");              DBG_PRINT(power);
        DBG_PRINT(" fan=");                DBG_PRINT(fan);
        DBG_PRINT(" standby=");            DBG_PRINTLN(standby ? "1" : "0");
    }
}

// ============================================================
// GET/SET (com persistência automática)
// ============================================================
void controle_set_temp(float t) {
    if (setpoint != t) {
        setpoint = t;
        DBG_PRINT("[controle] novo setpoint=");
        DBG_PRINTLN(setpoint);
        save_all_settings();
    }
}

float controle_get_setpoint() {
    return setpoint;
}

float controle_get_temp() {
    return input;
}

float controle_get_power() {
    return power;
}

void controle_set_fan(float f) {
    if (f < 0.0f) f = 0.0f;
    if (f > 100.0f) f = 100.0f;

    if (fan_desejado != f) {
        fan_desejado = f;
        DBG_PRINT("[controle] novo fan_desejado=");
        DBG_PRINTLN(fan_desejado);
        // fan_desejado não é persistido — ver comentário na declaração
        // de "fan_desejado"/"fan" logo acima. O valor aplicado (fan) é
        // recalculado a partir daqui no próximo ciclo de controle_update().
    }
}

float controle_get_fan() {
    return fan;
}

float controle_get_fan_desejado() {
    return fan_desejado;
}

bool controle_is_standby() {
    return standby;
}

bool controle_tem_falha_termopar() {
    return falha_termopar;
}

void controle_set_kp(float sp_kp) {
    if (kp != sp_kp) {
        kp = sp_kp;
        pid.SetTunings(kp, ki, kd);
        DBG_PRINT("[controle] novo kp=");
        DBG_PRINTLN(kp);
        save_all_settings();
    }
}

void controle_set_ki(float sp_ki) {
    if (ki != sp_ki) {
        ki = sp_ki;
        pid.SetTunings(kp, ki, kd);
        DBG_PRINT("[controle] novo ki=");
        DBG_PRINTLN(ki);
        save_all_settings();
    }
}

void controle_set_kd(float sp_kd) {
    if (kd != sp_kd) {
        kd = sp_kd;
        pid.SetTunings(kp, ki, kd);
        DBG_PRINT("[controle] novo kd=");
        DBG_PRINTLN(kd);
        save_all_settings();
    }
}

float controle_get_kp() { 
    return kp;
}

float controle_get_ki() { 
    return ki; 
}

float controle_get_kd() { 
    return kd; 
}