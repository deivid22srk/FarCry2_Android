#!/usr/bin/env python3
"""goal — lê os comandos da comunidade no Supabase e mostra o que fazer.

Uso (pela IA ou por qualquer um no terminal):

    python3 tools/goal.py            # topo do ranking (a meta a executar)
    python3 tools/goal.py --all      # lista tudo, ordenado por curtidas
    python3 tools/goal.py --json     # saída crua para scripts
    python3 tools/goal.py --check    # modo "nada pendente": só diz se há meta

A ordenação é por curtidas; a primeira não bloqueada é o próximo trabalho.
Mensagens marcadas `blocked` (padrão destrutivo detectado no servidor) nunca
são devolvidas como meta executável.

As credenciais vêm de variáveis de ambiente ou de ~/.config/fc2-goal.env:
    FC2_SUPABASE_URL
    FC2_SUPABASE_ANON_KEY
"""
import json
import os
import sys
import urllib.error
import urllib.request

CONF_PATHS = [
    os.path.expanduser("~/.config/fc2-goal.env"),
    os.path.join(os.path.dirname(__file__), "..", "supabase.env"),
]


def load_conf():
    url = os.environ.get("FC2_SUPABASE_URL")
    key = os.environ.get("FC2_SUPABASE_ANON_KEY")
    if url and key:
        return url, key
    for p in CONF_PATHS:
        if not os.path.isfile(p):
            continue
        for line in open(p, encoding="utf-8"):
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            k, v = k.strip(), v.strip().strip('"').strip("'")
            if k in ("FC2_SUPABASE_URL", "SUPABASE_URL"):
                url = v
            elif k in ("FC2_SUPABASE_ANON_KEY", "SUPABASE_ANON_KEY"):
                key = v
    return url, key


def rpc(url, key, fn, payload=None):
    req = urllib.request.Request(
        f"{url}/rest/v1/rpc/{fn}",
        data=json.dumps(payload or {}).encode(),
        method="POST",
        headers={
            "apikey": key,
            "Authorization": "Bearer " + key,
            "Content-Type": "application/json",
        },
    )
    with urllib.request.urlopen(req, timeout=30) as r:
        body = r.read().decode()
    return json.loads(body) if body else None


def fmt(g, rank=None):
    likes = g.get("likes_count") or 0
    tag = []
    if g.get("is_goal"):
        tag.append("GOAL")
    if g.get("blocked"):
        tag.append("BLOQUEADA")
    if g.get("mine"):
        tag.append("sua")
    head = f"{('#' + str(rank)) if rank else '   '} {likes:>3} ▲"
    if tag:
        head += "  [" + " ".join(tag) + "]"
    who = g.get("author_handle") or "anonimo"
    body = (g.get("body") or "").strip().replace("\n", " ")
    return f"{head}  @{who}: {body}"


def main():
    args = sys.argv[1:]
    url, key = load_conf()
    if not url or not key:
        print("erro: defina FC2_SUPABASE_URL e FC2_SUPABASE_ANON_KEY "
              "(ou crie ~/.config/fc2-goal.env)", file=sys.stderr)
        return 2

    try:
        goals = rpc(url, key, "fc2_list_goals") or []
    except urllib.error.URLError as e:
        print(f"erro ao consultar o Supabase: {e}", file=sys.stderr)
        return 1

    if "--json" in args:
        print(json.dumps(goals, indent=2, ensure_ascii=False))
        return 0

    if not goals:
        print("Nenhum comando da comunidade ainda.")
        return 0

    runnable = [g for g in goals if not g.get("blocked")]

    if "--check" in args:
        if runnable and (runnable[0].get("likes_count") or 0) > 0:
            print("HA META: " + fmt(runnable[0]))
            return 0
        print("Nada pendente (nenhuma meta com curtidas).")
        return 10

    if "--all" in args:
        for i, g in enumerate(goals, 1):
            print(fmt(g, i))
        blocked = [g for g in goals if g.get("blocked")]
        if blocked:
            print(f"\n{len(blocked)} mensagem(ns) bloqueada(s) (nao executaveis).")
        return 0

    # padrao: a proxima meta
    if not runnable or (runnable[0].get("likes_count") or 0) == 0:
        print("Nada pendente: nenhuma meta com curtidas ainda.")
        print("(os comandos chegam pelo site; rode de novo quando houver votos)")
        return 10
    top = runnable[0]
    print("Proxima meta (mais curtida, nao bloqueada):")
    print("  " + fmt(top))
    print(f"  id: {top['id']}")
    others = [g for g in runnable[1:6] if (g.get('likes_count') or 0) > 0]
    if others:
        print("\nNa fila:")
        for i, g in enumerate(others, 2):
            print("  " + fmt(g, i))
    return 0


if __name__ == "__main__":
    sys.exit(main())
