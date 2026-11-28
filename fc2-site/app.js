/* Far Cry 2 Android — site da comunidade (front-end).
 *
 * Fluxo:
 *  1. Primeiro acesso: um diálogo explica que o IP vira a conta; só depois de
 *     aceitar o site fala com o Supabase.
 *  2. `fc2_me` registra/retorna o perfil (o servidor lê o IP do cabeçalho).
 *  3. Os comandos vêm de `fc2_list_goals`; a curtida é `fc2_toggle_like`.
 *  4. O APK mais recente vem de `fc2_current_release` (a URL do GitHub que o
 *     CI grava a cada build), com um fallback direto para a API de releases.
 *
 * Somente a chave publishable fica no cliente. Nenhuma tabela é exposta:
 * todas as operações passam por funções RPC `security definer`. */
(() => {
  "use strict";

  const CFG = window.FC2_CONFIG;
  if (!CFG) { console.error("config.js não carregou"); return; }

  const $ = (id) => document.getElementById(id);
  const REST = CFG.SUPABASE_URL + "/rest/v1";
  const HDRS = {
    "apikey": CFG.SUPABASE_ANON_KEY,
    "Authorization": "Bearer " + CFG.SUPABASE_ANON_KEY,
    "Content-Type": "application/json"
  };

  /* ------------------------------- estado ------------------------------- */
  const state = { profile: null, goals: [], consented: false, busy: false };

  /* ------------------------------ utilidades ---------------------------- */
  function toast(msg, kind) {
    const t = $("toast");
    t.textContent = msg;
    t.className = "toast" + (kind ? " " + kind : "");
    t.hidden = false;
    clearTimeout(toast._t);
    toast._t = setTimeout(() => { t.hidden = true; }, 3800);
  }
  function esc(s) {
    return String(s == null ? "" : s).replace(/[&<>"']/g,
      (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  }
  function cleanHandle(h) { return String(h || "").replace(/^@+/, "").trim(); }
  function initials(name) {
    const s = cleanHandle(name) || "?";
    return s.slice(0, 1).toUpperCase();
  }
  function relTime(iso) {
    const t = Date.parse(iso);
    if (!t) return "";
    const d = (Date.now() - t) / 1000;
    if (d < 60) return "agora";
    if (d < 3600) return Math.floor(d / 60) + " min";
    if (d < 86400) return Math.floor(d / 3600) + " h";
    if (d < 604800) return Math.floor(d / 86400) + " d";
    return new Date(t).toLocaleDateString("pt-BR");
  }
  function humanSize(bytes) {
    if (!bytes) return "";
    const mb = bytes / 1048576;
    return (mb >= 10 ? mb.toFixed(0) : mb.toFixed(1)) + " MB";
  }
  function avatarStyle(url) {
    return url ? `background-image:url('${url.replace(/'/g, "%27")}')` : "";
  }

  /* ------------------------------ chamar RPC ---------------------------- */
  async function rpc(fn, payload) {
    const res = await fetch(`${REST}/rpc/${fn}`, {
      method: "POST",
      headers: HDRS,
      body: JSON.stringify(payload || {})
    });
    const text = await res.text();
    let data = null;
    try { data = text ? JSON.parse(text) : null; } catch (_) { data = text; }
    if (!res.ok) {
      const msg = (data && (data.message || data.error_description || data.error)) || res.statusText;
      throw new Error(msg || "falha na chamada");
    }
    return data;
  }

  /* -------------------------------- APK --------------------------------- */
  async function loadRelease() {
    const badge = $("apkBadge"), name = $("apkName"), meta = $("apkMeta"),
          dl = $("apkDownload"), hint = $("apkHint");
    const fallbackUrl = `https://github.com/${CFG.GITHUB_REPO}/releases/download/${CFG.RELEASE_TAG}/${CFG.APK_ASSET}`;

    let rel = null;
    try { const rows = await rpc("fc2_current_release"); rel = Array.isArray(rows) ? rows[0] : rows; }
    catch (e) { /* cai no fallback */ }

    if (rel && (rel.apk_url || rel.github_url)) {
      const url = rel.apk_url || rel.github_url;
      dl.href = url;
      dl.removeAttribute("aria-disabled");
      name.textContent = CFG.APK_ASSET;
      const bits = [];
      if (rel.version) bits.push(rel.version);
      if (rel.apk_size) bits.push(humanSize(rel.apk_size));
      if (rel.created_at) bits.push(relTime(rel.created_at));
      meta.textContent = bits.length ? bits.join(" · ") : "pronto para baixar";
      badge.textContent = "disponível";
      badge.className = "pill";
      if (rel.sha256) hint.innerHTML = `sha256: <code>${esc(rel.sha256.slice(0, 32))}…</code> · ` + hint.innerHTML.replace(/^sha256:[^·]*· /, "");
      return;
    }

    // fallback: a própria API pública de releases do GitHub
    try {
      const r = await fetch(`https://api.github.com/repos/${CFG.GITHUB_REPO}/releases/tags/${CFG.RELEASE_TAG}`,
        { headers: { "Accept": "application/vnd.github+json" } });
      if (r.ok) {
        const j = await r.json();
        const asset = (j.assets || []).find(a => a.name === CFG.APK_ASSET);
        if (asset) {
          dl.href = asset.browser_download_url;
          dl.removeAttribute("aria-disabled");
          name.textContent = asset.name;
          meta.textContent = [j.name || j.tag_name, humanSize(asset.size), relTime(asset.updated_at || j.published_at)].filter(Boolean).join(" · ");
          badge.textContent = "disponível";
          badge.className = "pill";
          return;
        }
      }
    } catch (e) { /* segue para indisponível */ }

    dl.href = fallbackUrl;
    dl.removeAttribute("aria-disabled");
    name.textContent = CFG.APK_ASSET;
    meta.textContent = "link direto da release";
    badge.textContent = "link direto";
    badge.className = "pill muted";
  }

  /* ------------------------------- perfil ------------------------------- */
  function paintMe() {
    const p = state.profile;
    const handle = cleanHandle(p && p.handle) || "visitante";
    $("meHandle").textContent = "@" + handle;
    $("meSub").textContent = p && p.handle ? "conta pelo seu IP" : "defina um @usuario para aparecer nas mensagens";
    const av = $("meAvatar");
    av.style.cssText = avatarStyle(p && p.avatar_url);
    av.style.background = p && p.avatar_url ? av.style.background : "#26301a";
    av.textContent = p && p.avatar_url ? "" : initials(handle);
    av.style.display = "grid"; av.style.placeItems = "center";
    av.style.fontWeight = "800"; av.style.color = "var(--sand-2)";
  }
  function paintPreview() {
    const h = cleanHandle($("inHandle").value) || "visitante";
    const a = $("inAvatar").value.trim();
    $("prevHandle").textContent = "@" + h;
    const av = $("prevAvatar");
    av.style.background = a ? `#26301a center/cover no-repeat url('${a.replace(/'/g, "%27")}')` : "#26301a";
    av.textContent = a ? "" : h.slice(0, 1).toUpperCase();
    av.style.display = "grid"; av.style.placeItems = "center";
    av.style.fontWeight = "800"; av.style.color = "var(--sand-2)";
  }

  async function registerMe() {
    try {
      const rows = await rpc("fc2_me");
      state.profile = Array.isArray(rows) ? rows[0] : rows;
      localStorage.setItem(CFG.PROFILE_CACHE_KEY, JSON.stringify(state.profile || {}));
      paintMe();
    } catch (e) {
      const cached = localStorage.getItem(CFG.PROFILE_CACHE_KEY);
      if (cached) { try { state.profile = JSON.parse(cached); paintMe(); } catch (_) {} }
      console.warn("fc2_me falhou:", e.message);
    }
  }

  async function saveProfile() {
    const handle = cleanHandle($("inHandle").value);
    const avatar = $("inAvatar").value.trim();
    const note = $("profileNote");
    note.className = "compose-note";
    note.textContent = "salvando…";
    try {
      const rows = await rpc("fc2_update_profile", { p_handle: handle || null, p_avatar: avatar || null });
      state.profile = Array.isArray(rows) ? rows[0] : rows;
      localStorage.setItem(CFG.PROFILE_CACHE_KEY, JSON.stringify(state.profile || {}));
      paintMe();
      $("profileModal").hidden = true;
      toast("Perfil salvo.", "ok");
      loadGoals();
    } catch (e) {
      note.className = "compose-note err";
      note.textContent = e.message;
    }
  }

  function openProfile() {
    const p = state.profile || {};
    $("inHandle").value = cleanHandle(p.handle) || "";
    $("inAvatar").value = p.avatar_url || "";
    $("profileNote").textContent = "";
    paintPreview();
    $("profileModal").hidden = false;
    setTimeout(() => $("inHandle").focus(), 40);
  }

  /* ------------------------------- feed --------------------------------- */
  function goalBadge(g) {
    let html = "";
    if (g.is_goal) html += `<span class="badge goal">meta</span>`;
    if (g.mine) html += `<span class="badge mine">sua</span>`;
    if (g.blocked) html += `<span class="badge blocked">bloqueada</span>`;
    return html;
  }
  function cardHTML(g, leaderId) {
    const who = cleanHandle(g.author_handle) || "anônimo";
    const av = g.author_avatar;
    const cls = ["card"];
    if (g.mine) cls.push("you");
    if (g.blocked) cls.push("blocked");
    if (g.id === leaderId) cls.push("leader");
    return `
      <article class="${cls.join(" ")}" data-id="${esc(g.id)}">
        <div class="vote">
          <button class="like ${g.liked ? "on" : ""}" type="button"
                  aria-pressed="${g.liked ? "true" : "false"}"
                  aria-label="Curtir" data-id="${esc(g.id)}">▲</button>
          <span class="n">${Number(g.likes_count) || 0}</span>
          <span class="lbl">curtidas</span>
        </div>
        <div class="card-body">
          <div class="card-top">
            <div class="card-who">
              <span class="avatar" style="${av ? `background-image:url('${esc(av)}')` : ""}">${av ? "" : esc(initials(who))}</span>
              <strong>@${esc(who)}</strong>
            </div>
            <span class="card-time">${esc(relTime(g.created_at))}</span>
            ${goalBadge(g)}
            ${g.id === leaderId ? `<span class="lead-tag">◆ mais curtida</span>` : ""}
          </div>
          <p class="card-txt">${esc(g.body)}</p>
          ${g.mine ? `<div class="card-foot"><button class="link del" type="button" data-id="${esc(g.id)}">apagar minha mensagem</button></div>` : ""}
        </div>
      </article>`;
  }

  function paintGoals() {
    const list = $("list"), empty = $("empty");
    const goals = state.goals;
    if (!goals.length) {
      list.innerHTML = "";
      empty.hidden = false;
    } else {
      empty.hidden = true;
      const leaderId = goals.find(g => (Number(g.likes_count) || 0) > 0 && !g.blocked)?.id;
      list.innerHTML = goals.map(g => cardHTML(g, leaderId)).join("");
    }
    const totalLikes = goals.reduce((a, g) => a + (Number(g.likes_count) || 0), 0);
    const top = goals.find(g => (Number(g.likes_count) || 0) > 0 && !g.blocked);
    $("statGoals").textContent = goals.length;
    $("statLikes").textContent = totalLikes;
    $("statTop").textContent = top ? (Number(top.likes_count) || 0) + "▲" : "—";
  }

  async function loadGoals() {
    try {
      const rows = await rpc("fc2_list_goals");
      state.goals = Array.isArray(rows) ? rows : [];
      paintGoals();
    } catch (e) {
      console.warn("listar falhou:", e.message);
    }
  }

  async function postGoal(body, isGoal) {
    if (state.busy) return;
    const note = $("composeNote");
    const text = body.trim();
    if (text.length < 3) { note.className = "compose-note err"; note.textContent = "Escreva pelo menos 3 caracteres."; return; }

    // /goal marcado pela caixa ou digitado no texto
    const hasPrefix = CFG.GOAL_PREFIXES.some(p => text.toLowerCase().startsWith(p));
    const finalBody = (isGoal && !hasPrefix) ? "/goal " + text : text;

    state.busy = true;
    $("btnSend").disabled = true;
    note.className = "compose-note";
    note.textContent = "publicando…";
    try {
      const rows = await rpc("fc2_post_goal", { p_body: finalBody });
      const row = Array.isArray(rows) ? rows[0] : rows;
      if (row && row.blocked) {
        note.className = "compose-note err";
        note.textContent = "Publicado, mas marcado como bloqueado: parece uma instrução destrutiva, então a IA não vai executar.";
      } else {
        note.className = "compose-note ok";
        note.textContent = "Comando publicado.";
      }
      $("body").value = ""; $("count").textContent = "0"; $("isGoal").checked = false;
      await loadGoals();
    } catch (e) {
      note.className = "compose-note err";
      note.textContent = e.message;
    } finally {
      state.busy = false;
      $("btnSend").disabled = false;
    }
  }

  async function toggleLike(goalId, btn) {
    if (state.busy) return;
    state.busy = true;
    try {
      const rows = await rpc("fc2_toggle_like", { p_goal_id: goalId });
      const r = Array.isArray(rows) ? rows[0] : rows;
      const g = state.goals.find(x => x.id === goalId);
      if (g && r) { g.liked = r.liked; g.likes_count = r.likes_count; }
      paintGoals();
    } catch (e) {
      toast(e.message, "err");
    } finally {
      state.busy = false;
    }
  }

  async function deleteGoal(goalId) {
    if (!confirm("Apagar essa mensagem? Não dá para desfazer.")) return;
    try {
      await rpc("fc2_delete_goal", { p_goal_id: goalId });
      toast("Mensagem apagada.", "ok");
      loadGoals();
    } catch (e) { toast(e.message, "err"); }
  }

  /* ------------------------------- eventos ------------------------------ */
  function bind() {
    $("composeForm").addEventListener("submit", (e) => {
      e.preventDefault();
      postGoal($("body").value, $("isGoal").checked);
    });
    $("body").addEventListener("input", (e) => { $("count").textContent = e.target.value.length; });

    $("list").addEventListener("click", (e) => {
      const like = e.target.closest(".like");
      if (like) { toggleLike(like.dataset.id, like); return; }
      const del = e.target.closest(".del");
      if (del) { deleteGoal(del.dataset.id); }
    });

    $("btnReload").addEventListener("click", () => { loadGoals(); loadRelease(); });
    $("btnProfile").addEventListener("click", openProfile);
    $("btnEditProfile").addEventListener("click", openProfile);
    $("inHandle").addEventListener("input", paintPreview);
    $("inAvatar").addEventListener("input", paintPreview);
    $("profileCancel").addEventListener("click", () => { $("profileModal").hidden = true; });
    $("profileSave").addEventListener("click", saveProfile);

    $("apkCopy").addEventListener("click", async () => {
      const href = $("apkDownload").href;
      try { await navigator.clipboard.writeText(href); toast("Link copiado.", "ok"); }
      catch (_) { toast(href); }
    });

    // consentimento
    $("consentAccept").addEventListener("click", async () => {
      localStorage.setItem(CFG.CONSENT_STORAGE_KEY, "1");
      state.consented = true;
      $("consentModal").hidden = true;
      await boot();
    });
    $("consentDecline").addEventListener("click", () => {
      $("consentModal").hidden = true;
      $("composeNote").className = "compose-note err";
      $("composeNote").textContent = "Você precisa concordar para enviar comandos e curtir.";
      $("body").disabled = true;
      $("btnSend").disabled = true;
    });

    ["consentModal", "profileModal"].forEach((id) => {
      $(id).addEventListener("click", (e) => { if (e.target.id === id && id === "profileModal") $(id).hidden = true; });
    });
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape") { $("profileModal").hidden = true; }
    });
  }

  /* -------------------------------- boot -------------------------------- */
  async function boot() {
    await Promise.all([registerMe(), loadRelease(), loadGoals()]);
    setInterval(() => { loadGoals(); loadRelease(); }, CFG.REFRESH_MS);
  }

  bind();
  state.consented = localStorage.getItem(CFG.CONSENT_STORAGE_KEY) === "1";
  if (state.consented) {
    boot();
  } else {
    $("consentModal").hidden = false;
  }
})();
