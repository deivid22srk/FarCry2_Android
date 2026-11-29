#!/usr/bin/env python3
"""goal — lê os comandos da comunidade no Supabase e mostra o que fazer.

Uso (pela IA ou por qualquer um no terminal):

    python3 tools/goal.py            # topo do ranking (a meta a executar)
    python3 tools/goal.py --all      # lista tudo, ordenado por curtidas
    python3 tools/goal.py --json     # saída crua para scripts
    python3 tools/goal.py --check    # modo "nada pendente": só diz se há meta

Como o agente marca o andamento (aparece no painel "Ao vivo" do site):

    python3 tools/goal.py --start <id> [--note "texto"]   # em execução
    python3 tools/goal.py --progress <id> <0-100> [--note ...]
    python3 tools/goal.py --done <id> [--note "resumo"]
    python3 tools/goal.py --skip <id> [--note "por que pulei"]
    python3 tools/goal.py --cancel <id> [--note "por que cancelei"]

A ordenação é por curtidas; a primeira não bloqueada é o próximo trabalho.
Mensagens marcadas `blocked` (padrão destrutivo detectado no servidor) nunca
são devolvidas como meta executável.

As credenciais vêm de variáveis de ambiente ou de ~/.config/... :
    FC2_SUPABASE_URL, FC2_SUPABASE_ANON_KEY  (leitura)
    FC2_RUNNER_TOKEN                          (marcar estado; em
                                               ~/.config/fc2-9router.env)
"""
import json
import os
import sys
import urllib.error
import urllib.request

CONF_PATHS = [
    os.path.expanduser("~/.config/fc2-9router.env"),
    os.path.expanduser("~/.config/fc2-goal.env"),
    os.path.join(os.path.dirname(__file__), "..", "supabase.env"),
]
STATUS_OF = {"start": "running", "done": "done", "skip": "skipped", "cancel": "cancelled",
             "pause": "paused"}
# estados finais: nao voltam para a fila
DONE = {"done", "skipped", "cancelled", "rejected"}


def load_conf():
    conf = {}
    for p in CONF_PATHS:
        if not os.path.isfile(p):
            continue
        for line in open(p, encoding="utf-8"):
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            k, v = k.strip(), v.strip().strip('"').strip("'")
            conf.setdefault(k, v)
    # aliases historicos
    for a, b in (("SUPABASE_URL", "FC2_SUPABASE_URL"),
                 ("SUPABASE_ANON_KEY", "FC2_SUPABASE_ANON_KEY")):
        if conf.get(a) and not conf.get(b):
            conf[b] = conf[a]
    for k in ("FC2_SUPABASE_URL", "FC2_SUPABASE_ANON_KEY", "FC2_RUNNER_TOKEN"):
        if os.environ.get(k):
            conf[k] = os.environ[k]
    return conf, conf.get("FC2_SUPABASE_URL"), conf.get("FC2_SUPABASE_ANON_KEY")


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


def mark(conf, url, key, args, flag, status, goal_id=None, progress=None):
    """Muda o estado de um comando no painel ao vivo."""
    token = conf.get("FC2_RUNNER_TOKEN")
    if not token:
        print("erro: falta FC2_RUNNER_TOKEN (em ~/.config/fc2-9router.env)", file=sys.stderr)
        return 2
    if goal_id is None:
        i = args.index(f"--{flag}")
        if i + 1 >= len(args):
            print(f"uso: --{flag} <id> [--note texto]", file=sys.stderr)
            return 2
        goal_id = args[i + 1]
    note = None
    if "--note" in args:
        j = args.index("--note")
        if j + 1 < len(args):
            note = args[j + 1]
    try:
        if flag == "progress":
            rpc(url, key, "fc2_log_event",
                {"p_token": token, "p_goal_id": goal_id, "p_kind": "progress", "p_note": note})
            r = rpc(url, key, "fc2_set_status",
                    {"p_token": token, "p_goal_id": goal_id, "p_status": "running",
                     "p_note": note, "p_progress": int(progress)})
        else:
            r = rpc(url, key, "fc2_set_status",
                    {"p_token": token, "p_goal_id": goal_id, "p_status": status, "p_note": note})
    except urllib.error.URLError as e:
        print(f"erro: {e}", file=sys.stderr)
        return 1
    row = r[0] if isinstance(r, list) and r else r
    print(f"estado -> {status}" + (f" ({progress}%)" if progress is not None else "")
          + f"  id={goal_id}")
    if isinstance(row, dict) and row.get("status_note"):
        print("  nota:", row["status_note"])
    return 0


def main():
    args = sys.argv[1:]
    conf, url, key = load_conf()
    if not url or not key:
        print("erro: defina FC2_SUPABASE_URL e FC2_SUPABASE_ANON_KEY "
              "(ou crie ~/.config/fc2-goal.env)", file=sys.stderr)
        return 2

    # marcar andamento (aparece no painel "Ao vivo" do site)
    for flag, status in STATUS_OF.items():
        if f"--{flag}" in args:
            return mark(conf, url, key, args, flag, status)
    if "--progress" in args:
        i = args.index("--progress")
        if i + 2 >= len(args):
            print("uso: --progress <id> <0-100> [--note texto]", file=sys.stderr)
            return 2
        return mark(conf, url, key, args, "progress", None,
                    goal_id=args[i + 1], progress=args[i + 2])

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

    runnable = [g for g in goals if not g.get("blocked")
                and (g.get("status") or "open") not in DONE]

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
