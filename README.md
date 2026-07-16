# 🔥 Estação de Ar Quente SMD – v1.0

Estação de retrabalho SMD com controle digital PID, interface OLED e persistência de configurações.
MCU: **CH32V303CBT6** (via core Arduino modificado, USB nativo).

---

## ✨ Recursos

### Interface do Usuário (UI)
- Tela principal com temperatura em **fonte gigante**, status (`RUN` / `STOP` / `ERR`), setpoint e barras de potência e fan.
- **Ajuste direto do fan** girando o encoder na tela principal.
- **Edição de setpoint** com valor piscante e confirmação por clique simples.
- **Menu PID** com navegação rolante centralizada (um item por vez), edição de Kp, Ki e Kd.
- **Navegação por gestos**:
  - Clique simples: confirma / avança.
  - Duplo clique (janela de 300 ms): cancela / volta / acessa menu PID.
  - Clique longo (≥500 ms): ação alternativa (ex.: confirmar e sair).
- **Persistência** em página de flash reservada: setpoint e ganhos PID são salvos automaticamente quando alterados pelo usuário. O valor de fan pedido pelo usuário e o valor efetivamente aplicado (após travas de segurança) **não** são persistidos — cada boot inicia com o pedido de fan no padrão mais seguro (vazão máxima).

### Controle de Temperatura
- PID (QuickPID) com limites de saída 0–100%.
- **Feedforward** proporcional à velocidade do fan e à demanda do PID (compensação de perda térmica pelo fluxo de ar).
- Modulação **Sigma-Delta** para acionamento do TRIAC (driver MOC3443).
- **Compensação de junta fria** via NTC somada à leitura do termopar.
- **Detecção de falha do termopar** (aberto ou em curto): corta o TRIAC e força o fan no máximo para dissipação segura.
- **Trava de segurança do fan**: acima de `TEMP_MIN_FAN_SAFE` o fan não pode cair abaixo do nível mínimo definido; com a pistola no suporte (standby) e a temperatura abaixo de `TEMP_MIN_FAN_STOP`, o fan é zerado.
- **Fan: intenção vs. valor aplicado**: o pedido do usuário (girado no encoder) e o valor que de fato sai no PWM são mantidos separados internamente. O valor aplicado é recalculado a cada ciclo de controle a partir do pedido do usuário e das travas de segurança vigentes — assim, um ajuste feito pelo usuário nunca é perdido, mesmo quando uma trava o sobrepõe temporariamente, e a tela sempre mostra o valor efetivamente aplicado.

### Chave magnética (suporte da pistola)
- Reed switch: contato fechado (pistola **encaixada** no suporte) puxa o pino para GND; contato aberto (pistola **em uso**) mantém o pino em 3.3V via pull-up (`R4`).
- Comportamento: com a pistola **no suporte**, a resistência é desligada (heater a 0%) — o **fan continua girando** e só é cortado quando a temperatura medida cai abaixo de `TEMP_MIN_FAN_STOP` (70°C), evitando desligar o fan com o elemento ainda quente. Esse corte só se aplica com a pistola no suporte: com a pistola **em uso** (fora do suporte), o fan nunca é zerado por temperatura baixa, mesmo em um aquecimento a partir de frio. Ao **retirar** a pistola do suporte, o sistema aquece até o setpoint configurado pelo usuário (persistido na flash, editável pela UI).
- O controle térmico (`controle_update()`) roda continuamente, independente do estado da chave — é ela quem decide internamente o setpoint ativo (0°C parado / setpoint do usuário em uso). A camada de aplicação (`app.cpp`) não interfere nessa lógica, apenas orquestra o ciclo de controle e a UI.

---

## 🛠️ Hardware

