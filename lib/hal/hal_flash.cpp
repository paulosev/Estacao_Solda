#include "hal_flash.h"
#include "config.h"
#include <Arduino.h>   // traz ch32v30x.h -> ch32v30x_conf.h -> ch32v30x_flash.h
#include <string.h>

/*
 * Página de configuração: últimos 4KB dos 128KB de flash do
 * CH32V303CBT6, deliberadamente excluídos da região FLASH do
 * linker (ver Link_D8.ld). FLASH_CONFIG_PAGE_ADDR/SIZE definidos
 * em config.h para ficarem visíveis num único lugar do lado da
 * aplicação, e precisam bater com o que foi reservado no .ld.
 *
 * FLASH_BASE (0x08000000) é "FLASH base address in the alias
 * region" conforme ch32v30x.h — é o endereço que o controlador de
 * flash (FPEC) e as funções FLASH_ErasePage()/FLASH_ProgramWord()
 * esperam. O mesmo endereço também é diretamente legível como
 * ponteiro comum (a flash é mapeada em memória para leitura).
 */

/*
 * ============================================================
 * ROTINA CRÍTICA DE ERASE/PROGRAM (RAM-resident)
 * ============================================================
 * A sequência unlock → erase → program → lock roda inteira a
 * partir da RAM (seção .data, copiada da flash pro RAM no boot
 * pelo crt0). Isso é necessário porque, nesse chip, alterar o
 * clock/timing de leitura da flash (ver "Enhance Mode" abaixo)
 * enquanto o CPU busca instrução da própria flash corrompe a
 * operação — rodando de RAM, o fetch nunca depende da flash
 * durante a seção crítica. Por isso a rotina não chama
 * FLASH_Unlock/FLASH_ErasePage/FLASH_ProgramWord/FLASH_Lock da
 * SPL (residentes em flash), mexendo direto nos registradores do
 * FPEC. Pelo mesmo motivo, também não chama memcpy, DBG_PRINT ou
 * qualquer outra função residente em flash enquanto o FPEC está
 * ocupado (SR_BSY).
 *
 * "Enhance Mode": o CH32V303 tem um modo de leitura acelerada da
 * flash (CTLR bits 22/24/25, ver FLASH_Enhance_Mode() na SPL) para
 * viabilizar a operação "144MHz zero-wait" anunciada no datasheet.
 * A rotina abaixo desliga esse modo antes do erase/program e
 * restaura o estado original depois, pelo motivo descrito acima.
 * ============================================================
 */

// Bits do FPEC (mesmos valores usados em ch32v30x_flash.c, duplicados
// aqui de propósito para não depender de nenhuma chamada de função
// residente em flash durante a seção crítica).
#define HAL_FLASH_KEY1       ((uint32_t)0x45670123)
#define HAL_FLASH_KEY2       ((uint32_t)0xCDEF89AB)
#define HAL_CR_PG             ((uint32_t)0x00000001)
#define HAL_CR_PER            ((uint32_t)0x00000002)
#define HAL_CR_STRT           ((uint32_t)0x00000040)
#define HAL_CR_LOCK           ((uint32_t)0x00000080)
#define HAL_SR_BSY            ((uint32_t)0x00000001)

// Bits do "Enhance Mode" / clock de acesso à flash (ver
// FLASH_Enhance_Mode() em ch32v30x_flash.c da SPL original).
#define HAL_CR_ENHANCE_BIT    ((uint32_t)(1u << 24))  // 1 = enhance mode ligado
#define HAL_CR_UNKNOWN22_BIT  ((uint32_t)(1u << 22))  // setado pela SPL ao desligar o enhance mode

// Tamanho máximo (em words de 32 bits) que hal_flash_write aceita.
// Bem maior que o struct de config atual (~24 bytes), mas pequeno o
// bastante para não estourar os 2KB de stack (ver __stack_size no
// Link_D8.ld) nem a RAM disponível.
#define HAL_FLASH_MAX_WORDS   64

