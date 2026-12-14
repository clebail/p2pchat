// Le popup : selon l'état de P2P Chat (fermé, extension pas associée, coffre verrouillé), ce qu'il faut faire ;
// sinon les entrées du site de l'onglet, une recherche, l'ajout du site. Tout passe par background.js.

const $ = (id) => document.getElementById(id);
const t = (key, ...args) => chrome.i18n.getMessage(key, args) || key;
let tab = null;
let watching = null; // attente du déverrouillage

const ask = (request) => chrome.runtime.sendMessage({ request });

function translate() {
  for (const el of document.querySelectorAll("[data-i18n]")) el.textContent = t(el.dataset.i18n);
  for (const el of document.querySelectorAll("[data-i18n-placeholder]"))
    el.placeholder = t(el.dataset.i18nPlaceholder);
}

function host(url) {
  try {
    const u = new URL(url);
    return u.protocol === "http:" || u.protocol === "https:" ? u.hostname.replace(/^www\./, "") : "";
  } catch (e) {
    return "";
  }
}

function show(panel) {
  $("message").hidden = panel !== "message";
  $("vault").hidden = panel !== "vault";
}

// Un message, et éventuellement un bouton
function message(text, action, onClick) {
  show("message");
  $("messageText").textContent = text;
  const button = $("messageAction");
  button.hidden = !action;
  if (action) {
    button.textContent = action;
    button.disabled = false;
    button.onclick = onClick;
  }
}

function explain(error) {
  if (error === "no-host") message(t("noHost"));
  else if (error === "not-running")
    message(t("notRunning"), t("launch"), async () => {
      $("messageAction").disabled = true;
      await ask({ t: "launch" });
      setTimeout(refresh, 3000);
    });
  else if (error === "unpaired")
    message(t("unpaired"), t("pair"), async () => {
      message(t("pairing"));
      const answer = await ask({ t: "pair" });
      if (answer.error) message(t(answer.error === "refused" ? "pairRefused" : "pairFailed"), t("retry"), refresh);
      else refresh();
    });
  else if (error === "locked")
    message(t("locked"), t("unlock"), async () => {
      await ask({ t: "unlock" });
      message(t("unlocking"));
      watchUnlock();
    });
  else message(t("failed", error || "?"), t("retry"), refresh);
}

// Déverrouillé dans P2P Chat : le popup se met à jour de lui-même
function watchUnlock() {
  clearInterval(watching);
  watching = setInterval(async () => {
    const status = await ask({ t: "status" });
    if (status.unlocked) {
      clearInterval(watching);
      refresh();
    }
  }, 1500);
}

function list(entries, anywhere) {
  const ul = $("entries");
  ul.textContent = "";
  for (const e of entries) {
    const li = document.createElement("li");
    li.tabIndex = 0;
    const text = document.createElement("div");
    text.className = "text";
    const title = document.createElement("div");
    title.className = "title";
    title.textContent = e.title;
    const detail = document.createElement("div");
    detail.className = "detail";
    detail.textContent = [e.login, e.vaultName].filter(Boolean).join(" · ");
    text.append(title, detail);
    const copy = document.createElement("button");
    copy.className = "quiet";
    copy.textContent = t("copyLogin");
    copy.title = t("copyLoginTitle");
    copy.hidden = !e.login;
    copy.onclick = async (event) => {
      event.stopPropagation();
      await navigator.clipboard.writeText(e.login);
      $("status").textContent = t("copied");
    };
    li.append(text, copy);
    const go = async () => {
      $("status").textContent = t("filling");
      const answer = await chrome.runtime.sendMessage({
        fill: { tabId: tab.id, vault: e.vault, entry: e.entry, url: tab.url, anywhere },
      });
      if (answer.ok) window.close();
      else if (answer.error === "no-field") $("status").textContent = t("noField");
      else explain(answer.error);
    };
    li.onclick = go;
    li.onkeydown = (event) => event.key === "Enter" && go();
    ul.append(li);
  }
  $("empty").hidden = entries.length > 0;
}

async function showSite() {
  const found = await ask({ t: "find", url: tab.url });
  if (found.error) return explain(found.error);
  show("vault");
  list(found.entries || [], false);
  $("listLabel").textContent = host(tab.url) ? t("loginsFor", host(tab.url)) : "";
  $("listLabel").hidden = !host(tab.url);
  $("empty").textContent = host(tab.url) ? t("noEntry") : t("notAWebsite");
  $("add").hidden = !host(tab.url);
  $("addTitle").value = host(tab.url);
  $("search").focus();
}

async function refresh() {
  clearInterval(watching);
  message(t("connecting"));
  const status = await ask({ t: "status" });
  if (status.error) return explain(status.error);
  if (!status.paired) return explain("unpaired");
  if (!status.unlocked) return explain("locked");
  showSite();
}

let searchTimer = null;
$("search").addEventListener("input", () => {
  clearTimeout(searchTimer);
  searchTimer = setTimeout(async () => {
    const q = $("search").value.trim();
    if (!q) return showSite();
    const found = await ask({ t: "search", q });
    if (found.error) return explain(found.error);
    list(found.entries || [], true); // choisie par l'utilisateur : remplie même pour un autre site
    $("listLabel").textContent = t("searchResults");
    $("listLabel").hidden = false;
    $("empty").textContent = t("noMatch");
  }, 200);
});

$("generate").addEventListener("click", async () => {
  const answer = await ask({ t: "generate" });
  if (answer.password) {
    $("addPassword").value = answer.password;
    $("addPassword").type = "text";
  }
});

$("addForm").addEventListener("submit", async (event) => {
  event.preventDefault();
  const answer = await ask({
    t: "save",
    url: tab.url ? new URL(tab.url).origin : "",
    title: $("addTitle").value,
    login: $("addLogin").value,
    password: $("addPassword").value,
  });
  if (answer.error) {
    $("status").textContent = answer.error === "refused" ? t("saveRefused") : t("failed", answer.error);
    return;
  }
  $("add").open = false;
  $("addLogin").value = $("addPassword").value = "";
  $("addPassword").type = "password";
  $("status").textContent = t("saved");
  showSite();
});

translate();
chrome.tabs.query({ active: true, currentWindow: true }).then(([active]) => {
  tab = active;
  refresh();
});
