#pragma once
#include <stdint.h>

/*
 * ============================================================
 * HAL ENCODER (EC11)
 * ============================================================
 *
 * Responsável por:
 *  - Ler rotação (incremento/decremento)
 *  - Detectar clique do botão
 */
// Inicializa o encoder (chamado no setup)
void hal_encoder_init();
// Retorna o incremento/decremento acumulado desde a última chamada (consome o evento)
int  hal_encoder_get_delta();
// Verifica se o botão do encoder está pressionado (sem consumir o evento)
bool hal_encoder_button_is_pressed();