// ATENÇÃO: esta função roda inteiramente da RAM (seção .data) e NÃO
// PODE chamar nenhuma outra função residente em flash (SPL, libc,
// DBG_PRINT, etc.) entre o unlock e o lock — nem mesmo indiretamente
// via uma chamada não-inline. Isso inclui evitar que o compilador
// gere chamadas para memcpy/memset dentro dela.
__attribute__((section(".data"), noinline, used))
static bool hal_flash_ram_erase_and_program(uint32_t page_addr,
                                             const uint32_t* words,
                                             size_t word_count) {
    // Unlock
    FLASH->KEYR = HAL_FLASH_KEY1;
    FLASH->KEYR = HAL_FLASH_KEY2;

    while (FLASH->STATR & HAL_SR_BSY) { }

    // Guarda o estado atual do "enhance mode" e força DESLIGADO
    // durante o erase/program (ver comentário no topo do arquivo).
    // Restaurado logo antes do lock, no fim da função.
    bool enhance_was_on = (FLASH->CTLR & HAL_CR_ENHANCE_BIT) != 0;
    FLASH->CTLR &= ~HAL_CR_ENHANCE_BIT;
    FLASH->CTLR |= HAL_CR_UNKNOWN22_BIT;

    // Erase da página inteira
    FLASH->CTLR |= HAL_CR_PER;
    FLASH->ADDR  = page_addr;
    FLASH->CTLR |= HAL_CR_STRT;
    while (FLASH->STATR & HAL_SR_BSY) { }
    FLASH->CTLR &= ~HAL_CR_PER;

    // Margem de assentamento extra além de SR_BSY: rodando a 144MHz
    // direto da RAM, o polling é rápido demais e pode não dar tempo
    // real suficiente pra bomba de carga do FPEC completar o erase.
    for (volatile uint32_t i = 0; i < 3000; i++) { }

    // Programa cada word em duas metades de 16 bits (requisito do FPEC).
    //
    // Cada half-word e verificado por leitura (readback) logo apos ser
    // programado, e regravado (com folga de tempo extra) se nao bater.
    // Motivo: constatado em campo que SR_BSY baixar nao garante que TODOS
    // os bits daquele half-word foram efetivamente programados — um bit
    // que deveria ir de 1->0 pode ficar "sub-programado" (permanece 1) se
    // a bomba de carga do FPEC nao tiver tempo suficiente, mesmo com a
    // margem de assentamento generica abaixo. So o polling de SR_BSY nao
    // detecta esse tipo de falha; so um readback comparando byte a byte
    // detecta.
    const int HAL_FLASH_MAX_RETRIES = 5;
    bool program_ok = true;

    for (size_t i = 0; i < word_count && program_ok; i++) {
        uint32_t addr = page_addr + (uint32_t)(i * 4);
        uint32_t w    = words[i];
        uint16_t lo   = (uint16_t)(w & 0xFFFFu);
        uint16_t hi   = (uint16_t)(w >> 16);

        // Metade baixa
        bool lo_ok = false;
        for (int attempt = 0; attempt < HAL_FLASH_MAX_RETRIES && !lo_ok; attempt++) {
            FLASH->CTLR |= HAL_CR_PG;
            *(volatile uint16_t*)addr = lo;
            while (FLASH->STATR & HAL_SR_BSY) { }
            FLASH->CTLR &= ~HAL_CR_PG;

            // Folga cresce a cada nova tentativa, caso a primeira nao
            // tenha dado tempo suficiente pra bomba de carga do FPEC.
            for (volatile uint32_t j = 0; j < (uint32_t)(3000 * (attempt + 1)); j++) { }

            lo_ok = (*(volatile uint16_t*)addr == lo);
        }

        // Metade alta
        bool hi_ok = false;
        for (int attempt = 0; attempt < HAL_FLASH_MAX_RETRIES && !hi_ok; attempt++) {
            FLASH->CTLR |= HAL_CR_PG;
            *(volatile uint16_t*)(addr + 2) = hi;
            while (FLASH->STATR & HAL_SR_BSY) { }
            FLASH->CTLR &= ~HAL_CR_PG;

            for (volatile uint32_t j = 0; j < (uint32_t)(3000 * (attempt + 1)); j++) { }

            hi_ok = (*(volatile uint16_t*)(addr + 2) == hi);
        }

        if (!lo_ok || !hi_ok) {
            // Nao da pra DBG_PRINT aqui (funcao RAM-resident, ver aviso
            // no topo do arquivo) — só sinaliza a falha; hal_flash_write()
            // loga o motivo depois, fora da secao critica.
            program_ok = false;
        }
    }

    // Restaura o "enhance mode" pro estado original, antes de travar.
    //
    // IMPORTANTE: o bit 22 e sempre limpo aqui, incondicionalmente — ele so
    // deve existir setado durante a janela erase/program (e um estado
    // transitorio usado pela SPL ao desligar o enhance mode, nao um estado
    // de repouso valido). Antes, ele so era limpo dentro do "if
    // (enhance_was_on)"; quando o enhance mode ja estava DESLIGADO ao
    // entrar nesta funcao (o caso comum, ja que nada no projeto liga o
    // enhance mode), o bit 22 ficava preso em 1 pelo resto da sessao de
    // energia, deixando o timing de acesso a flash num estado nao
    // documentado — inclusive para a leitura de volta da propria pagina
    // de configuracao. Suspeito raiz do "CRC invalido" reportado apos
    // salvar configuracoes.
    FLASH->CTLR &= ~HAL_CR_UNKNOWN22_BIT;
    if (enhance_was_on) {
        FLASH->CTLR |= HAL_CR_ENHANCE_BIT;
    }

    // Lock
    FLASH->CTLR |= HAL_CR_LOCK;

    return program_ok;
}

