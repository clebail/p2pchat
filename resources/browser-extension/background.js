// P2P Chat – mots de passe : le lien avec P2P Chat (messagerie native, org.p2pchat.passwords) et le remplissage des
// pages. Le popup (popup.js) passe par ici : {request: {...}} -> réponse de P2P Chat ; {fill: {...}} -> page remplie.

const HOST = "org.p2pchat.passwords";
let port = null;
let nextId = 1;
const pending = new Map(); // id -> resolve

function connect() {
  if (port) return port;
  port = chrome.runtime.connectNative(HOST);
  port.onMessage.addListener((message) => {
    const resolve = pending.get(message.id);
    if (resolve) {
      pending.delete(message.id);
      resolve(message);
    }
  });
  port.onDisconnect.addListener(() => {
    // Intermédiaire absent (pas déclaré : P2P Chat ne l'a pas encore installé) ou arrêté
    const error = chrome.runtime.lastError ? "no-host" : "disconnected";
    port = null;
    for (const resolve of pending.values()) resolve({ error });
    pending.clear();
  });
  return port;
}

// Une requête à P2P Chat, avec le jeton reçu à l'association
async function request(message) {
  const { token } = await chrome.storage.local.get("token");
  return new Promise((resolve) => {
    const id = nextId++;
    pending.set(id, resolve);
    try {
      connect().postMessage({ ...message, id, token: token || "" });
    } catch (e) {
      pending.delete(id);
      resolve({ error: "no-host" });
      return;
    }
    // Association : le temps que l'utilisateur réponde dans P2P Chat
    const delay = message.t === "pair" ? 120000 : 10000;
    setTimeout(() => {
      if (pending.delete(id)) resolve({ error: "timeout" });
    }, delay);
  });
}

async function pair() {
  const answer = await request({ t: "pair" });
  if (answer.token) await chrome.storage.local.set({ token: answer.token });
  return answer;
}

// Injectée dans la page (monde isolé de l'extension) : le champ du mot de passe visible, et l'identifiant juste avant
// lui ; sans mot de passe (connexion en deux temps), le champ d'identifiant seul.
function fillPage(login, password) {
  const visible = (el) => {
    const r = el.getBoundingClientRect();
    const s = getComputedStyle(el);
    return r.width > 0 && r.height > 0 && s.visibility !== "hidden" && s.display !== "none";
  };
  const usable = (el) => !el.disabled && !el.readOnly && visible(el);
  const isLogin = (el) =>
    ["text", "email", "tel", ""].includes((el.getAttribute("type") || "").toLowerCase()) ||
    (el.autocomplete || "").includes("username");
  const set = (el, value) => {
    el.focus();
    // Le setter natif : les pages React et consorts voient la valeur changer
    Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(el, value);
    el.dispatchEvent(new Event("input", { bubbles: true }));
    el.dispatchEvent(new Event("change", { bubbles: true }));
  };
  const inputs = [...document.querySelectorAll("input")].filter(usable);
  const pwd = inputs.find((el) => el.type === "password");
  let user = inputs.find((el) => (el.autocomplete || "").includes("username"));
  if (!user && pwd) {
    const scope = pwd.form ? inputs.filter((el) => el.form === pwd.form) : inputs;
    const before = scope.slice(0, scope.indexOf(pwd)).filter(isLogin);
    user = before[before.length - 1];
  }
  if (!user && !pwd) user = inputs.find((el) => el.type === "email") || inputs.find(isLogin);
  if (user && login) set(user, login);
  if (pwd && password) set(pwd, password);
  if (pwd) pwd.focus();
  return { login: !!user, password: !!pwd };
}

async function fill(tabId, vault, entry, url, anywhere) {
  const answer = await request({ t: "fill", vault, entry, url, anywhere: !!anywhere });
  if (answer.error) return answer;
  const [result] = await chrome.scripting.executeScript({
    target: { tabId },
    func: fillPage,
    args: [answer.login || "", answer.password || ""],
  });
  return result && result.result && (result.result.login || result.result.password)
    ? { ok: true }
    : { error: "no-field" };
}

chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
  if (sender.id !== chrome.runtime.id) return false;
  let work;
  if (message.request) work = message.request.t === "pair" ? pair() : request(message.request);
  else if (message.fill) {
    const f = message.fill;
    work = fill(f.tabId, f.vault, f.entry, f.url, f.anywhere);
  } else if (message.forget) work = chrome.storage.local.remove("token").then(() => ({ ok: true }));
  if (!work) return false;
  work.then(sendResponse, (e) => sendResponse({ error: String(e) }));
  return true; // réponse asynchrone
});

// Raccourci (Ctrl+Maj+L) : une seule entrée pour ce site, la page est remplie ; sinon le nombre sur l'icône
chrome.commands.onCommand.addListener(async (command, tab) => {
  if (command !== "fill" || !tab || !tab.url) return;
  const found = await request({ t: "find", url: tab.url });
  const entries = found.entries || [];
  if (entries.length === 1) {
    await fill(tab.id, entries[0].vault, entries[0].entry, tab.url, false);
    chrome.action.setBadgeText({ tabId: tab.id, text: "" });
  } else {
    chrome.action.setBadgeText({ tabId: tab.id, text: found.error ? "!" : String(entries.length) });
  }
});
