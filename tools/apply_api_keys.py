#!/usr/bin/env python3
"""apply_api_keys — leva as chaves enviadas no site ate o 9router.

O site guarda a chave como "pending" no Supabase. Este script (que roda no
servidor de confianca, nunca no navegador) faz o resto:

  1. le as chaves pendentes de fc2_api_keys;
  2. valida cada uma contra o Token Harbor (https://tokenharbor.ai/v1/models).
     A chave so funciona se o e-mail estiver verificado, entao a validacao
     separa "email nao verificado / chave errada" de "ok";
  3. adiciona as validas no 9router (POST /api/providers) como uma conexao
     do provider node "Token Harbor";
  4. marca cada chave como added / invalid / rejected no Supabase.

A senha do dashboard do 9router fica FORA do site e do repositorio: ela vem de
~/.config/fc2-9router.env (mode 600) ou das variaveis de ambiente.

Uso:
    python3 tools/apply_api_keys.py            # aplica tudo que esta pending
    python3 tools/apply_api_keys.py --dry-run  # so valida, nao adiciona
    python3 tools/apply_api_keys.py --check    # apenas conta as pendentes

Arquivo de configuracao (~/.config/fc2-9router.env):
    NINE_ROUTER_URL=https://9router-production-5650776a.up.railway.app
    NINE_ROUTER_PASSWORD=...
    # opcional: sobrescreve os do site (senao usa supabase.env)
    FC2_SUPABASE_URL=...
    FC2_SUPABASE_ANON_KEY=...         # para ler (RLS permite so as RPCs)
    FC2_SUPABASE_SERVICE_KEY=...      # para marcar added/invalid (obrigatorio)
"""
import argparse
import json
import os
import sys
import urllib.error
import urllib.request
from http.cookiejar import CookieJar

HERE = os.path.dirname(os.path.abspath(__file__))
CONF_PATHS = [
    os.path.expanduser("~/.config/fc2-9router.env"),
    os.path.join(HERE, "..", "supabase.env"),
]
TOKEN_HARBOR = "https://tokenharbor.ai/v1"


# ------------------------------------------------------------------ conf ---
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
            conf.setdefault(k.strip(), v.strip().strip('"').strip("'"))
    # o ambiente vence o arquivo
    for k in ("NINE_ROUTER_URL", "NINE_ROUTER_PASSWORD", "FC2_SUPABASE_URL",
              "FC2_SUPABASE_ANON_KEY", "FC2_SUPABASE_SERVICE_KEY"):
        if os.environ.get(k):
            conf[k] = os.environ[k]
    return conf


def req(url, method="GET", body=None, headers=None):
    data = None
    if body is not None:
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
    h = {"Content-Type": "application/json", "User-Agent": "fc2-goal-runner"}
    h.update(headers or {})
    r = urllib.request.Request(url, data=data, method=method, headers=h)
    try:
        with urllib.request.urlopen(r, timeout=45) as x:
            raw = x.read().decode()
            return x.status, (json.loads(raw) if raw.strip().startswith(("{", "[")) else raw)
    except urllib.error.HTTPError as e:
        raw = e.read().decode()
        try:
            return e.code, json.loads(raw)
        except Exception:
            return e.code, raw[:400]
    except Exception as e:
        return 0, str(e)


# --------------------------------------------------------------- supabase ---
def sb_rpc(conf, fn, payload=None, service=False):
    key = conf.get("FC2_SUPABASE_SERVICE_KEY") if service else conf.get("FC2_SUPABASE_ANON_KEY")
    url = conf["FC2_SUPABASE_URL"]
    return req(f"{url}/rest/v1/rpc/{fn}", "POST", payload or {},
               {"apikey": key, "Authorization": "Bearer " + key})


def sb_patch(conf, table, filt, body):
    key = conf["FC2_SUPABASE_SERVICE_KEY"]
    url = conf["FC2_SUPABASE_URL"]
    return req(f"{url}/rest/v1/{table}?{filt}", "PATCH", body,
               {"apikey": key, "Authorization": "Bearer " + key,
                "Prefer": "return=minimal"})


def pending_keys(conf):
    """Le as chaves pendentes pela service key (as RPCs do site nao as expoem)."""
    key = conf["FC2_SUPABASE_SERVICE_KEY"]
    url = conf["FC2_SUPABASE_URL"]
    st, d = req(f"{url}/rest/v1/fc2_api_keys?status=eq.pending&select=id,label,api_key,submitter_id",
                "GET", None, {"apikey": key, "Authorization": "Bearer " + key})
    if st != 200:
        print(f"erro ao ler pendentes: {st} {d}", file=sys.stderr)
        return []
    return d if isinstance(d, list) else []


