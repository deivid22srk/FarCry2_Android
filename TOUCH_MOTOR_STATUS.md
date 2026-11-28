# Far Cry 2 Android — Touch no nível do motor + HUD contextual

## Resultado: implementado e provado

### Como o motor lê input (descoberto e comprovado)
Instrumentei os shims de input e rodei o jogo. Todos os polls de input do Dunia
vão para **`XInputGetState(0)`**, chamado de **`0x102C7A77`** dentro do
`Dunia.dll` (o endereço de retorno da chamada). Os caminhos de teclado/mouse
ficaram em **0 chamadas**:
```
input: XInputGetState(0) from engine 102c7a77 (call 1, 2, 3, ... 600, 1200, ...)
input: GetKeyboardState    -> 0 chamadas
input: GetAsyncKeyState    -> 0 chamadas
dinput: GetDeviceState     -> 0 chamadas
```
Ou seja: o jogo **já tem suporte a gamepad nativo no motor** e é por ali que o
toque deve entrar. (O `DINPUT8`/`XINPUT1_3` são importados, mas só o XInput é
consultado em jogo; o Dunia importa `XInput1_3.dll` por ordinal 2/3.)

### O que foi feito: touch no nível do motor
`runtime/touch_fc2.cpp` entrega o toque como o **pad XInput virtual** que o motor
já consome (`input_set_virtual` → `XInputGetState`), e não mais como teclas. Cada
controle de tela seta o bit/trigger XInput que a própria action map do jogo liga
a uma ação:

| Controle de tela | Entrada XInput | Ação no jogo |
|---|---|---|
| Atirar | RT | Fire |
| Mirar | LT | Aim/iron sights |
| Recarregar | X | Reload |
| Pular / Confirmar | A | Jump / confirmar menu |
| Agachar / Voltar | B | Crouch / voltar |
| Usar | Y | Use |
| Correr | LB | Sprint |
| Facão | RB | Melee |
| D-pad esq/dir | D-pad L/R | Trocar item/arma |
| Mapa | Back | Map |
| Pausar | Start | Pause |
| Direcional | analógico esquerdo | movimento |
| Arrasto (lado dir.) | analógico direito | câmera |

Como o jogo mapeia pelo **XInput padrão**, os controles continuam corretos mesmo
que o jogador troque as teclas em Options.

### Provado em execução
Simulei toques no HUD e o motor recebeu os bits XInput certos:
```
touch: virtual pad buttons=0000 trig=2    <- atirar (RT)
touch: virtual pad buttons=0008 trig=0    <- trocar arma (D-pad direita)
touch: virtual pad buttons=8000 trig=0    <- usar (Y)
```

### HUD contextual (também provado)
Alterna de contexto conforme o jogo:
```
touch: context -> menu
touch: context -> cutscene   (vídeo Bink aberto -> só "pular cena")
touch: context -> menu
touch: context -> cutscene
touch: context -> game       (gameplay -> controles completos)
```
A detecção usa o contador de vídeo Bink aberto (`runtime/binkdiag.c`) e a
contagem de draws do frame (menu ~25, mundo ~1100 draws), com histerese de 12
frames. Análise visual confirmou: na gameplay aparecem mapa, direcional, mirar,
atirar, seringa, arma, usar; na cutscene, só o "pular cena".

### Ícones
Pacote recebido: 46 PNGs 256×256 com transparência (`fc2_touch_icons.zip`),
extraídos para `<jogo>/port/icons`. O HUD carrega **42 texturas** (46 menos os 4
não usados: `zoom/left/right/cursor`), inclusive a base e o knob do direcional
(`hud_stick_off/on`, `hud_stick_knob_off/on`).

### Integração (sem quebra)
- `#if defined(GAME_FC2)` em `main.c`, `platform_sdl.c`, `d3d9_bridge.cpp`.
- O overlay genérico (`touch.cpp`) fica **desligado** para FC2 (ele escrevia
  globais de outros jogos e usava pad falso).
- Launcher: opção "HUD contextual" (ligada por padrão) escreve o campo no
  `touch.cfg`.
- Caminho DXVK, AOT e os outros jogos: intactos.

### Arquivos
- `runtime/touch_fc2.cpp` (novo) — HUD contextual + touch no nível do motor.
- `runtime/binkdiag.c` — contador de vídeos abertos (cutscene).
- `runtime/dinput.c`, `runtime/crt_shims.c`, `runtime/input.c` — sondas de
  diagnóstico (desligadas por padrão).
- `runtime/main.c`, `runtime/platform_sdl.c`, `runtime/d3d9_bridge.cpp` — call sites.
- `runtime/touch.cpp` — overlay genérico desativado para FC2.
- `android/.../Fc2LauncherActivity.java` — texto da opção de HUD.
