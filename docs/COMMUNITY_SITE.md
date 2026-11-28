# Comandos da comunidade (site + Supabase)

Um site onde as pessoas escrevem o que a IA deve fazer no port de Far Cry 2
Android, votam e baixam o APK mais recente. A mensagem **mais curtida** (e que
não seja destrutiva) é a próxima tarefa executada.

- Site publicado: **https://fc2-android.netlify.app**
- Backend: Supabase (`hmxnfddozeoovrajjvvd`), projeto compartilhado `portix`.
- APK: release fixa **`apk-latest`** no repositório público `FarCry2_Android`.

## Como funciona

```
visitante ──► site (Netlify) ──► RPC no Supabase ──► tabelas fc2_*
                                        ▲
                                        │ escreve a URL do APK
                       CI (GitHub Actions) ─► release fixa apk-latest
```

1. **Primeiro acesso:** o site mostra um diálogo explicando que o IP será
   guardado e usado como conta. Só depois de "Concordar e continuar" ele fala
   com o Supabase.
2. **Perfil:** o usuário escolhe um `@usuario` e uma URL de capa (opcional).
3. **Comandos:** qualquer um publica; marcar `/goal` (ou a caixa) marca como
   meta. Mensagens com padrão destrutivo (`drop table`, `rm -rf`, `git push
   --force`…) são gravadas mas ficam **`blocked`** e nunca são executadas.
4. **Votos:** um toque = uma curtida por conta (chave primária `goal_id+voter_id`).

## O IP como conta (e por que no servidor)

O Supabase recebe o IP real do visitante no cabeçalho da requisição
(`sb-forwarded-for` / `cf-connecting-ip`). As funções RPC leem esse valor
**no servidor** (`fc2_client_ip()`), então o navegador não escolhe a própria
identidade — não há como se passar por outra conta sem falsificar o IP.

Nenhuma tabela é exposta: RLS ligada em todas, `revoke all` para `anon`, e só
as funções `security definer` são executáveis. A chave no site é a
**publishable** (pode ser pública).

## Banco (prefixo `fc2_`)

| objeto | papel |
|---|---|
| `fc2_profiles` | conta: `ip` (único), `handle`, `avatar_url`, `consented_at` |
| `fc2_goals` | comandos: `body`, `is_goal`, `blocked`, `status` |
| `fc2_likes` | curtidas (PK `goal_id` + `voter_id`) |
| `fc2_me()` | registra/retorna o perfil do IP |
| `fc2_update_profile(handle, avatar)` | grava `@usuario` e capa |
| `fc2_post_goal(body)` | publica (marca `goal` e `blocked`) |
| `fc2_toggle_like(goal_id)` | curte/descurte |
| `fc2_list_goals()` | lista ordenada por curtidas + `liked`/`mine` |
| `fc2_delete_goal(goal_id)` | apaga a própria mensagem |

### O APK é um link fixo

O site aponta direto para a release **`apk-latest`** do repositório público:

```
https://github.com/deivid22srk/FarCry2_Android/releases/download/apk-latest/FarCry2.apk
```

O workflow apaga e reenvia o asset dessa release a cada build, então a URL nunca
muda e **nenhuma tabela precisa ser atualizada**. A API do GitHub é usada apenas
para mostrar tamanho e data; o download funciona mesmo sem ela.

## A IA (o agente)

O agente lê o ranking com `tools/goal.py`:

```sh
export FC2_SUPABASE_URL="https://hmxnfddozeoovrajjvvd.supabase.co"
export FC2_SUPABASE_ANON_KEY="<publishable>"      # ver config.js

python3 tools/goal.py          # a próxima meta (mais curtida, não bloqueada)
python3 tools/goal.py --all    # ranking completo
python3 tools/goal.py --check  # rc=0 se há meta; rc=10 se nada pendente
python3 tools/goal.py --json   # saída crua
```

Fluxo do agente: se **nada pendente**, espera; quando houver meta com curtidas,
executa (se não for destrutiva) e marca o item como feito/`rejected` conforme o
caso.

## Recompilar o site (Netlify)

Os arquivos ficam neste repositório (pasta `fc2-site/`). Para publicar de novo:

```sh
python3 - <<'PY'
import zipfile, os
src="fc2-site"; out="/tmp/fc2-site.zip"
with zipfile.ZipFile(out,"w",zipfile.ZIP_DEFLATED) as z:
    for f in ["index.html","style.css","app.js","config.js"]:
        z.write(os.path.join(src,f), f)
PY
curl -X POST "https://api.netlify.com/api/v1/sites/97a0f561-7a88-4d6b-b62e-3eabf14ef8d0/deploys" \
  -H "Authorization: Bearer $NETLIFY_TOKEN" -H "Content-Type: application/zip" \
  --data-binary @/tmp/fc2-site.zip
```

## Segredos

- O site usa apenas a chave publishable (pode ser pública).
- O GitHub Actions não precisa de nenhum segredo do Supabase para o APK; o
  workflow usa o próprio `GITHUB_TOKEN` para publicar na release `apk-latest`.
  (Os secrets `SUPABASE_*` que existirem no repositório ficam sem uso.)