# -------------------------------------------------------------- validate ---
def validate_key(api_key):
    """Uma chave do Token Harbor so serve se o e-mail estiver verificado.
    Retorna (ok, motivo)."""
    st, d = req(f"{TOKEN_HARBOR}/models", headers={"Authorization": "Bearer " + api_key})
    if st == 200:
        return True, "ok"
    msg = ""
    if isinstance(d, dict):
        msg = (d.get("error") or {})
        msg = msg.get("message") if isinstance(msg, dict) else str(msg)
    msg = msg or (d if isinstance(d, str) else "") or f"http {st}"
    low = msg.lower()
    if "verif" in low or "email" in low or "confirm" in low:
        return False, "e-mail nao verificado no Token Harbor"
    if st in (401, 403):
        return False, "chave invalida ou sem permissao"
    if st == 429:
        return False, "limite de requisicoes (tente de novo depois)"
    return False, f"falhou ({msg})"


# --------------------------------------------------------------- 9router ---
def login_9router(conf):
    cj = CookieJar()
    opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(cj))
    url = conf["NINE_ROUTER_URL"].rstrip("/")
    pw = conf["NINE_ROUTER_PASSWORD"]
    body = json.dumps({"password": pw}).encode()
    r = urllib.request.Request(f"{url}/api/auth/login", data=body, method="POST",
                               headers={"Content-Type": "application/json"})
    with opener.open(r, timeout=30) as x:
        ok = json.loads(x.read().decode())
    if not ok.get("success"):
        raise RuntimeError("login no 9router falhou")
    return opener, url


def token_harbor_node(opener, url):
    r = urllib.request.Request(f"{url}/api/provider-nodes")
    with opener.open(r, timeout=30) as x:
        d = json.loads(x.read().decode())
    for n in d.get("nodes", []):
        if (n.get("name") or "").strip().lower() == "token harbor":
            return n
    return None


def add_key(conf, opener, url, node, api_key, label, dry=False):
    payload = {
        "provider": node["id"],
        "apiKey": api_key,
        "name": label or "Site (Token Harbor)",
        "testStatus": "unknown",
    }
    if dry:
        return 200, {"dry_run": True}
    r = urllib.request.Request(f"{url}/api/providers", data=json.dumps(payload).encode(),
                               method="POST", headers={"Content-Type": "application/json"})
    try:
        with opener.open(r, timeout=45) as x:
            return x.status, json.loads(x.read().decode())
    except urllib.error.HTTPError as e:
        raw = e.read().decode()
        try:
            return e.code, json.loads(raw)
        except Exception:
            return e.code, raw[:300]


# ------------------------------------------------------------------ main ---
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true", help="valida mas nao adiciona")
    ap.add_argument("--check", action="store_true", help="so conta as pendentes")
    args = ap.parse_args()

    conf = load_conf()
    for k in ("FC2_SUPABASE_URL", "FC2_SUPABASE_ANON_KEY", "FC2_SUPABASE_SERVICE_KEY",
              "NINE_ROUTER_URL", "NINE_ROUTER_PASSWORD"):
        if not conf.get(k):
            print(f"erro: falta {k} (em ~/.config/fc2-9router.env)", file=sys.stderr)
            return 2

    pend = pending_keys(conf)
    print(f"chaves pendentes: {len(pend)}")
    if args.check or not pend:
        return 0

    opener, url = login_9router(conf)
    node = token_harbor_node(opener, url)
    if not node:
        print("erro: provider 'Token Harbor' nao existe no 9router", file=sys.stderr)
        return 1
    print(f"provider node: {node['name']} ({node['id']})")

    added = invalid = failed = 0
    for k in pend:
        kid, key = k["id"], k["api_key"]
        masked = key[:4] + "..." + key[-4:]
        ok, why = validate_key(key)
        if not ok:
            print(f"  [{masked}] invalida: {why}")
            sb_patch(conf, "fc2_api_keys", f"id=eq.{kid}", {"status": "invalid", "error": why})
            invalid += 1
            continue
        st, resp = add_key(conf, opener, url, node, key, k.get("label"), args.dry_run)
        if st in (200, 201):
            note = "validada (dry-run)" if args.dry_run else "adicionada ao 9router"
            print(f"  [{masked}] {note}")
            if not args.dry_run:
                sb_patch(conf, "fc2_api_keys", f"id=eq.{kid}",
                         {"status": "added", "error": None, "applied_at": "now()"})
            added += 1
        elif st == 409:
            print(f"  [{masked}] ja existia no 9router")
            sb_patch(conf, "fc2_api_keys", f"id=eq.{kid}",
                     {"status": "added", "error": "ja existia"})
            added += 1
        else:
            print(f"  [{masked}] erro ao adicionar: {st} {str(resp)[:160]}")
            failed += 1

    print(f"resultado: {added} adicionadas, {invalid} invalidas, {failed} com erro")
    return 0


if __name__ == "__main__":
    sys.exit(main())
