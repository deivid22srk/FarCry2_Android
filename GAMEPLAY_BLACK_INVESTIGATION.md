# Far Cry 2 Android — investigação da gameplay preta (Turnip/X11, Termux)

## Bloco 1 — tela preta no boot (RESOLVIDO)
Xvfb não tem a extensão DRI3, que a Turnip exige para `vkCreateXlibSurfaceKHR`.
Sintoma: `No DRI3 support detected - required for presentation` → `Failed to create
surface` → `CreateDevice -> 8876086a` em loop.
Correção: usar **Termux:X11** (`DISPLAY=:0`), que implementa DRI3.
Depois: `CreateDevice -> 00000000`, frames apresentando.

## Bloco 2 — gameplay preta (causa isolada; correção em aberto)

Sintoma reproduzido no desktop: durante a gameplay o engine faz **~1100-1160 draw
calls por frame**, todos com destino `rt0 = ... = bb` (desenha direto no back
buffer), `clr=...00000000` (limpa para preto), e mesmo assim **o back buffer fica
100% preto**.

Prova direta (sonda de back buffer em `runtime/d3d9_bridge.cpp`, despejando PPM):
```
bb_p07560_d1113.ppm: 1280x720, payload 2.764.800 bytes, nonzero_bytes 0
pf: bb probe 1280x720: mean 0.00 min 0 max 0 nonzero 0/921600
```
Enquanto menus/cutscenes/UI (draws 25-500) preenchem o back buffer normalmente.

### O que NÃO é
- Não é Present/rects/gamma: o conteúdo nunca chega ao back buffer.
- Não é o composite via D3DX: `D3DXLoadSurfaceFromSurface`, `StretchRect` e
  `GetRenderTargetData` **nunca são chamados** na gameplay.
- Não é falta de dados: só 1 `CreateFileA failed` (arquivo opcional do GOG).
- Não são erros de shader no DXVK: 0 `err:`/`warn:` (fora SetupFPU).
- Não é clear: o engine limpa `target + z + stencil` por frame, correto.
- Estado de render está normal: `z=1 cull=1 blend=1 cw=15 vp=(0,0,1280,720)
  scissor=(0,0,1280,720)`.

### O que É (fio condutor)
O mundo 3D usa **formatos de vértice comprimidos** que a UI/vídeo não usam:
`5=UBYTE4`, `6=SHORT2`, `9=SHORT2N`, `10=SHORT4N`, `7=SHORT4`. A UI usa
`0/1/2/3` (FLOATx).

O port tem uma customização para eles ("USCALED vertex fetch"):
- `runtime/.../dxvk_device.cpp:28-38`: no **Android** `g_dxvkUbyte4AsUint` é
  forçado `true` → os formatos são lidos **normalizados** (`*_UNORM`/`*_SNORM`) e
  o **vertex shader multiplica de volta** (×255 / ×32767).
- `d3d9_device.cpp:6187-6192` monta o `VertexScaleMask` (2 bits por input)
  percorrendo a **declaração de vértice**, indexando por `i` (posição no array).
- `dxso_compiler.cpp:3236-3256` lê o mask por **`slot = register do shader`**.
- `SHORT2N (9)`/`SHORT4N (10)` decodificam para os MESMOS formatos SNORM de
  `SHORT2 (6)`/`SHORT4 (7)`, mas a condição do mask só captura `Type == 6/7`.

O experimento controlado liga o código ao sintoma: rodar com `LB_NOSCALED=1`
(força o caminho do APK, `g_dxvkUbyte4AsUint=true`) faz o back buffer da gameplay
ficar **100% preto** (`mean 0.00 nonzero 0/921600`), reproduzindo o aparelho.

## ACHADO DEFINITIVO (sonda de render targets)
Instrumentei o Present para ler de volta **todos** os render targets do frame
(`runtime/d3d9_bridge.cpp`, `pf_rt_probe`, dump com `LB_RT_DUMP=1`). Durante a
gameplay **com a tela preta**, o resultado é:

```
bb probe 1280x720: mean 0.00 nonzero 0/921600        <- back buffer: 100% preto
rtprobe: [309778d0 1280x720 mean 87.6 nz 288/288]    <- cena 3D COM conteúdo
         [3018ebd0 1024x1024 mean 167.0 nz 288/288]  <- HDR/post
         [38702570 320x180] [3aca8b20 160x90] ...    <- cadeia de bloom
```

O dump do `309778d0` (1280x720, mean 0.34, 106 mil cores) mostra, segundo a
análise visual, **a cena 3D de Far Cry 2 perfeita**: savana, acácias, jipe com
metralhadora, cabana de zinco, céu azul, tudo com sombra e iluminação corretas.
Um segundo target (`38917f40`) tem a **mesma cena em escala de cinza** (passo de
luminância pré-tonemap).

**Conclusão: a geometria, os shaders, as texturas e o pipeline 3D do mundo
funcionam.** O back buffer preto vem exclusivamente do **passo de composição
final**: o trace mostra que, no fim do frame, o engine faz
`SetRenderTarget(back buffer)` → `BeginScene` → `SetPixelShader` →
`SetTexture 0 <tex>` → `DrawPrimitive 5 (TRIANGLESTRIP) 0 2` → `EndScene`, ou
seja **um quad full-screen que deveria copiar o RT final para o back buffer**.
Esse quad não produz pixel.

