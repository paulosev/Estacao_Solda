#pragma once

#include <stdint.h>

/*
 * ================= CONFIGURAÇÃO DE HARDWARE =================
 * Pinagem conforme "IO List v2.0 - Estação de solda" (CH32V303CBT6).
 */

/*
 * ================= DEBUG =================
 * DBG_PRINT/DBG_PRINTLN encapsulam Serial.print/Serial.println.
 * Com STATION_DEBUG definida (build_flags do platformio.ini), viram
 * chamadas reais à Serial. Sem a flag, viram no-op — nenhum código de
 * debug entra no binário de produção.
 */
#ifdef STATION_DEBUG
    #define DBG_PRINT(...)   Serial.print(__VA_ARGS__)
    #define DBG_PRINTLN(...) Serial.println(__VA_ARGS__)
#else
    #define DBG_PRINT(...)
    #define DBG_PRINTLN(...)
#endif

// Pino que controla o TRIAC / resistência (via MOC3443)
#define PIN_TRIAC        PB0

// PWM do FAN (alta frequência)
#define PIN_FAN_PWM      PA14

// Entrada ADC do termopar da pistola (T-IN, via amplificador MCP6022)
#define PIN_TERMOPAR     PA0

// Entrada ADC do NTC / temperatura ambiente (T-AMB)
#define PIN_NTC          PA1

// Chave magnética (SW-T). Pull-up de 10k (R4) e filtro RC (R5/C6) já
// existem no hardware — o pull-up interno do MCU (INPUT_PULLUP, em
// hal_io.cpp) é redundante com o R4 externo, mas inofensivo.
#define PIN_CHAVE        PB10

// Display I2C
#define PIN_I2C_SCL      PB6
#define PIN_I2C_SDA      PB7

// Encoder rotativo (EC11)
#define PIN_ENC_CLK      PA6  // E-CLK (rotação)
#define PIN_ENC_DT       PA7  // E-DT  (sentido de rotação)
#define PIN_ENC_SW       PB1  // E-SW  (botão)

// Serial: o firmware usa Serial via USB (CDC/TinyUSB, ver build_flags em
// platformio.ini). PA9/PA10 (UART) não são usados no código atual.


/*
 * ================= PERSISTÊNCIA (hal_flash) =================
 * Página de flash reservada para configuração persistente
 * (setpoint, Kp, Ki, Kd). Precisa bater exatamente com a reserva
 * feita no linker script do core (Link_D8.ld) — lá o tamanho da
 * região FLASH foi reduzido de 128K para 124K para deixar esta
 * página de fora da área que o linker pode usar para código/dados,
 * garantindo que um erase+regravação desta página nunca corrompa
 * o firmware.
 *
 * Endereço = FLASH_BASE (0x08000000) + 124K = 0x0801F000
 * (último page de 4K dos 128K totais do CH32V303CBT6)
 */
#define FLASH_CONFIG_PAGE_ADDR   ((uint32_t)0x0801F000)
#define FLASH_CONFIG_PAGE_SIZE   ((uint32_t)4096)


/*
 * ================= PARÂMETROS DE CONTROLE =================
 */

// Temperatura abaixo da qual o fan pode parar
#define TEMP_MIN_FAN_STOP    70.0f

// Acima disso o fan nunca pode ficar lento (segurança)
#define TEMP_MIN_FAN_SAFE    300.0f

// Velocidade mínima do fan quando a temperatura está acima de
// TEMP_MIN_FAN_SAFE. Especificação do fabricante do heater: acima de
// 300°C o fan deve permanecer no nível 5/5 (máximo), evitando dano
// ao elemento resistivo por falta de refrigeração.
#define FAN_MIN_SPEED_HIGH_TEMP  100.0f

// Piso mínimo de fan ajustável pelo usuário via encoder (tela principal).
// O usuário nunca consegue pedir menos que isso manualmente; o fan só
// fica abaixo deste valor por ação das travas de segurança acima.
#define FAN_MIN_SPEED_ENCODER    20.0f

// Período do loop de controle em ms (10 Hz)
#define CONTROLE_PERIODO_MS  100


/*
 * ================= PID =================
 * Ajustar via autotune idealmente
 */

#define PID_KP  2.0f
#define PID_KI  0.4f
#define PID_KD  0.8f


/*
 * ================= ADC =================
 */

#define ADC_MAX        4095.0f   // 12 bits
#define VREF           3.3f


/*
 * ================= TERMOPAR =================
 * Amplificador MCP6022, ganho = 1 + R10/R9 = 1 + 300k/1.8k = 167.7
 *
 * Termopar tipo K: ~41 uV/°C
 * V_out = T * 41e-6 * 167.7 = T * 6.876e-3  V/°C
 * TERMOPAR_COEF = 1 / 6.876e-3 = 145.5 °C/V (na saída do amp)
 *
 * Ajustar empiricamente com ponto de referência conhecido!
 */

#define TERMOPAR_COEF       145.5f       // °C/V na saída do amp

// Offset de saída do amp-op com T-Sense em 0V, específico desta placa.
// Subtraído da tensão lida antes de aplicar TERMOPAR_COEF.
#define TERMOPAR_OFFSET_V   0.137f       // V

// Limites ADC para detecção de falha do termopar
// > 3900 → entrada puxada para 3.3V pelo pull-up R10 (termopar aberto)
// < 5    → curto ou inversão de polaridade
#define TERMOPAR_ADC_MAX    4000
#define TERMOPAR_ADC_MIN    5


/*
 * ================= NTC =================
 * Divisor: +3.3V → R11 (10k) → nó T-AMB → RT1 NTC (10k) → GND
 * NTC no lado baixo do divisor → formula: r = R_pullup * v / (VREF - v)
 */

#define NTC_BETA       3950.0f
#define NTC_R0         10000.0f
#define NTC_T0         298.15f   // 25°C em Kelvin
#define NTC_PULLUP     10000.0f  // R11 = 10k


/*
 * ================= SIGMA-DELTA =================
 */

#define SIGMA_LIMITE   100.0f


/*
 * ================= FEEDFORWARD =================
 * Compensa a perda de calor causada pelo fluxo de ar do fan,
 * proporcional à demanda de potência do PID: quando o PID pede
 * power=0 (setpoint atingido ou excedido), o feedforward também
 * vai a zero, evitando aquecimento fora da malha de controle.
 *
 * feedforward = min(fan_norm * FF_K_FAN * 100, FF_MAX)
 * power_comp  = power + feedforward * (power / 100)
 *
 * Ajustar empiricamente.
 *
 * FF_K_TEMP reservado para um termo adicional de compensação por
 * setpoint, a ser somado seguindo a mesma lógica de escala por
 * demanda usada para FF_K_FAN.
 */

#define FF_K_TEMP      0.05f    // reservado
#define FF_K_FAN       0.20f    // fan full → contribui até 20% (limitado por FF_MAX)
#define FF_MAX         40.0f    // teto do feedforward (%)
