# Far Cry 2 Android — Touch nativo e HUD contextual (design)

Objetivo: **não** simular teclado/gamepad atrás de um overlay genérico. Em vez
disso, (a) entregar o toque ao **sistema de input do próprio jogo** e (b) desenhar
um **HUD contextual** que lê o estado real da partida — os dois usando o código
recompilado (`gen/`) e os símbolos do `Dunia.dll`.

## O que já existe (e por que não serve)
`runtime/touch.cpp` é o overlay genérico herdado de USM/Batman/Marvel/Skyrim:
- desenha discos e ícones em D3D9 sobre o back buffer;
- alimenta um **pad XInput virtual** (`input_set_virtual` → `XInputGetState`) e,
  no caso USM, teclas; no Android ele nem tem seção para FC2 e escreve endereços
  de globais de **outros jogos** (`G_VSYNC_OPTION=0x9D0F3C`, `G_ASPECT=0x94C070`),
  que no FC2 caem em memória qualquer — ou seja, hoje ele está inútil/perigoso
  para este jogo.
`runtime/input.c`/`dinput.c` expõem: teclado (DirectInput), mouse (DirectInput),
XInput (pad virtual). O jogo **usa XInput** (importa `XINPUT1_3.dll`).

## O que o jogo oferece (de verdade)
O `Dunia.dll` tem um **sistema de input abstrato** próprio e um **HUD com classes
nomeadas** (todas com RTTI/strings no binário, recuperáveis):
- Input: `InputDriverKeyboard`, `InputDriverMouse`, `InputDriverGamepad`,
  `InputActionMap`/`InputActionMapSingle`/`InputActionMapMulti`,
  `InputUserActionMap`, `InputListener`, `InputStatus`, `InputDriver`.
- HUD/UI: `CFCXMainHudUI`, `CFCXHudService`, `CFCXAmmoIndicator`,
  `CFCXBaseIndicator`, `CFCXCompassObjectives`, `CFCXObjectiveHudManager`,
  `CFCXCountersComponentPlayer[SP/MP]`.
- Estado: `Health`, `HealthBar`, `AmmoCount`, `AmmoInClip`, `AmmoInPouch`,
  `AmmoStatus`, `Weapon*`, `Player*`.

São 436 classes `CFCX*` no total — dá para mapear offsets reais e adicionar o
toque/HUD no nível do motor, não por cima dele.

## Plano em duas frentes

### A) Touch nativo (entrega o toque ao input do jogo)
1. Localizar o `InputDriverMouse`/`InputDriverTouch` (o driver de input que o
   jogo consulta a cada frame) e o `InputActionMap` ativo: por onde o toque deve
   entrar para virar ação de jogo (mover, mirar, atirar) sem passar por teclado.
2. Se não houver driver de toque no binário (jogo de PC), **adicionar** um: um
   `InputDriverTouch` nosso, registrado no sistema de input do motor, com o mesmo
   contrato dos outros drivers — o jogo o vê como um dispositivo de primeira
   classe. Isto é o "touch de verdade": os widgets e a câmera leem o dedo direto.
3. Áreas de toque: analógico esquerdo (movimento), arrasto direito (câmera),
   botões (atirar, mirar, recarregar, pular, agachar, usar, arma, mapa) mapeados
   **nos binds reais** do jogo (o `InputActionMap` do FC2), não em teclas.

### B) HUD contextual nativo (lê o estado da partida)
1. Achar as instâncias/offsets de `CFCXMainHudUI` / `CFCXHudService` e dos
   contadores (`HealthBar`, `AmmoCount`, `AmmoInClip`, `CFCXCompassObjectives`).
2. O HUD desenha só o que faz sentido no contexto, lido desses campos: em jogo,
   mostra munição/vida/objetivo; em menu pausa, só os botões de menu; em veículo,
   os controles de veículo; etc. Nada de "todo botão sempre na tela".
3. Reusar o desenho D3D9 que já existe em `touch.cpp` (é bom o bastante), mas
   com os estados vindos do jogo — não inferidos por contagem de draws.

### Integração (as duas opções convivem)
Manter o caminho atual (XInput virtual + overlay) como **padrão** e adicionar o
modo nativo atrás de flag (`LB_TOUCH_MODE=virtual|native` ou item de menu no
launcher), sem quebrar nada. O `touch.cfg` ganha um campo para isto.

## Próximo passo concreto
Extrair offsets dos símbolos `CFCXMainHudUI`/`CFCXHudService`/`InputDriverMouse`
no `Dunia.dll` (RTTI + `funcs_dunia.h`) e identificar as funções que leem o
input e atualizam o HUD, para então pendurar as duas frentes nelas.
