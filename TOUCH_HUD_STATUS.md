# Far Cry 2 Android — Touch nativo e HUD contextual: o que foi feito

## Estado: implementado e validado (contexto), pendente só a arte

### O que existe agora
`runtime/touch_fc2.cpp` — camada de toque **dedicada ao Far Cry 2** (substitui o
overlay genérico de USM/Batman/Marvel para este jogo; o genérico é desligado em
`touch.cpp` para `GAME_FC2`, porque ele escrevia globais de outros jogos).

Três partes:

1. **Detecção de contexto** (`detect_context` + histerese de 12 frames):
   - `cutscene` — há um vídeo Bink aberto (`binkdiag_video_active()`, contador que
     os wrappers de `BinkOpen`/`BinkClose` em `runtime/binkdiag.c` mantêm);
   - `menu` — frame com poucos draws (< 200, medido: front end ~25, mundo ~1100);
   - `game` / `vehicle` — gameplay.
   Validado no log: `touch: context -> menu` / `touch: context -> cutscene`
   alternando durante a intro, como esperado.

2. **HUD contextual** — cada contexto desenha **só** os controles que fazem
   sentido (é o ponto do HUD contextual):
   - cutscene → **apenas** "pular cena";
   - menu → só navegação (cima/baixo) + confirmar + voltar;
   - gameplay → movimento (analógico), câmera (arrasto) e ações (atirar, mirar,
     recarregar, pular, agachar, usar, corpo a corpo, granada, arma, seringa,
     mapa, diário, pausar);
   - veículo → usar/atirar/pausar.
   O visual some para 45% após 2,5 s sem toque, para não cobrir o jogo.

3. **Touch nativo** — o toque vira **a entrada do próprio jogo**: cada botão
   pressiona o **scan code DirectInput** do bind real (`platform_vk_set`, o mesmo
   caminho do teclado em `dinput.c`); o analógico esquerdo vira WASD; o arrasto
   direito vira o mouse da câmera (`platform_mouse_add`). Nada de pad XInput
   virtual fingido.

### Integração (sem quebrar o que existia)
- `runtime/main.c`: chama `fc2_touch_setup()` no boot.
- `runtime/platform_sdl.c`: chama `fc2_touch_handle_event(&e)` no pump.
- `runtime/d3d9_bridge.cpp`: chama `fc2_touch_draw(d)` antes do Present.
- Tudo atrás de `#if defined(GAME_FC2)` e do flag `touch.cfg`; o caminho DXVK e
  os demais jogos ficam intactos.

### Ícones
O HUD carrega um PNG por botão (`hud_<ação>_off.png` / `_on.png`) de
`<jogo>/port/icons` (`load_icons` em `touch_fc2.cpp`). Sem arte, cai no disco
colorido (já funciona). A lista e o estilo estão em
`/storage/emulated/0/FarCry/PROMPT_ICONES_HUD_FC2.md`.

### Próximo passo (touch 100% nativo no motor)
**RESOLVIDO — o touch agora entra no nível do motor.** A prova: o motor do Far
Cry 2 lê input **exclusivamente por `XInputGetState(0)`** (a chamada vem de
`0x102C7A77` dentro do `Dunia.dll`; teclado/DirectInput não são consultados no
gameplay — confirmado instrumentando o shim e vendo o endereço de retorno). Os
nossos shims de `GetDeviceState`/`GetKeyboardState`/`GetAsyncKeyState` ficaram em
**0 chamadas**.

Então `runtime/touch_fc2.cpp` foi reescrito para entregar o toque como o **pad
XInput que o motor já consome**: cada controle de tela seta o bit/trigger/eixo
XInput que a própria action map do jogo liga a uma ação do jogo
(`input_set_virtual`), e não uma tecla falsa. Botões: RT atirar, LT mirar, X
recarregar, A pular/confirmar, B agachar/voltar, Y usar, LB correr, RB facão,
D-pad esquerda/direita trocar item/arma, Back mapa, Start pausar; analógico
esquerdo = movimento; arrasto direito = eixo direito (câmera). Como o jogo mapeia
pelo XInput padrão, os controles continuam certos mesmo que o jogador troque as
teclas em Options.

Ícones: o HUD carrega os PNGs do pacote (`hud_<ação>_off/on.png`) de
`<jogo>/port/icons` — **42 texturas carregadas** do pacote enviado, incluindo a
base/knob do direcional (`hud_stick_*`).

