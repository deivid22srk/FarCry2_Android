# Far Cry 2 Android — sessão de depuração (Turnip/X11)

## Ambiente montado
- Worktree: `~/fc2-driver-worktree` (branch `dev/driver-work-tree`, base `origin/fix/driver-import-diagnostics`, HEAD `2728bf5`).
- `gen/` (release `gen-v1`, sha256 conferido) extraído: 288 MB, 700 arquivos.
- Harness desktop `build/lb` compilado (runtime + 700 arquivos do gen).
- Turnip `libvulkan_freedreno.so` (Adreno 660) + Termux:X11 (DRI3).

## Bloqueio 1 — tela preta no boot (RESOLVIDO)
Causa: Xvfb **não tem DRI3**; a Turnip precisa de DRI3 para `vkCreateXlibSurfaceKHR`.
Log: `No DRI3 support detected - required for presentation` → `Failed to create surface` →
`CreateDevice -> 8876086a` (D3DERR_NOTAVAILABLE), em loop.
Correção: usar **Termux:X11** (`DISPLAY=:0`), que implementa DRI3.
Depois: `CreateDevice -> 00000000`, frames apresentando, `frame 34800+`.

## Bloqueio 2 — gameplay preta (EM ABERTO, sendo diagnosticado)
- Cutscene de abertura renderiza 3D perfeito (ponte, rio, névoa) + legendas da narração.
- Na fase jogável: `rt0=...=bb` (desenha direto no back buffer), ~1070 draws/frame,
  mas `clr=...00000000` (back buffer limpo pra preto) e imagem preta.
- É o "story-mode black screen" documentado em `docs/TESTED.md` (bloqueador aberto).
- A sonda `bb probe` (feita pra medir isso) retornava **em silêncio** quando
  `GetRenderTargetData` falhava — instrumentada agora para logar cada falha e
  despejar o back buffer em PPM (`LB_BB_DUMP=1`).

## Correções já feitas nesta sessão
1. `Makefile`: `-U__ANDROID__` no harness desktop. O Termux (bionic) define
   `__ANDROID__`, e o harness pegava ramos JNI-only (`SDL_AndroidGetExternalStoragePath`)
   que não existem num binário nativo. No-op em Linux normal.
2. `desktop/run_turnip_x11.sh` (novo): Xvfb→Termux:X11, checa DRI3, captura screenshots.
3. `runtime/d3d9_bridge.cpp`: sonda de back buffer agora loga toda falha
   (GetDesc/CreateOffscreenPlainSurface/GetRenderTargetData/LockRect) + dump PPM.
4. HUD do DXVK mudado de `fps,devinfo` para `fps` (o devinfo cortava na borda esquerda).

## Próximo passo
Ler o resultado da sonda `bb probe` com dump para decidir:
- back buffer preto → o problema é no desenho/composite do engine (D3DX/D3D9);
- back buffer com pixels mas tela preta → Present/rects/gamma.
