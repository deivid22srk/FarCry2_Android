#!/usr/bin/env python3
"""watch_goals — vigia os comandos da comunidade e mostra o que fazer.

Fica consultando o site (via Supabase) e, quando aparece um comando com
curtidas que ainda nao foi resolvido, imprime "A FAZER" e para de repetir
aquele id. Sem comando, imprime "aguardando" de tempos em tempos.

    python3 tools/watch_goals.py                # vigia para sempre
    python3 tools/watch_goals.py --once         # uma checagem e sai
    python3 tools/watch_goals.py --interval 20  # segundos entre checagens
    python3 tools/watch_goals.py --log X.txt    # grava tudo em X.txt

Saida de uma linha por evento, para poder ser lida de um log:
    2026-11-29T00:10:00 pendentes=0 proximo=- aguardando
    2026-11-29T00:12:30 pendentes=1 proximo=abc123 "adicionar gamepad" A FAZER
"""
import argparse
import datetime
import json
import os
import sys
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
CONF_PATHS = [
    os.path.expanduser("~/.config/fc2-9router.env"),
    os.path.join(HERE, "..", "supabase.env"),
]
DONE = {"done", "skipped", "cancelled", "rejected"}


def conf():
    c = {}
    for p in CONF_PATHS:
        if not os.path.isfile(p):
            continue
        for line in open(p, encoding="utf-8"):
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            c.setdefault(k.strip(), v.strip().strip('"').strip("'"))
    for k in ("FC2_SUPABASE_URL", "FC2_SUPABASE_ANON_KEY"):
        if os.environ.get(k):
            c[k] = os.environ[k]
    return c


def rpc(c, fn, payload=None):
    key = c.get("FC2_SUPABASE_ANON_KEY")
    req = urllib.request.Request(
        f"{c['FC2_SUPABASE_URL']}/rest/v1/rpc/{fn}",
        data=json.dumps(payload or {}).encode(), method="POST",
        headers={"apikey": key, "Authorization": "Bearer " + key,
                 "Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=30) as r:
        body = r.read().decode()
    return json.loads(body) if body else None


def stamp():
    return datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--once", action="store_true")
    ap.add_argument("--interval", type=int, default=30)
    ap.add_argument("--log", default=None)
    a = ap.parse_args()

    c = conf()
    if not c.get("FC2_SUPABASE_URL") or not c.get("FC2_SUPABASE_ANON_KEY"):
        print("erro: faltam credenciais (supabase.env)", file=sys.stderr)
        return 2

    out = open(a.log, "a", buffering=1, encoding="utf-8") if a.log else sys.stdout
    announced = set()
    idle_ticks = 0

    def emit(line):
        out.write(line + "\n")
        if out is not sys.stdout:
            out.flush()

    try:
        while True:
            try:
                goals = rpc(c, "fc2_list_goals") or []
            except urllib.error.URLError as e:
                emit(f"{stamp()} erro ao consultar: {e}")
                if a.once:
                    return 1
                time.sleep(a.interval)
                continue

            # executaveis = nao bloqueadas, nao resolvidas
            runnable = [g for g in goals if not g.get("blocked")
                        and (g.get("status") or "open") not in DONE]
            fresh = [g for g in runnable if g["id"] not in announced]
            n = len(runnable)

            if fresh:
                # o do topo do ranking (fc2_list_goals ja ordena por curtidas)
                top = fresh[0]
                announced.add(top["id"])
                body = (top.get("body") or "").strip().replace("\n", " ")
                likes = top.get("likes_count") or 0
                emit(f'{stamp()} pendentes={n} proximo={top["id"][:8]} likes={likes} A FAZER "{body[:70]}"')
                idle_ticks = 0
                if a.once:
                    return 0
            else:
                idle_ticks += 1
                # loga so de vez em quando para nao encher
                if a.once or idle_ticks % 10 == 1:
                    emit(f"{stamp()} pendentes={n} proximo=- aguardando" if n == 0
                         else f"{stamp()} pendentes={n} (todos ja anunciados) aguardando")

            if a.once:
                return 0
            time.sleep(a.interval)
    except KeyboardInterrupt:
        emit(f"{stamp()} monitor parado")
        return 0
    finally:
        if out is not sys.stdout:
            out.close()


if __name__ == "__main__":
    sys.exit(main())
