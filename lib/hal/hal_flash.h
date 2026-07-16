#pragma once

/*
 * ============================================================
 * hal_flash — persistência em página de flash de programa
 * ============================================================
 * Grava numa página comum de flash de programa (4KB nesta série),
 * reservada explicitamente no linker script (Link_D8.ld) para
 * nunca ser usada por código/dados do firmware. Não usa Option
 * Bytes: no CH32V30x o bloco de Option Bytes só tem 2 bytes livres
 * para uso do usuário (Data0/Data1) — todo o resto é proteção de
 * leitura/escrita e configuração de boot/watchdog do próprio chip,
 * então não há espaço ali para um struct de configuração.
 *
 * Uso: só array de bytes bruto. Quem decide o que grava ali (struct,
 * magic, CRC) é a camada de controle (controle_temp.cpp) — o HAL
 * não sabe o que é "setpoint" ou "kp".
 */

#include <stdint.h>
#include <stddef.h>

// Lê 'len' bytes da página de config a partir de 'offset', para 'dst'.
// 'offset' é relativo ao início da página reservada (0 = primeiro
// byte da página). Não requer unlock/erase — leitura é sempre segura.
// Retorna false se offset/len ultrapassarem o tamanho da página.
bool hal_flash_read(uint32_t offset, void* dst, size_t len);

// Apaga a página inteira e regrava 'len' bytes de 'src' a partir do
// início dela (offset 0). Operação bloqueante (alguns ms) — interrupções
// são desabilitadas internamente durante o erase+program para evitar
// que o loop de controle rode com timing indefinido no meio da
// operação. Retorna false se 'len' ultrapassar o tamanho da página
// ou se algum passo do erase/program falhar.
bool hal_flash_write(const void* src, size_t len);

// Diagnóstico: imprime via Serial (DBG_PRINT) o conteúdo atual dos
// Option Bytes do chip (RDPR/USER/Data0/Data1/WRPR0-3). Não requer
// debugger — é leitura direta de memória mapeada, segura mesmo sem
// unlock. Só produz saída com STATION_DEBUG ativo (ver config.h).
void hal_flash_dump_option_bytes();


