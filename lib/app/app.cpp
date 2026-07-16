#include "ui.h"
#include "app.h"
#include "controle_temp.h"

/*
 * ================================================================
 * CAMADA DE APLICAÇÃO
 * ================================================================
 *
 * Responsável apenas por inicializar e orquestrar os módulos de
 * controle térmico e de interface a cada ciclo do loop principal.
 *
 * A lógica de liga/desliga pela chave magnética do suporte (pistola
 * encaixada x em uso) é tratada inteiramente dentro de
 * controle_temp.cpp / controle_update(), que roda continuamente —
 * isso garante que a trava de segurança do fan (manter o fan girando
 * até a temperatura cair abaixo de TEMP_MIN_FAN_STOP antes de
 * desligá-lo) sempre seja respeitada, mesmo com a resistência
 * desligada.
 */

void app_init()
{
    // Inicializa controle de temperatura
    controle_init();

    // Inicializa interface gráfica
    ui_init();
}

/*
 * Loop principal da aplicação
 * Deve ser chamado sem delay no loop() do Arduino.
 */
void app_update()
{
    // Executa ciclo de controle térmico (PID, chave magnética, fan)
    controle_update();

    // Atualiza interface do usuário
    ui_update();
}