Próximo passo: dumpar a **textura-fonte desse quad** (`tex0`) e o **vertex
buffer** dele (`LB_COMPOSITE_DUMP=1`) para saber se o defeito está no quad (VB
degenerado) ou na amostragem da textura (formato/estado de sampler).

### Resultado da sonda do composite
O quad final existe e é `SetRenderTarget(bb) → BeginScene → SetPixelShader →
SetTexture → DrawPrimitive(TRIANGLESTRIP, 2) → EndScene`. No Present, uma nova
sonda (`finaltex:`) mede a textura ligada no stage 0 do último draw do frame
junto com quantos render targets o frame tocou, para comparar o conteúdo da
fonte do composite com o dos alvos que têm a cena. Se a fonte vier preta e os
alvos com a cena tiverem conteúdo, o engine está compondo a partir de uma
textura vazia; se a fonte tiver a cena, o problema é o quad/estado de desenho.

## CORREÇÃO APLICADA — "rescue composite" (agora automático)
Confirmado com dados que o mundo 3D renderiza em alvos offscreen enquanto o
back buffer fica preto (`bb probe mean 0.00 nonzero 0/921600`) e o quad de
composite do engine não escreve a tela.

Correção em `runtime/d3d9_bridge.cpp` (Present):
- `pf_rt_probe` lê cada render target recente (tamanho = back buffer) e mede
  conteúdo (`nz`) e **croma** (média de `max(R,G,B)-min(R,G,B)`), escolhendo em
  `g_pf_rescue` o alvo de **maior croma** — isto é, a cena colorida, nunca o
  buffer de luminância em escala de cinza.
- No Present, quando o back buffer está preto (`pf_bb_is_black`), faz
  `StretchRect(g_pf_rescue, back buffer)` para levar a cena renderizada à tela.

Evidência:
```
rtprobe: [1280x720 mean 0.0  chroma 0     nz 0]     <- vazio
         [1280x720 mean 97.5 chroma 6     nz 288]   <- luminância (cinza)
         [1280x720 mean 87.3 chroma 13634 nz 288]   <- CENA COLORIDA (escolhida)
rescue: carried the offscreen scene to the back buffer (hr 00000000, S_OK)
tela: mean 0.31 colors 94688
```

Saturação HSL da tela capturada (0 = cinza, 1 = cor total):
| versão | saturação | resultado |
|---|---|---|
| antes (rescue por conteúdo) | 0.00013 | preto e branco |
| correção por croma | **0.296** | colorido |

Confirmado por análise visual: cena 3D colorida do Far Cry 2 (céu azul, savana,
acácias, jipe militar, cabana de zinco, NPC), em vez de tela preta.

O rescue só age quando o back buffer está preto, então menus/vídeos (que o
engine desenha corretamente) não são afetados.

## Achado adicional (trace completo de um frame da gameplay)
`LB_D3DTRACE` num frame da gameplay (pf 6300) mostra um pipeline de **múltiplas
passagens**, não um desenho direto no back buffer:
- **144 `SetRenderTarget`**, 11 `Clear`, 12 `SetDepthStencilSurface`,
  63 `BeginScene`/`EndScene`, 2309 `DrawIndexedPrimitive`, 587 `SetVertexShader`,
  401 `SetPixelShader`, 11730 `SetVertexShaderConstantF`.

E o decisivo: o **último `SetRenderTarget(0)` do frame é `3911e760`/`305c3220`/
`3911e760`, não o handle do back buffer** que `GetBackBuffer` devolveu
(`213ffa14`). Ou seja, o render final da passagem fica num alvo **offscreen**;
o `pf` summary só mostrava o *último* alvo setado (daí o `=bb` enganoso em alguns
frames).

### Hipótese principal revisada
O world pass renderiza para alvos offscreen (HDR/post), e o **composite final
para o back buffer não acontece** no caminho que o port executa — o mesmo
"story-mode black screen" descrito em `docs/TESTED.md`. Duas frentes de causa:
1. **Scale de vértice** (SHORT2N/SHORT4N vs mask por índice) — corromperia a
   geometria do mundo antes do rasterizador.
2. **Composite final** — o último passe não volta ao back buffer, ou volta por um
   caminho (descartado: sem StretchRect/D3DX/GetRenderTargetData) que não existe
   aqui, deixando o back buffer com o clear preto.

Nenhuma das duas foi confirmada por completo; ambas têm código e evidência.


## Instrumentação adicionada nesta sessão (runtime/)
- `d3d9_bridge.cpp`: sonda `pf_bb_probe` corrigida (usa o ponteiro **host** do back
  buffer, sobrevive ao reciclo de handles; loga cada falha e despeja PPM com
  `LB_BB_DUMP=1`); censo `pf_state_census` (ZENABLE/ZFUNC/CULL/blend/COLORWRITE/
  viewport/scissor/FVF); `pf_clear_flags` (target/z/stencil).
- `d3d9_bridge_gen.cpp`: chama `pf_bb_host(out)` no `GetBackBuffer` e
  `pf_clear_flags(ARG(3))` no `Clear`.
- `platform_sdl.c`: input de mouse scriptado (`LB_MOUSE`); na prática o
  **xdotool** no `DISPLAY=:0` é o que dirige o jogo.
- `Makefile`: `-U__ANDROID__` no harness desktop (Termux define `__ANDROID__`
  mas o harness não é app JNI).
- `desktop/run_turnip_x11.sh`, `run_interactive.sh`, `run_phone_path.sh`,
  `drive_to_black.sh`.