| Componente               | Descrição                                                                 |
|--------------------------|---------------------------------------------------------------------------|
| Microcontrolador         | CH32V303CBT6 (RISC-V, 144 MHz, 128 KB flash, 32 KB RAM)                   |
| Display                  | OLED 0.96" SSD1306 (I2C)                                                  |
| Encoder                  | EC11                                                                      |
| Amplificador termopar    | MCP6022 (ganho ~167,7)                                                    |
| Termopar                 | Tipo K                                                                    |
| Driver TRIAC             | MOC3443 (zero-cross interno)                                              |
| TRIAC de potência        | BTA24-600                                                                 |
| Fan                      | 24V PWM (25 kHz, inaudível)                                               |
| Chave magnética          | Reed switch no suporte da pistola (pull-up 10k + filtro RC)               |
| Depuração / gravação     | USB nativo (CDC/TinyUSB) para Serial; ISP para upload                    |

### Pinagem

| Pino MCU | Uso no firmware              |
|----------|-------------------------------|
| PA0      | Termopar (ADC)                |
| PA1      | NTC (ADC)                     |
| PA6      | Encoder — CLK                 |
| PA7      | Encoder — DT                  |
| PA14     | Fan (PWM)                     |
| PB0      | TRIAC / resistência            |
| PB1      | Encoder — botão (SW)          |
| PB6      | Display OLED — I2C SCL        |
| PB7      | Display OLED — I2C SDA        |
| PB10     | Chave magnética                |

`Serial.print()` sai pela porta USB nativa (CDC/TinyUSB, ver seção de compilação abaixo), não pela UART.

---

## 📁 Estrutura do Projeto

```
Estacao_Solda/
├── boards/
│   └── ch32v303cbt6_custom.json  ← Definição da board (PlatformIO)
├── include/
│   └── config.h              ← Constantes e pinagem
├── lib/
│   ├── hal/
│   │   ├── hal_io.h / .cpp        ← GPIO, ADC, PWM
│   │   ├── hal_display.h / .cpp   ← Display OLED (U8g2)
│   │   └── hal_encoder.h / .cpp   ← Encoder rotativo (ISR + máquina de estados)
│   ├── control/
│   │   └── controle_temp.h / .cpp ← PID, feedforward, sigma-delta, persistência
│   └── app/
│       ├── app.h / .cpp      ← Orquestra o ciclo de controle térmico e a UI
│       └── ui.h / .cpp       ← Interface gráfica e navegação
└── src/
    └── main.cpp
```

---

## ⚙️ Funcionalidades Implementadas

- [x] Tela principal com temperatura gigante e status.
- [x] Barras de potência (heater) e fan (5 níveis).
- [x] Ajuste direto do fan na tela principal.
- [x] Edição de setpoint com feedback visual.
- [x] Menu PID com navegação simplificada.
- [x] Persistência de configurações na flash.
- [x] Standby automático via chave magnética (desliga a resistência ao encaixar, mantém o fan até <70°C).
- [x] Compensação da junta fria (NTC).
- [x] Detecção de termopar aberto / curto.
- [x] Controle PID com feedforward do fan.
- [x] Modulação Sigma-Delta para o TRIAC.
- [x] PWM de alta frequência para o fan (25 kHz).
- [x] Serial de depuração via USB nativo (CDC/TinyUSB), sem uso de UART.

---

## 🔧 Calibração

### Termopar
1. Meça a tensão na saída do MCP6022 com o termopar a uma temperatura conhecida.
2. Calcule: `TERMOPAR_COEF = Temperatura (°C) / Tensão (V)`.
3. Atualize a constante `TERMOPAR_COEF` em `config.h` (valor atual: 145,5 °C/V, calculado para ganho ≈167,7).
4. Ajuste `TERMOPAR_OFFSET_V` medindo a saída do amp-op com o T-Sense em 0V (específico de cada placa).

### NTC
- A fórmula de conversão usa os parâmetros `NTC_BETA`, `NTC_R0`, `NTC_T0` e `NTC_PULLUP` definidos em `config.h`.
  Ajuste conforme o NTC utilizado. Se a leitura do NTC falhar (aberto/curto), o firmware assume 25°C em vez de propagar um valor inválido.

---

## 📌 Pendências / Melhorias Futuras

- [ ] Autotune do PID.
- [ ] Perfis de temperatura (ex.: chumbo / lead-free).
- [ ] Curva de resfriamento automático (cooldown).
- [ ] Linearização do termopar tipo K via LUT.
- [ ] Log de dados pela Serial para ajuste fino.

---
