/* Configuração pública do site.
 *
 * Só a chave publishable/anon entra aqui: é ela que o navegador pode ter.
 * Toda a escrita passa por funções RPC no Supabase que leem o IP no SERVIDOR
 * (cabeçalho do Cloudflare), então o cliente não escolhe a própria identidade
 * e não existe chave de serviço neste arquivo. */
window.FC2_CONFIG = {
  SUPABASE_URL: "https://hmxnfddozeoovrajjvvd.supabase.co",
  SUPABASE_ANON_KEY: "sb_publishable_fum3NEbdeS5NGunPZNmRGA_XzD8Iq-x",

  /* repo público onde o CI mantém a release fixa "apk-latest".
   * A release e o nome do asset nunca mudam: o CI apaga e reenvia o APK a cada
   * build, então esta URL é sempre a do APK mais recente. */
  GITHUB_REPO: "deivid22srk/FarCry2_Android",
  RELEASE_TAG: "apk-latest",
  APK_ASSET: "FarCry2.apk",

  /* roda de conversa: /goal e /meta marcam uma mensagem como meta */
  GOAL_PREFIXES: ["/goal", "/meta"],

  CONSENT_STORAGE_KEY: "fc2_consent_v1",
  PROFILE_CACHE_KEY: "fc2_profile_v1",

  REFRESH_MS: 45000,
  /* o painel ao vivo atualiza bem mais rapido que o resto */
  LIVE_MS: 8000
};
