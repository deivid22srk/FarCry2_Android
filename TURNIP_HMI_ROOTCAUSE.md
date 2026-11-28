# Turnip não inicia — causa raiz e correção

## Sintoma (device: motorola edge 30 fusion, Adreno 660, Android 14)

Com um driver Turnip selecionado, o jogo entra em loop:

```
driver: ACTIVE (probe unavailable) from .../Turnip-.../libvulkan.so
platform: DXVK and SDL now resolve Vulkan through the custom GPU driver
info:  DXVK: v1.9.2
warn:  DXVK: No adapters found. Please check your device filter settings and Vulkan setup.
CreateDevice 800x600 ... -> 8876086c
CreateDevice 800x600 ... -> 8876086c   (repete para sempre)
```

E no **logcat**:

```
hook_impl: hook_android_dlopen_ext: loading custom driver: .../Turnip-.../libvulkan.so
E vulkan  : couldn't find symbol 'HMI' in HAL library: undefined symbol: HMI
```

## Causa raiz (reproduzida no desktop)

O app **renomeava** o driver do usuário para `libvulkan.so`. Mas o processo já
tem o **loader Vulkan do sistema** mapeado com esse mesmo SONAME — `libdxvk_d3d9.so`
(ou seja, o próprio DXVK) linka `NEEDED libvulkan.so.1`.

O linker do Android identifica bibliotecas compartilhadas pelo **SONAME**. Então
`android_dlopen_ext("libvulkan.so", ...)` dentro do namespace do driver **encontra
o loader do sistema já carregado** e devolve o handle *dele*, não o do Turnip.
O loader do sistema não tem o símbolo `HMI` (o Turnip é um módulo HAL e exporta
apenas `HMI`), e o loader do hook (uma cópia do `/system/lib64/libvulkan.so` com
SONAME alterado) então reporta exatamente `undefined symbol: HMI`.

Sem `HMI` → nenhum device → `numAdapters == 0` → DXVK "No adapters found" →
`CreateDevice 8876086c` (D3DERR_INVALIDCALL) em loop.

Prova empírica (desktop, com o loader do sistema pré-carregado):

```
renamed driver (libvulkan.so)          -> dlopen devolve o handle do loader do sistema -> dlsym(HMI)=0 -> "undefined symbol: HMI"
real driver (libvulkan_freedreno.so)   -> handle novo                                     -> dlsym(HMI)=OK
copy       (libvulkan_custom.so)       -> handle novo                                     -> dlsym(HMI)=OK
```

Os projetos que **funcionam** (Winlator, LibertyRecomp) sempre carregam o pack pelo
**nome real do soname** (`libvulkan_freedreno.so`, `vulkan.purple.so`,
`custom_vulkan.so`) — nunca como `libvulkan.so`.

## Correção

1. `runtime/driver_android.cpp`
   - Escolhe o `.so` pelo **nome real** (um nome contendo `vulkan`, senão o maior
     ELF arm64) e passa esse nome ao `adrenotools_open_libvulkan`.
   - Se só existir `libvulkan.so`, copia para `libvulkan_custom.so` antes de
     carregar, para não colidir com o loader do sistema.
   - O *probe* agora resolve os entrypoints via instância + `dlsym` (loaders
     modernos recusam `vkGetInstanceProcAddr(VK_NULL_HANDLE, ...)`), grava o
     motivo no log e **cai para o driver do sistema** quando o custom não enumera
     device (`LB_DRIVER_FORCE=1` força o custom mesmo assim).
2. Launcher (`Fc2LauncherActivity.java`)
   - Import (zip e `.so` direto) **preserva o nome real** do driver.
   - `hasDriverLib()` aceita qualquer `*.so` com `vulkan` no nome.

## Verificação no device

Depois do build novo, o log deve mostrar:

```
driver: using .../libvulkan_freedreno.so
driver: ACTIVE ... (vulkan X.Y.Z, driver ...) from .../libvulkan_freedreno.so
```

e DXVK deve enumerar o device (fim do "No adapters found" e do loop).