bool hal_flash_read(uint32_t offset, void* dst, size_t len) {
    if (offset + len > FLASH_CONFIG_PAGE_SIZE) {
        return false;
    }
    const uint8_t* src = (const uint8_t*)(FLASH_CONFIG_PAGE_ADDR + offset);
    memcpy(dst, src, len);
    return true;
}

bool hal_flash_write(const void* src, size_t len) {
    if (len > FLASH_CONFIG_PAGE_SIZE) {
        return false;
    }
    size_t word_count = (len + 3) / 4;
    if (word_count > HAL_FLASH_MAX_WORDS) {
        return false;
    }

    // Monta o buffer de words ANTES de entrar na seção crítica — isso
    // ainda roda normalmente com a flash livre, então memcpy/memset
    // aqui são seguros.
    uint32_t words[HAL_FLASH_MAX_WORDS];
    memset(words, 0xFF, sizeof(words));
    memcpy(words, src, len);

    noInterrupts();
    bool ok = hal_flash_ram_erase_and_program(FLASH_CONFIG_PAGE_ADDR, words, word_count);
    interrupts();

    if (!ok) {
        DBG_PRINTLN("[hal_flash] falha ao gravar configuracao na flash");
        return false;
    }

    // Verificacao de readback: confirma que os bytes que ficaram na flash
    // sao exatamente os que 'words' continha. Sem isso, uma corrupcao no
    // erase/program (ex.: timing de flash alterado, queda de energia,
    // pagina fora da area realmente reservada pelo linker) é reportada como
    // sucesso e so aparece depois, no proximo boot, como "CRC invalido".
    const uint8_t* flash_ptr = (const uint8_t*)FLASH_CONFIG_PAGE_ADDR;
    if (memcmp(flash_ptr, words, len) != 0) {
        DBG_PRINTLN("[hal_flash] readback nao confere com o que foi gravado (pagina corrompida?)");

        // Diagnostico: aponta o primeiro byte que diverge e dumpa os
        // primeiros bytes da pagina como estao HOJE na flash, para
        // localizar se e um problema de erase (deveria estar 0xFF),
        // de program (deveria bater com 'words'), ou de pagina com
        // conteudo estranho (indicio de sobreposicao com codigo real).
        const uint8_t* expected = (const uint8_t*)words;
        for (size_t i = 0; i < len; i++) {
            if (flash_ptr[i] != expected[i]) {
                DBG_PRINT("[hal_flash] 1a divergencia no offset ");
                DBG_PRINT((uint32_t)i);
                DBG_PRINT(": flash=0x");
                DBG_PRINT(flash_ptr[i], HEX);
                DBG_PRINT(" esperado=0x");
                DBG_PRINTLN(expected[i], HEX);
                break;
            }
        }
        DBG_PRINT("[hal_flash] pagina (primeiros 16 bytes) agora: ");
        for (size_t i = 0; i < 16 && i < FLASH_CONFIG_PAGE_SIZE; i++) {
            DBG_PRINT(flash_ptr[i], HEX);
            DBG_PRINT(" ");
        }
        DBG_PRINTLN("");

        return false;
    }

    return true;
}

size_t hal_flash_page_size() {
    return FLASH_CONFIG_PAGE_SIZE;
}

// Diagnóstico: imprime via Serial (DBG_PRINT) o conteúdo atual dos
// Option Bytes do chip (RDPR/USER/Data0/Data1/WRPR0-3). Leitura pura
// de memória mapeada, sem unlock — segura mesmo sem debugger.
void hal_flash_dump_option_bytes() {
    DBG_PRINT("[hal_flash] OB RDPR=0x");  DBG_PRINT(OB->RDPR, HEX);
    DBG_PRINT(" USER=0x");                DBG_PRINT(OB->USER, HEX);
    DBG_PRINT(" Data0=0x");               DBG_PRINT(OB->Data0, HEX);
    DBG_PRINT(" Data1=0x");               DBG_PRINT(OB->Data1, HEX);
    DBG_PRINT(" WRPR0=0x");               DBG_PRINT(OB->WRPR0, HEX);
    DBG_PRINT(" WRPR1=0x");               DBG_PRINT(OB->WRPR1, HEX);
    DBG_PRINT(" WRPR2=0x");               DBG_PRINT(OB->WRPR2, HEX);
    DBG_PRINT(" WRPR3=0x");               DBG_PRINTLN(OB->WRPR3, HEX);

    // Estado saudável de referência: RDPR=0xA5 (proteção de leitura
    // desligada), USER=0xFF, WRPR0..3=0xFF (sem proteção de escrita),
    // Data0/Data1=0xFF quando nunca usados.
    DBG_PRINTLN("[hal_flash] referencia de estado saudavel: RDPR=0xA5, USER=0xFF, WRPR0..3=0xFF, Data0/1=0xFF");
}