"use strict";
// Orchard library. Talks to orchardd on 127.0.0.1:17421. Never shows virtualization vocabulary to the user.
const API = location.origin.startsWith("http") ? location.origin : "http://127.0.0.1:17421";
const $ = (id) => document.getElementById(id);
const reduceMotion = matchMedia("(prefers-reduced-motion: reduce)").matches;
const SYSTEM_APPS = [
  { id: "com.apple.finder", name: "Finder", path: "/System/Library/CoreServices/Finder.app" },
  { id: "com.apple.systempreferences", name: "System Settings", path: "/System/Applications/System Settings.app" },
  { id: "com.apple.Console", name: "Console", path: "/System/Applications/Utilities/Console.app" },
  { id: "com.apple.DiskUtility", name: "Disk Utility", path: "/System/Applications/Utilities/Disk Utility.app" },
  { id: "com.apple.MobileSMS", name: "Messages", path: "/System/Applications/Messages.app" },
  { id: "com.apple.FaceTime", name: "FaceTime", path: "/System/Applications/FaceTime.app" },
  { id: "com.apple.Terminal", name: "Terminal", path: "/System/Applications/Utilities/Terminal.app" },
  { id: "com.apple.ActivityMonitor", name: "Activity Monitor", path: "/System/Applications/Utilities/Activity Monitor.app" },
  { id: "com.apple.calculator", name: "Calculator", path: "/System/Applications/Calculator.app" },
  { id: "com.apple.iCal", name: "Calendar", path: "/System/Applications/Calendar.app" },
  { id: "com.apple.Notes", name: "Notes", path: "/System/Applications/Notes.app" },
  { id: "com.apple.reminders", name: "Reminders", path: "/System/Applications/Reminders.app" },
  { id: "com.apple.Preview", name: "Preview", path: "/System/Applications/Preview.app" },
  { id: "com.apple.Photos", name: "Photos", path: "/System/Applications/Photos.app" },
  { id: "com.apple.Music", name: "Music", path: "/System/Applications/Music.app" },
  { id: "com.apple.mail", name: "Mail", path: "/System/Applications/Mail.app" },
  { id: "com.apple.Maps", name: "Maps", path: "/System/Applications/Maps.app" },
  { id: "com.apple.weather", name: "Weather", path: "/System/Applications/Weather.app" },
  { id: "com.apple.clock", name: "Clock", path: "/System/Applications/Clock.app" },
  { id: "com.apple.AddressBook", name: "Contacts", path: "/System/Applications/Contacts.app" },
  { id: "com.apple.QuickTimePlayerX", name: "QuickTime Player", path: "/System/Applications/QuickTime Player.app" },
  { id: "com.apple.shortcuts", name: "Shortcuts", path: "/System/Applications/Shortcuts.app" },
  { id: "com.apple.freeform", name: "Freeform", path: "/System/Applications/Freeform.app" },
  { id: "com.apple.Stickies", name: "Stickies", path: "/System/Applications/Stickies.app" },
  { id: "com.apple.FontBook", name: "Font Book", path: "/System/Applications/Font Book.app" },
  { id: "com.apple.ScriptEditor2", name: "Script Editor", path: "/System/Applications/Utilities/Script Editor.app" },
  { id: "com.apple.SystemProfiler", name: "System Information", path: "/System/Applications/Utilities/System Information.app" },
  { id: "com.apple.screenshot.launcher", name: "Screenshot", path: "/System/Applications/Utilities/Screenshot.app" },
  { id: "com.apple.Automator", name: "Automator", path: "/System/Applications/Automator.app" },
  { id: "com.apple.podcasts", name: "Podcasts", path: "/System/Applications/Podcasts.app" },
  { id: "com.apple.TV", name: "TV", path: "/System/Applications/TV.app" },
  { id: "com.apple.iBooksX", name: "Books", path: "/System/Applications/Books.app" },
  { id: "com.apple.Passwords", name: "Passwords", path: "/System/Applications/Passwords.app" },
  { id: "com.apple.PhotoBooth", name: "Photo Booth", path: "/System/Applications/Photo Booth.app" },
  { id: "com.apple.VoiceMemos", name: "Voice Memos", path: "/System/Applications/VoiceMemos.app" },
  { id: "com.apple.stocks", name: "Stocks", path: "/System/Applications/Stocks.app" },
  { id: "com.apple.Chess", name: "Chess", path: "/System/Applications/Chess.app" },
  { id: "com.apple.Dictionary", name: "Dictionary", path: "/System/Applications/Dictionary.app" },
];
const SYSTEM_APP_IDS = new Set(SYSTEM_APPS.map((app) => app.id));

const state = {
  apps: [], runtime: "unknown", setup: null, busy: new Set(), running: new Set(),
  menuFor: null, install: null, lastJobSeen: 0, justInstalled: new Set(), glow: new Map(),
};

async function api(path, opts = {}) {
  const r = await fetch(API + path, opts);
  const text = await r.text();
  let body; try { body = JSON.parse(text); } catch { body = { raw: text }; }
  if (!r.ok && body && body.ok === undefined) body.ok = false;
  return body;
}

// ---------- status pill ----------
const RUNTIME_COPY = {
  ready:             { tone: "ready", text: "Ready" },
  waiting_for_guest: { tone: "busy",  text: "Waking up…" },
  setup_attention:  { tone: "bad",   text: "macOS setup needs attention · save a diagnostic report in Settings" },
  booting:           { tone: "busy",  text: "Waking up…" },
  starting:          { tone: "busy",  text: "Waking up…" },
  stopping:          { tone: "busy",  text: "Going to sleep…" },
  paused:            { tone: "idle",  text: "Resting · apps open in a few seconds" },
  stopped:           { tone: "idle",  text: "Asleep · opening an app wakes it" },
  crashed:           { tone: "bad",   text: "The runtime stopped unexpectedly.", action: ["Restart", restartRuntime] },
  not_installed:     { tone: "bad",   text: "The macOS runtime isn't installed yet.", action: ["Set up now", () => (location.href = "/setup")] },
};

function renderStatus() {
  let s = RUNTIME_COPY[state.runtime] || { tone: "idle", text: "Checking the runtime…" };
  if (state.setup && state.setup.running) s = { tone: "busy", text: state.setup.state === "downloading" ? "Downloading macOS…" : `Installing the runtime · ${Math.round(state.setup.percent || 0)}%` };
  if (state.runtime === "ready" && state.running.size) s = { tone: "ready", text: `Ready · ${state.running.size} open` };
  const pill = $("status");
  pill.dataset.tone = s.tone;
  if ($("status-text").textContent !== s.text) $("status-text").textContent = s.text;
  const a = $("status-action");
  if (s.action) { a.hidden = false; a.textContent = s.action[0]; a.onclick = s.action[1]; } else a.hidden = true;

  $("rt-state").textContent = s.text;
  const awake = ["ready", "waiting_for_guest", "setup_attention", "booting", "starting"].includes(state.runtime);
  $("rt-toggle").textContent = awake ? "Sleep" : "Wake";
}

// ---------- icons: each tile glows in its icon's own colour ----------
function sampleGlow(img, id) {
  if (state.glow.has(id)) return state.glow.get(id);
  try {
    const c = document.createElement("canvas"); c.width = c.height = 24;
    const g = c.getContext("2d", { willReadFrequently: true });
    g.drawImage(img, 0, 0, 24, 24);
    const d = g.getImageData(0, 0, 24, 24).data;
    let r = 0, gg = 0, b = 0, n = 0;
    for (let i = 0; i < d.length; i += 4) {
      const a = d[i + 3], mx = Math.max(d[i], d[i + 1], d[i + 2]), mn = Math.min(d[i], d[i + 1], d[i + 2]);
      if (a < 200 || mx - mn < 30) continue;          // skip transparent and grey pixels
      r += d[i]; gg += d[i + 1]; b += d[i + 2]; n++;
    }
    const v = n ? `${(r / n) | 0}, ${(gg / n) | 0}, ${(b / n) | 0}` : "80, 120, 255";
    state.glow.set(id, v);
    return v;
  } catch { return "80, 120, 255"; }
}

function attachTilt(tile) {
  if (reduceMotion) return;
  const icon = tile.querySelector(".tile-icon");
  tile.addEventListener("pointermove", (e) => {
    const r = tile.getBoundingClientRect();
    const x = (e.clientX - r.left) / r.width - 0.5, y = (e.clientY - r.top) / r.height - 0.5;
    tile.style.setProperty("--ry", `${(x * 16).toFixed(1)}deg`);
    tile.style.setProperty("--rx", `${(-y * 16).toFixed(1)}deg`);
  });
  tile.addEventListener("pointerleave", () => { tile.style.setProperty("--rx", "0deg"); tile.style.setProperty("--ry", "0deg"); });
  icon.addEventListener("transitionend", () => {});
}

// ---------- shelf ----------
function initials(name) { return (name || "?").trim().charAt(0).toUpperCase(); }

function makeTile(app, i, firstPaint) {
  const node = $("tile-tpl").content.firstElementChild.cloneNode(true);
  node.dataset.id = app.id;
  if (firstPaint) node.style.setProperty("--i", i); else node.style.animation = "none";
  node.querySelector(".tile-name").textContent = app.name;
  node.title = `${app.name} ${app.version || ""}`.trim();
  const img = node.querySelector("img");
  img.crossOrigin = "anonymous";
  img.src = `${API}/api/apps/icon?id=${encodeURIComponent(app.id)}`;
  img.onload = () => {
    img.hidden = false;
    node.querySelector(".fallback-icon")?.remove();
    delete node.dataset.iconRetry;
    node.style.setProperty("--glow", sampleGlow(img, app.id));
  };
  img.onerror = () => {
    if (node.querySelector(".fallback-icon")) return;
    const f = document.createElement("span");
    f.className = "fallback-icon"; f.textContent = initials(app.name);
    img.hidden = true; img.after(f);
    node.dataset.iconRetry = String(Date.now() + 30000);
  };
  if (state.glow.has(app.id)) node.style.setProperty("--glow", state.glow.get(app.id));
  if (state.justInstalled.has(app.id)) { node.classList.add("pop"); state.justInstalled.delete(app.id); }
  node.addEventListener("click", () => app.builtin ? addBuiltin(app) : openApp(app));
  node.addEventListener("contextmenu", (e) => { e.preventDefault(); if (!app.builtin) showMenu(e.clientX, e.clientY, app); });
  attachTilt(node);
  return node;
}

function syncTileState(node, app) {
  if (node.dataset.iconRetry && Date.now() >= Number(node.dataset.iconRetry)) {
    node.dataset.iconRetry = String(Date.now() + 30000);
    node.querySelector("img").src = `${API}/api/apps/icon?id=${encodeURIComponent(app.id)}&t=${Date.now()}`;
  }
  const busy = state.busy.has(app.id);
  const running = state.running.has(app.name);
  node.toggleAttribute("data-busy", busy);
  node.toggleAttribute("data-running", running && !busy);
  const note = busy ? "Opening…" : running ? "Open" : unsupportedNote(app);
  const el = node.querySelector(".tile-note");
  if (el.textContent !== note) el.textContent = note;
  // Can't run in Orchard's Intel macOS (#62): dimmed, with the reason on hover.
  node.toggleAttribute("data-unsupported", !!app.unsupported);
  if (app.unsupported && node.title !== app.unsupported_message) node.title = app.unsupported_message || "";
}

function unsupportedNote(app) {
  if (app.unsupported === "arm64") return "Needs Apple silicon";
  if (app.unsupported === "needs-macos") return `Needs macOS ${app.min_macos}`;
  return "";
}

function installTile(job) {
  let node = document.querySelector(".tile.installing");
  if (!node) {
    node = document.createElement("div");
    node.className = "tile installing";
    node.innerHTML = `<span class="tile-icon"><span class="ring-box"><span class="ring"></span></span></span>
                      <span class="tile-name"></span><span class="tile-note"></span>`;
    $("shelf").appendChild(node);
  }
  node.style.setProperty("--p", job.percent || 0);
  node.querySelector(".tile-name").textContent = (job.file || "App").replace(/\.(dmg|pkg|mpkg|zip|tgz|tar|gz|app)$/i, "");
  node.querySelector(".tile-note").textContent = job.stage || "Installing…";
}

function renderApps() {
  const shelf = $("shelf");
  const installing = state.install && state.install.running;
  // The shelf also contains the built-in app suggestions and Add app on a fresh install.
  $("empty").hidden = true;
  shelf.hidden = false;
  $("count").hidden = state.apps.length === 0;
  $("count").textContent = state.apps.length;

  // Keyed update: tiles stay put (no re-entrance animation) when only their state changes.
  const firstPaint = !shelf.dataset.painted; shelf.dataset.painted = "1";
  const libraryApps = state.apps.filter((app) => !SYSTEM_APP_IDS.has(app.id));
  const keep = new Set(libraryApps.map((a) => a.id));
  shelf.querySelectorAll(".tile[data-id]").forEach((n) => { if (!keep.has(n.dataset.id)) n.remove(); });
  libraryApps.forEach((app, i) => {
    let node = shelf.querySelector(`.tile[data-id="${CSS.escape(app.id)}"]`);
    if (!node) {
      node = makeTile(app, i, firstPaint);
      const inst = shelf.querySelector(".tile.installing");
      shelf.insertBefore(node, inst);
    }
    syncTileState(node, app);
  });
  renderSystemApps(shelf);
  if (installing) installTile(state.install);
  else shelf.querySelector(".tile.installing")?.remove();

  // Apps that come with macOS, offered until they're in the library.
  const tail = [];
  for (const b of BUILTIN_APPS) {
    let s = shelf.querySelector(`.suggest-tile[data-builtin="${b.id}"]`);
    const show = !state.apps.some((a) => a.id === b.id) && !(installing && state.install.file === b.path.split("/").pop());
    if (!show) { s?.remove(); continue; }
    if (!s) {
      s = document.createElement("button");
      s.className = "tile suggest-tile";
      s.dataset.builtin = b.id;
      s.innerHTML = `<span class="tile-icon">${b.icon}</span><span class="tile-name"></span><span class="tile-note">Built into macOS · Add</span>`;
      s.querySelector(".tile-name").textContent = b.name;
      s.title = `Add ${b.name} to your apps`;
      s.onclick = () => addBuiltin(b);
    }
    tail.push(s);
  }

  // A dashed "Add app" tile always closes the shelf.
  let add = shelf.querySelector(".add-tile");
  if (!add) {
    add = document.createElement("button");
    add.className = "tile add-tile";
    add.style.setProperty("--i", state.apps.length);
    add.innerHTML = `<span class="tile-icon"><span class="add-box"><svg viewBox="0 0 24 24"><path d="M12 5v14M5 12h14"/></svg></span></span>
                     <span class="tile-name">Add app</span><span class="tile-note">.dmg, .pkg or .zip</span>`;
    add.onclick = addApp;
  }
  tail.push(add);
  // Move these to the end only when they aren't there already: moving a tile re-inserts it,
  // which replays its entrance animation (Add app blinked out and in on every refresh).
  let ref = null;
  for (let i = tail.length - 1; i >= 0; i--) {
    if (tail[i].parentNode !== shelf || tail[i].nextElementSibling !== ref) shelf.insertBefore(tail[i], ref);
    ref = tail[i];
  }
  applySearch();
}

// Toolbar search: hides tiles whose name doesn't match. Re-applied after every render, since the
// shelf is rebuilt on each poll.
function applySearch() {
  const q = $("search").value.trim().toLowerCase();
  let shown = 0;
  $("shelf").querySelectorAll(".tile").forEach((t) => {
    const name = (t.querySelector(".tile-name")?.textContent || "").toLowerCase();
    const match = !q || (!t.classList.contains("add-tile") && name.includes(q));
    t.classList.toggle("filtered-out", !match);
    if (match) shown++;
  });
  $("no-results").hidden = !q || shown > 0;
}
$("search").addEventListener("input", applySearch);
$("search").addEventListener("keydown", (e) => { if (e.key === "Escape") { $("search").value = ""; applySearch(); } });
$("nav-system").onclick = () => $("system-apps").showModal();
$("nav-apps").onclick = () => { $("search").value = ""; applySearch(); $("shelf").scrollTo({ top: 0 }); };

// Sidebar shortcuts: Xcode (under Applications) and the iOS Simulator (under Mac Desktop).
const XCODE_ID = "com.apple.dt.Xcode", SIMULATOR_ID = "com.apple.iphonesimulator";
const libraryApp = (id) => state.apps.find((a) => a.id === id);
$("nav-xcode").onclick = () => {
  const xcode = libraryApp(XCODE_ID);
  if (xcode) { openApp(xcode); return; }
  if (confirm("Xcode isn't in Orchard yet.\n\nDownload Xcode from developer.apple.com/download/applications (it's a .xip file; " +
              "a free Apple Account is enough), then choose it in the next window. Unpacking it inside macOS takes a while.\n\n" +
              "Choose the Xcode .xip now?")) addApp();
};
$("nav-simulator").onclick = () => {
  const sim = libraryApp(SIMULATOR_ID);
  if (sim) { openApp(sim); return; }
  const xcode = libraryApp(XCODE_ID);
  if (!xcode) { toast("The iOS Simulator comes with Xcode. Add Xcode first: Xcode, under Applications."); return; }
  // It lives inside Xcode: added to the library from there, then opened.
  const base = /^\/Applications\/[^/]+\.app$/.test(xcode.bundle_path || "") ? xcode.bundle_path : "/Applications/Xcode.app";
  addBuiltin({ id: SIMULATOR_ID, name: "iOS Simulator", path: `${base}/Contents/Developer/Applications/Simulator.app` });
};

function renderSystemApps(shelf) {
  let folder = shelf.querySelector(".system-folder");
  if (!folder) {
    folder = document.createElement("button");
    folder.className = "tile system-folder";
    folder.setAttribute("aria-haspopup", "dialog");
    folder.innerHTML = `<span class="tile-icon"><span class="folder-preview"></span></span><span class="tile-name">System Apps</span><span class="tile-note">${SYSTEM_APPS.length} apps</span>`;
    for (const app of SYSTEM_APPS.slice(0, 4)) {
      const mini = document.createElement("span");
      mini.className = "folder-mini";
      const img = document.createElement("img"), fallback = document.createElement("span");
      img.alt = ""; fallback.textContent = initials(app.name);
      img.onload = () => { img.hidden = false; fallback.hidden = true; };
      img.onerror = () => { img.hidden = true; fallback.hidden = false; };
      img.src = `${API}/api/apps/icon?id=${encodeURIComponent(app.id)}`;
      mini.dataset.id = app.id; mini.append(img, fallback);
      folder.querySelector(".folder-preview").appendChild(mini);
    }
    folder.onclick = () => $("system-apps").showModal();
    attachTilt(folder);
    shelf.appendChild(folder);
  }
  for (const app of SYSTEM_APPS) {
    const registered = state.apps.find((entry) => entry.id === app.id);
    const visible = registered || { ...app, builtin: true };
    let tile = $("system-apps-grid").querySelector(`.tile[data-id="${app.id}"]`);
    // Replace the initial shortcut once its real icon and launch entry arrive.
    if (tile && tile.dataset.registered !== String(!!registered)) { tile.remove(); tile = null; }
    if (!tile) {
      tile = makeTile(visible, 0, false);
      tile.dataset.registered = String(!!registered);
      $("system-apps-grid").appendChild(tile);
    }
    syncTileState(tile, visible);
    const mini = folder.querySelector(`.folder-mini[data-id="${app.id}"]`);
    if (registered && mini && !mini.dataset.registered) {   // only the first four have a preview
      mini.dataset.registered = "1";
      mini.querySelector("img").src = `${API}/api/apps/icon?id=${encodeURIComponent(app.id)}&ready=1`;
    }
  }
}

// Known not to run (#62): say why, and let the user try anyway (detection can be wrong).
function confirmOpenAnyway(app, message) {
  return confirm(`${message || `${app.name} can't run in Orchard's macOS.`}\n\nTry to open it anyway? It will most likely not open.`);
}

async function openApp(app, force = false) {
  if (state.busy.has(app.id)) return;
  // Asked at once rather than bouncing until the window check.
  if (app.unsupported && !force) { if (confirmOpenAnyway(app, app.unsupported_message)) openApp(app, true); return; }
  state.busy.add(app.id); renderApps();
  try {
    const r = await api(`/api/apps/launch${force ? "?force=1" : ""}`, { method: "POST", body: app.id });
    if (r.ok === false && r.unsupported) {
      state.busy.delete(app.id); renderApps(); refreshApps();
      if (confirmOpenAnyway(app, r.error)) openApp(app, true);
      return;
    }
    if (r.ok === false) toast(r.error || `${app.name} couldn't open.`, "bad");
    else if (r.hint) toast(r.hint);
    else if (r.runtime_state && !["ready", "running", "paused"].includes(r.runtime_state))
      toast(`Starting macOS. ${app.name} opens as soon as it's ready.`);
    appleAccountTip(app);
  } catch { toast("Orchard's background service isn't responding. Close and reopen Orchard.", "bad"); }
  // Keep bouncing until its window shows up (or give up after a while). While macOS is visibly
  // starting the clock doesn't run: the app opens once it's up (up to 5 minutes). A macOS that
  // doesn't start falls through to the usual check and message after the first 15 s.
  let t0 = Date.now();
  const started = Date.now();
  const STARTING = ["starting", "booting", "waiting_for_guest", "paused"];
  let checked = false;
  const wait = setInterval(async () => {
    if (state.running.has(app.name)) { clearInterval(wait); state.busy.delete(app.id); renderApps(); return; }
    const since = Date.now() - started;
    if (since < 300000 && (STARTING.includes(state.runtime) || (state.runtime !== "ready" && since < 15000))) { t0 = Date.now(); return; }
    // No window after a while: ask macOS why instead of bouncing in silence (#155).
    if (!checked && Date.now() - t0 > 20000) {
      checked = true;
      try {
        const c = await api("/api/apps/check", { method: "POST", body: app.id });
        if (state.running.has(app.name)) return;
        if (c.ok && c.reason && c.reason !== "running") {
          clearInterval(wait); state.busy.delete(app.id); renderApps();
          toast(c.message || `${app.name} didn't open.`, "bad");
          return;
        }
        if (c.ok && c.message) toast(c.message);
      } catch {}
    }
    if (Date.now() - t0 > 45000) { clearInterval(wait); state.busy.delete(app.id); renderApps(); }
  }, 400);
}

// Apple limits new Apple Accounts per Mac, and a virtual Mac hits that limit quickly; iMessage
// and FaceTime check for real Apple hardware and usually won't activate here. Said once per app.
const APPLE_ACCOUNT_APPS = new Set(["com.apple.AppStore", "com.apple.MobileSMS", "com.apple.FaceTime", "com.apple.systempreferences"]);
function appleAccountTip(app) {
  if (!APPLE_ACCOUNT_APPS.has(app.id)) return;
  const key = `orchard-apple-tip-${app.id}`;
  try { if (localStorage.getItem(key)) return; localStorage.setItem(key, "1"); } catch {}
  const msg = app.id === "com.apple.MobileSMS" || app.id === "com.apple.FaceTime"
    ? `${app.name} needs a real Mac to activate, so it usually won't work in Orchard. On Windows, Phone Link can send iMessages from an iPhone.`
    : "Tip: create your Apple Account at account.apple.com or on an iPhone, then sign in here. Apple often refuses to create new accounts on a virtual Mac.";
  setTimeout(() => toast(msg), 1500);
}

// ---------- installing ----------
async function addApp() {
  const pick = await api("/api/dialog/pick-app", { method: "POST" });
  if (!pick.ok) return;
  installFile(pick.path);
}

const BUILTIN_APPS = [
  {
    id: "com.apple.Safari", name: "Safari", path: "/Applications/Safari.app",
    icon: `<svg class="builtin-icon" viewBox="0 0 64 64" aria-hidden="true">
      <defs><linearGradient id="sf-g" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#1ec8ff"/><stop offset="1" stop-color="#1a6dff"/></linearGradient></defs>
      <rect x="4" y="4" width="56" height="56" rx="14" fill="#fff"/>
      <circle cx="32" cy="32" r="22" fill="url(#sf-g)"/>
      <path d="M44 20 L35 35 L29 29 Z" fill="#ff3b30"/><path d="M20 44 L29 29 L35 35 Z" fill="#fff"/>
    </svg>`,
  },
  {
    // Sign in with an Apple ID there; apps downloaded from it join this library by themselves.
    id: "com.apple.AppStore", name: "App Store", path: "/System/Applications/App Store.app",
    icon: `<svg class="builtin-icon" viewBox="0 0 64 64" aria-hidden="true">
      <defs><linearGradient id="as-g" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#1dc0fb"/><stop offset="1" stop-color="#1a74f0"/></linearGradient></defs>
      <rect x="4" y="4" width="56" height="56" rx="14" fill="url(#as-g)"/>
      <g stroke="#fff" stroke-width="4.5" stroke-linecap="round" fill="none">
        <path d="M27 17 L42 43"/><path d="M37 17 L22 43"/><path d="M17 38 H47"/>
      </g>
    </svg>`,
  },
];

async function addBuiltin(b) {
  if (state.install && state.install.running) { toast("Another app is being added. One moment."); return; }
  let r;
  try { r = await api("/api/apps/add-builtin", { method: "POST", body: b.path }); }
  catch { toast("Orchard's background service isn't responding. Close and reopen Orchard.", "bad"); return; }
  if (!r.ok) { toast(r.error || `Couldn't add ${b.name}.`, "bad"); return; }
  state.install = { running: true, job: r.job, percent: 5, stage: "Getting ready", file: b.path.split("/").pop() };
  renderApps();
  pollInstall();
}

async function installFile(path) {
  const name = path.split(/[\\/]/).pop();
  // Read the app first where Windows can (an .app folder): one built only for Apple silicon, or
  // for a newer macOS, would install and never open (#62). Disk images are checked in macOS.
  try {
    const p = await api("/api/apps/preflight", { method: "POST", body: path });
    if (p.ok && p.verdict && !confirm(`${p.message}\n\nAdd it anyway? It will be listed in your apps but won't open.`)) return;
  } catch {}
  let r;
  try { r = await api("/api/apps/install", { method: "POST", body: path }); }
  catch { toast("Orchard's background service isn't responding. Close and reopen Orchard.", "bad"); return; }
  if (!r.ok) { toast(r.error || `Couldn't install ${name}.`, "bad"); return; }
  state.install = { running: true, job: r.job, percent: 2, stage: "Getting ready", file: name };
  renderApps();
  pollInstall();
}

// Installs can also start from File Explorer, so the library always watches for them.
let installTimer;
async function pollInstall() {
  clearTimeout(installTimer);
  let s;
  try { s = await api("/api/apps/install/status"); } catch { s = null; }
  if (s && s.job) {
    const wasRunning = state.install && state.install.running;
    if (s.running) { state.install = s; renderApps(); }
    else if (s.done && s.job !== state.lastJobSeen && (wasRunning || state.lastJobSeen)) {
      state.install = null;
      if (s.ok) {
        s.apps.forEach((a) => { state.justInstalled.add(a.id); });
        const names = s.apps.map((a) => a.name).join(", ");
        if (s.warning) {
          // Installed, but macOS reported it can't run there (#62). The library marks arm64-only
          // apps and ones needing a newer major macOS; a newer 26.x is only caught here.
          toast(s.warning, "bad");
        } else if (s.opens === false) {
          // Picked up by itself (an App Store download): it's in the library and Start menu now.
          toast(`${names} was added to your apps.`, "ok");
        } else {
          toast(`${names} is installed and opening.`, "ok");
          s.apps.forEach((a) => state.busy.add(a.id));
          setTimeout(() => s.apps.forEach((a) => { state.busy.delete(a.id); renderApps(); }), 8000);
        }
      } else toast(s.error || "Couldn't install the app.", "bad");
      await refreshApps();
    }
    if (s.done) state.lastJobSeen = s.job;
  } else if (s && !state.lastJobSeen) state.lastJobSeen = -1;
  installTimer = setTimeout(pollInstall, state.install && state.install.running ? 500 : 2000);
}

// Drop a Mac app anywhere on the window to install it. The page can't see file paths, so it
// hands the files to Orchard's window, which posts the real path back.
window.chrome?.webview?.addEventListener("message", (e) => {
  if (e.data?.installPath) installFile(e.data.installPath);
  if (e.data?.type !== "runtimePassword") return;
  const message = $("password-message");
  if (e.data.action === "capabilities") {
    $("macos-account-settings").hidden = !e.data.ok;
  } else if (e.data.action === "get") {
    if (!$("settings").classList.contains("open")) return;
    if (e.data.ok) {
      $("runtime-password").value = e.data.password;
      $("runtime-password").type = "text";
      $("show-runtime-password").textContent = "Hide";
      message.textContent = "";
    } else message.textContent = e.data.message || "Password is unavailable.";
  } else if (e.data.action === "set") {
    $("save-runtime-password").disabled = false;
    message.textContent = e.data.ok ? "Password updated." : (e.data.message || "Password could not be changed.");
    if (e.data.ok) {
      $("new-runtime-password").value = ""; $("confirm-runtime-password").value = "";
      $("password-change-form").hidden = true;
      $("runtime-password").value = ""; $("runtime-password").type = "password";
      $("show-runtime-password").textContent = "Show";
    }
  }
});
window.chrome?.webview?.postMessage("runtime-password:capabilities");
let dragDepth = 0;
document.addEventListener("dragenter", (e) => { e.preventDefault(); dragDepth++; document.body.classList.add("dropping"); });
document.addEventListener("dragover", (e) => e.preventDefault());
document.addEventListener("dragleave", () => { if (--dragDepth <= 0) { dragDepth = 0; document.body.classList.remove("dropping"); } });
document.addEventListener("drop", (e) => {
  e.preventDefault();
  dragDepth = 0;
  document.body.classList.remove("dropping");
  const files = e.dataTransfer?.files;
  if (files?.length && window.chrome?.webview?.postMessageWithAdditionalObjects)
    window.chrome.webview.postMessageWithAdditionalObjects("install", files);
  else if (files?.length) toast("Drop files on the Orchard window to install them.");
});

// ---------- context menu ----------
function showMenu(x, y, app) {
  const m = $("menu");
  state.menuFor = app;
  m.hidden = false;
  m.style.left = Math.min(x, innerWidth - m.offsetWidth - 8) + "px";
  m.style.top = Math.min(y, innerHeight - m.offsetHeight - 8) + "px";
  m.querySelector("button").focus();
}
function hideMenu() { $("menu").hidden = true; state.menuFor = null; }
$("menu").addEventListener("click", async (e) => {
  const act = e.target.closest("button")?.dataset.act, app = state.menuFor;
  hideMenu();
  if (!app) return;
  if (act === "open") openApp(app);
  if (act === "remove") {
    const tile = document.querySelector(`.tile[data-id="${CSS.escape(app.id)}"]`);
    if (tile && !reduceMotion) {
      tile.animate([{ opacity: 1, transform: "scale(1)" }, { opacity: 0, transform: "scale(.6)", filter: "blur(4px)" }],
                   { duration: 320, easing: "cubic-bezier(.2,.8,.2,1)", fill: "forwards" });
      await new Promise((r) => setTimeout(r, 300));
    }
    await api("/api/apps/remove", { method: "POST", body: app.id });
    toast(`Uninstalled ${app.name}.`);
    refreshApps();
  }
});
document.addEventListener("click", (e) => { if (!$("menu").contains(e.target)) hideMenu(); });

// ---------- settings ----------
function setSettings(open) {
  $("settings").classList.toggle("open", open);
  $("settings").setAttribute("aria-hidden", String(!open));
  $("scrim").hidden = !open;
  requestAnimationFrame(() => $("scrim").classList.toggle("show", open));
  if (open) { $("close-settings").focus(); refreshAutoStart(); refreshUsbDevices(); refreshResources(); refreshUpdate(); refreshIdleShutdown(); refreshKeepWarm(); refreshWindowsPrograms(); refreshGraphics(); refreshRestorePoint(); refreshUiScale(); refreshShare(); }
  else {
    $("runtime-password").value = ""; $("runtime-password").type = "password";
    $("show-runtime-password").textContent = "Show";
    $("new-runtime-password").value = ""; $("confirm-runtime-password").value = "";
    $("password-change-form").hidden = true; $("password-message").textContent = "";
  }
}
$("open-settings").onclick = () => setSettings(true);
$("close-settings").onclick = () => setSettings(false);
$("scrim").onclick = () => setSettings(false);
document.addEventListener("keydown", (e) => { if (e.key === "Escape") { hideMenu(); setSettings(false); } });

async function restartRuntime() {
  await api("/api/vm/start", { method: "POST" });
  refreshRuntime();
}
$("rt-toggle").onclick = async () => {
  const awake = ["ready", "waiting_for_guest", "setup_attention", "booting", "starting"].includes(state.runtime);
  await api(awake ? "/api/vm/sleep" : "/api/vm/start", { method: "POST" });
  refreshRuntime();
};
$("rt-stop").onclick = async () => {
  if (!confirm("Shut down macOS? Open Mac apps will close.")) return;
  const r = await api("/api/vm/stop", { method: "POST" });
  if (!r.ok) toast(r.error || "Couldn't shut down the runtime.", "bad");
  refreshRuntime();
};
// ---------- runtime resources (memory, CPU cores) ----------
let resourcesLoaded = null;
async function refreshResources() {
  let r;
  try { r = await api("/api/settings/resources"); } catch { return; }
  if (!r || !r.cpus) { $("resources-row").hidden = true; return; }
  resourcesLoaded = r;
  const mem = $("res-memory"), cpu = $("res-cpus");
  mem.replaceChildren(); cpu.replaceChildren();
  const memChoices = new Set([4096, 5120, 6144, 8192, 10240, 12288, 16384, 20480, 24576, 32768, 49152, 65536, r.memory_mib]);
  [...memChoices].filter((m) => m >= 4096 && (m <= r.max_mib || m === r.memory_mib)).sort((a, b) => a - b).forEach((m) => {
    const o = document.createElement("option"); o.value = m;
    o.textContent = `${(m / 1024).toFixed(m % 1024 ? 1 : 0)} GB` + (m === 5120 ? " (default)" : "");
    mem.appendChild(o);
  });
  const cpuChoices = new Set([2, 4, 6, 8, 10, 12, 14, 16, r.cpus]);
  [...cpuChoices].filter((c) => c >= 2 && (c <= r.max_cpus || c === r.cpus)).sort((a, b) => a - b).forEach((c) => {
    const o = document.createElement("option"); o.value = c;
    o.textContent = `${c}` + (c === 4 ? " (default)" : "");
    cpu.appendChild(o);
  });
  mem.value = String(r.memory_mib); cpu.value = String(r.cpus);
  $("res-apply").disabled = true;
  $("resources-note").textContent = `This PC has ${(r.host_mib / 1024).toFixed(0)} GB of memory and ${r.host_cpus} logical cores. ` +
    "More memory and cores help large apps such as Xcode; macOS uses them only while it runs.";
  $("resources-row").hidden = false;
}
const resourcesChanged = () => {
  if (!resourcesLoaded) return;
  $("res-apply").disabled = Number($("res-memory").value) === resourcesLoaded.memory_mib && Number($("res-cpus").value) === resourcesLoaded.cpus;
};
$("res-memory").onchange = resourcesChanged;
$("res-cpus").onchange = resourcesChanged;
$("res-apply").onclick = async () => {
  const b = $("res-apply"); b.disabled = true;
  let r;
  try { r = await api("/api/settings/resources", { method: "POST", body: `${$("res-cpus").value} ${$("res-memory").value}` }); }
  catch { r = { ok: false }; }
  if (!r.ok) { toast(r.error || "Couldn't change the runtime's resources.", "bad"); await refreshResources(); return; }
  await refreshResources();
  if (r.restart_needed && confirm("Restart macOS now to use the new resources? Open Mac apps will close.")) {
    const s = await api("/api/vm/stop", { method: "POST" });
    if (s.ok) await api("/api/vm/start", { method: "POST" });
    refreshRuntime();
    toast("macOS is restarting with the new resources.");
  } else if (r.restart_needed) {
    toast("Saved. The new resources apply the next time macOS starts.");
  } else toast("Saved.");
};

// Release notes are Markdown: headings, bullets, bold and links read as plain text.
function plainNotes(md) {
  return md.split("\n").map(line => line
    .replace(/^\s{0,3}#{1,6}\s+/, "")
    .replace(/^(\s*)[-*+]\s+/, "$1• ")
    .replace(/\*\*([^*]+)\*\*/g, "$1")
    .replace(/`([^`]+)`/g, "$1")
    .replace(/\[([^\]]+)\]\(([^)]+)\)/g, "$1 ($2)")
  ).join("\n").replace(/\n{3,}/g, "\n\n").trim();
}

// ---------- Orchard updates ----------
let updateState = null, updatePoll = null;
async function refreshUpdate() {
  let u;
  try { u = await api("/api/update/status"); } catch { return; }
  updateState = u;
  $("update-current").textContent = u.current || "";
  const b = $("update-action"), note = $("update-note");
  const auto = $("update-auto"); auto.setAttribute("aria-pressed", String(!!u.automatic)); auto.textContent = u.automatic ? "On" : "Off";
  const beta = $("update-beta"); beta.setAttribute("aria-pressed", String(!!u.beta)); beta.textContent = u.beta ? "On" : "Off";
  b.disabled = !!(u.checking || u.installing);
  // A build with no release source (this fork's dev builds): nothing to check or install.
  const off = u.enabled === false;
  b.hidden = off; $("update-auto-row").hidden = off; $("update-beta-row").hidden = off;
  if (off) { note.textContent = "Updates are off in this development build. Install new versions of this fork yourself."; clearTimeout(updatePoll); return; }
  if (u.installing) { note.textContent = `Installing Orchard ${u.latest}… Orchard closes and opens again.`; b.textContent = "Updating"; }
  else if (u.checking) { note.textContent = "Checking for updates…"; b.textContent = "Checking"; }
  else if (u.available) { note.textContent = `Orchard ${u.latest} is available.` + (u.winget ? " It installs through winget." : ""); b.textContent = `Update to ${u.latest}`; }
  else if (u.error) { note.textContent = u.error; b.textContent = "Check now"; }
  else if (u.checked_at) { note.textContent = `Up to date. Last checked ${new Date(u.checked_at * 1000).toLocaleString()}.`; b.textContent = "Check now"; }
  else { note.textContent = "Checks for updates once a day."; b.textContent = "Check now"; }
  // The available version's release notes, as plain text (never as HTML).
  $("update-notes").hidden = !(u.available && u.notes);
  $("update-notes-text").textContent = u.available && u.notes ? plainNotes(u.notes) : "";
  clearTimeout(updatePoll);
  if (u.checking && $("settings").classList.contains("open")) updatePoll = setTimeout(refreshUpdate, 1500);
}
$("update-action").onclick = async () => {
  if (updateState?.available) {
    if (!confirm(`Install Orchard ${updateState.latest} now? macOS shuts down and Orchard closes during the update. Save your work in Mac apps first.`)) return;
    $("update-action").disabled = true;
    const r = await api("/api/update/install", { method: "POST" });
    if (!r.ok) toast(r.error || "The update couldn't be started.", "bad");
    else toast("Installing the update. Orchard opens again when it's done.");
  } else {
    await api("/api/update/check", { method: "POST" });
  }
  refreshUpdate();
};
$("update-beta").onclick = async () => {
  const b = $("update-beta"); const on = b.getAttribute("aria-pressed") !== "true";
  if (on && !confirm("Get beta versions of Orchard? They are test versions and can have problems. macOS keeps a restore point from before each update for 14 days.")) return;
  b.disabled = true;
  try {
    const r = await api("/api/update/channel", { method: "POST", body: on ? "beta" : "stable" });
    if (!r.ok) toast(r.error || "Couldn't change the update channel.", "bad");
  } catch { toast("Couldn't change the update channel.", "bad"); }
  b.disabled = false;
  refreshUpdate();
};

// Settings > Updates > Restore point: taken at macOS's first start after an Orchard update.
async function refreshRestorePoint() {
  let r;
  try { r = await api("/api/update/restore-point"); } catch { return; }
  $("restore-point-row").hidden = !r.exists;
  if (!r.exists) return;
  const when = new Date(r.created_unix * 1000).toLocaleString();
  $("restore-point-note").textContent = `macOS as it was on ${when}, before Orchard ${r.to_version} first started it (from ${r.from_version}). ` +
    "Restoring discards everything done in macOS since. Orchard itself stays at its version. Kept for 14 days; it takes disk space as macOS changes.";
  refreshRestorePoint.when = when;
}
$("restore-point-restore").onclick = async () => {
  if (!confirm(`Restore macOS to ${refreshRestorePoint.when}? macOS shuts down first. Files, apps and settings changed in macOS since then are lost. This can't be undone.`)) return;
  const b = $("restore-point-restore"); b.disabled = true; $("restore-point-remove").disabled = true;
  toast("Restoring macOS… this can take a minute.");
  try {
    const r = await api("/api/update/restore-point/restore", { method: "POST" });
    if (!r.ok) toast(r.error || "macOS couldn't be restored.", "bad");
    else toast("macOS was restored. It starts with the next Mac app you open.");
  } catch { toast("macOS couldn't be restored.", "bad"); }
  b.disabled = false; $("restore-point-remove").disabled = false;
  refreshRestorePoint();
};
$("restore-point-remove").onclick = async () => {
  if (!confirm("Remove the restore point? macOS shuts down first. You can't go back to it afterwards.")) return;
  const b = $("restore-point-remove"); b.disabled = true;
  try {
    const r = await api("/api/update/restore-point/remove", { method: "POST" });
    if (!r.ok) toast(r.error || "The restore point couldn't be removed.", "bad");
    else toast("Restore point removed.");
  } catch { toast("The restore point couldn't be removed.", "bad"); }
  b.disabled = false;
  refreshRestorePoint();
};
$("update-auto").onclick = async () => {
  const on = $("update-auto").getAttribute("aria-pressed") !== "true";
  const r = await api("/api/update/auto", { method: "POST", body: on ? "on" : "off" });
  if (!r.ok) toast("Couldn't change the update setting.", "bad");
  refreshUpdate();
};

async function refreshUiScale() {
  let r;
  try { r = await api("/api/settings/ui-scale"); } catch { return; }
  $("ui-scale-select").value = r.setting;
  $("ui-scale-note").textContent = "How big Mac apps and their text appear. Auto matches Windows' display scaling" +
    (r.setting === "auto" ? ` (${r.scale}% on this PC).` : ".");
}
$("ui-scale-select").onchange = async () => {
  const sel = $("ui-scale-select");
  sel.disabled = true;
  try {
    const r = await api("/api/settings/ui-scale", { method: "POST", body: sel.value });
    if (!r.ok) toast("Couldn't change the size.", "bad");
  } catch { toast("Couldn't change the size.", "bad"); }
  sel.disabled = false;
  refreshUiScale();
};

async function refreshIdleShutdown() {
  let r;
  try { r = await api("/api/settings/idle-shutdown"); } catch { return; }
  const b = $("idle-shutdown-toggle");
  b.setAttribute("aria-pressed", String(!!r.enabled)); b.textContent = r.enabled ? "On" : "Off";
  if (r.host_mib && r.host_mib <= 16 * 1024 && !r.enabled)
    $("idle-shutdown-note").textContent = "Recommended on this PC: two minutes after the last Mac app closes, macOS pauses and gives its memory back to Windows. The next app wakes macOS instead of starting it again, usually much faster. If that can't help on this PC, macOS shuts down after 10 minutes instead.";
}
$("idle-shutdown-toggle").onclick = async () => {
  const b = $("idle-shutdown-toggle"); const on = b.getAttribute("aria-pressed") !== "true";
  b.disabled = true;
  try {
    const r = await api("/api/settings/idle-shutdown", { method: "POST", body: on ? "on" : "off" });
    if (!r.ok) toast("Couldn't change the setting.", "bad");
  } catch { toast("Couldn't change the setting.", "bad"); }
  b.disabled = false;
  refreshIdleShutdown();
};

// Settings > Keep apps warm: up to three library apps kept running, hidden, inside macOS.
const KEEP_WARM_IDS = ["keep-warm-1", "keep-warm-2", "keep-warm-3"];
const keepWarmEligible = (app) =>
  /^[A-Za-z0-9_][A-Za-z0-9._-]*\.[A-Za-z0-9._-]+$/.test(app.id) && app.id.length < 200 &&
  app.id !== "com.apple.dt.Xcode" && !app.unsupported;
async function refreshKeepWarm() {
  let r;
  try { r = await api("/api/settings/keep-warm"); } catch { return; }
  const chosen = Array.isArray(r.apps) ? r.apps : [];
  const apps = state.apps.filter(keepWarmEligible).sort((a, b) => a.name.localeCompare(b.name));
  KEEP_WARM_IDS.forEach((selId, i) => {
    const sel = $(selId);
    sel.textContent = "";
    sel.append(new Option("None", ""));
    for (const app of apps) sel.append(new Option(app.name, app.id));
    const id = chosen[i] || "";
    // Chosen before but no longer in the library: keep it listed so it isn't dropped silently.
    if (id && !apps.some((a) => a.id === id)) sel.append(new Option(id, id));
    sel.value = id;
  });
}
async function saveKeepWarm() {
  const ids = [...new Set(KEEP_WARM_IDS.map((selId) => $(selId).value).filter(Boolean))];
  KEEP_WARM_IDS.forEach((selId) => { $(selId).disabled = true; });
  try {
    const r = await api("/api/settings/keep-warm", { method: "POST", body: ids.join("\n") });
    if (!r.ok) toast(r.error || "Couldn't change the setting.", "bad");
    else if (ids.length) toast("Saved. These apps start hidden once macOS is up and nothing else is going on.");
  } catch { toast("Couldn't change the setting.", "bad"); }
  KEEP_WARM_IDS.forEach((selId) => { $(selId).disabled = false; });
  refreshKeepWarm();
}
KEEP_WARM_IDS.forEach((selId) => { $(selId).onchange = saveKeepWarm; });

// Settings > Windows programs: Wine inside macOS, set up by orchard-wine-setup.sh.
let winprogTimer = null;
async function refreshWindowsPrograms() {
  let r;
  try { r = await api("/api/settings/windows-programs"); } catch { return; }
  const b = $("winprog-button"), note = $("winprog-note");
  if (!note.dataset.base) note.dataset.base = note.textContent;
  clearTimeout(winprogTimer);
  b.disabled = false;
  if (r.state === "working") {
    b.disabled = true;
    b.textContent = "Working…";
    note.textContent = (r.stage || "Working") + "…";
    winprogTimer = setTimeout(refreshWindowsPrograms, 2000);
    return;
  }
  b.disabled = !r.macos;
  b.textContent = r.installed ? "Remove" : "Set up";
  b.dataset.action = r.installed ? "remove" : "install";
  let text = note.dataset.base;
  if (!r.macos) text += " Start macOS to set it up.";
  else if (r.installed) text = `Set up (${r.installed}). Open a Windows program from Finder, or open “Windows Programs” in Applications for the ones you installed.`;
  if (r.state === "failed" && r.error) text += ` Last attempt failed: ${r.error}`;
  note.textContent = text;
}
$("winprog-button").onclick = async () => {
  const b = $("winprog-button"), action = b.dataset.action || "install";
  if (action === "remove" && !confirm("Remove Windows programs from macOS? Programs you installed stay in their C: drive, for next time.")) return;
  b.disabled = true;
  try {
    const r = await api("/api/settings/windows-programs", { method: "POST", body: action });
    if (!r.ok) toast(r.error || "Couldn't start it.", "bad");
  } catch { toast("Couldn't start it.", "bad"); }
  refreshWindowsPrograms();
};

// A setting that applies at macOS's next start: restart now, or leave it for later.
async function offerRestart(what) {
  if (!confirm(`Restart macOS now to use ${what}? Open Mac apps will close.`)) {
    toast("Saved. It applies the next time macOS starts.");
    return;
  }
  toast("macOS is restarting…");
  const s = await api("/api/vm/stop", { method: "POST" });
  const r = s.ok ? await api("/api/vm/start", { method: "POST" }) : s;
  refreshRuntime();
  toast(r.ok ? `macOS restarted with ${what}.` : (r.error || "macOS didn't restart."), r.ok ? "ok" : "bad");
}
// Settings > Graphics: where macOS's graphics run, and software Metal's processor limit.
const GRAPHICS_NAMES = { card: "the graphics card", software: "software Metal (on the processor)", basic: "basic graphics (no Metal)" };
async function refreshGraphics() {
  let r;
  try { r = await api("/api/settings/graphics"); } catch { return; }
  if (!r || r.mode === undefined) return;
  $("graphics-row").hidden = r.current === null;
  const sel = $("graphics-select");
  sel.value = r.mode;
  sel.querySelector('option[value="card"]').disabled = !r.card_ok;
  sel.querySelector('option[value="software"]').disabled = !r.software_available;
  const card = r.card ? `${r.card}${r.vulkan ? ` (Vulkan ${r.vulkan})` : ""}` : "This PC's graphics card";
  let note = r.current ? `macOS uses ${GRAPHICS_NAMES[r.current]}.` : "";
  if (!r.card_ok) note += ` ${card} is below the Vulkan 1.3 that Orchard's graphics on the card need.`;
  if (r.software_refused) note += " Software Metal was refused on this PC, so macOS fell back to basic graphics. Choose Software Metal to try it again.";
  const wanted = r.mode === "auto" ? null : r.mode;
  if (wanted && wanted !== r.current) note += ` Changes to ${GRAPHICS_NAMES[wanted]} at macOS's next start.`;
  $("graphics-note").textContent = note.trim();
  const showLimit = r.current === "software" || r.mode === "software" || (r.mode === "auto" && !r.card_ok && r.software_available && !r.software_refused);
  $("sm-limit-row").hidden = !showLimit || r.current === null;
  const b = $("sm-limit-toggle");
  b.setAttribute("aria-pressed", String(!!r.limit)); b.textContent = r.limit ? "On" : "Off";
  $("sm-limit-note").textContent = `Software Metal draws on ${r.limit_threads} of the processor's ${r.host_threads} threads, so Windows stays responsive. Mac graphics get slower. Applies at macOS's next start.`;
}
$("graphics-select").onchange = async () => {
  const sel = $("graphics-select");
  sel.disabled = true;
  try {
    const r = await api("/api/settings/graphics", { method: "POST", body: sel.value });
    if (!r.ok) toast(r.error || "Couldn't change the graphics.", "bad");
    else if (r.restart_needed) await offerRestart("the new graphics");
  } catch { toast("Couldn't change the graphics.", "bad"); }
  sel.disabled = false;
  refreshGraphics();
};
$("sm-limit-toggle").onclick = async () => {
  const b = $("sm-limit-toggle"); const on = b.getAttribute("aria-pressed") !== "true";
  b.disabled = true;
  try {
    const r = await api("/api/settings/software-metal-limit", { method: "POST", body: on ? "on" : "off" });
    if (!r.ok) toast("Couldn't change the setting.", "bad");
    else if (r.restart_needed) await offerRestart("the new processor limit");
  } catch { toast("Couldn't change the setting.", "bad"); }
  b.disabled = false;
  refreshGraphics();
};

async function refreshAutoStart() {
  try {
    const r = await api("/api/settings/auto-start");
    const b = $("auto-start-toggle"); b.setAttribute("aria-pressed", String(!!r.enabled)); b.textContent = r.enabled ? "On" : "Off";
  } catch { toast("Couldn't read startup settings.", "bad"); }
}
$("auto-start-toggle").onclick = async () => {
  const b = $("auto-start-toggle"); const enabled = b.getAttribute("aria-pressed") !== "true";
  b.disabled = true;
  try {
    const r = await api("/api/settings/auto-start", { method: "POST", body: enabled ? "on" : "off" });
    if (!r.ok) toast("Couldn't change startup settings.", "bad");
    await refreshAutoStart();
  } catch { toast("Couldn't change startup settings.", "bad"); }
  finally { b.disabled = false; }
};
async function refreshUsbDevices() {
  const list = $("usb-devices");
  list.textContent = "Looking for Apple USB devices…";
  try {
    const r = await api("/api/usb/devices");
    if (!r.ok) { list.textContent = r.error || "USB support is unavailable."; return; }
    list.replaceChildren();
    if (!r.devices.length) { list.textContent = "No iPhone, iPad or USB Bluetooth adapter found."; return; }
    for (const d of r.devices) {
      const row = document.createElement("div"); row.className = "row";
      const name = document.createElement("span");
      const hex = (n) => (n ?? 0x05ac).toString(16).padStart(4, "0");
      name.textContent = `${d.kind === "bluetooth" ? "Bluetooth adapter" : "Apple device"} · ${hex(d.vendor)}:${hex(d.product)} · ${d.bus}:${d.address}`;
      const button = document.createElement("button"); button.className = "btn";
      button.textContent = d.attached ? "Disconnect" : "Connect";
      button.onclick = async () => {
        button.disabled = true;
        try {
          const result = await api(d.attached ? "/api/usb/detach" : "/api/usb/attach", {
            method: "POST", body: `${d.bus} ${d.address} ${d.product} ${d.vendor ?? 1452}`
          });
          if (!result.ok) toast(result.error || "Couldn't change USB connection.", "bad");
        } catch { toast("Couldn't change USB connection.", "bad"); }
        await refreshUsbDevices();
      };
      row.append(name, button); list.appendChild(row);
    }
  } catch { list.textContent = "Couldn't list USB devices."; }
}
$("usb-refresh").onclick = refreshUsbDevices;
$("open-shared").onclick = async () => {
  const r = await api("/api/fs/open", { method: "POST" });
  if (r.ok === false) toast(r.error || "Couldn't open Finder.", "bad");
};
// ---------- what macOS can see (Settings > Files) ----------
// Widening (all drives, sharing back on, read-only -> read-write) is confirmed in a Windows
// dialog by orchardd; folders come from the Windows folder picker only.
const SHARE_NOTES = {
  all: "Mac apps can read and change everything on this PC's drives in ~/Windows.",
  folders: "Mac apps see only these folders in ~/Windows. Files dropped from elsewhere are copied into macOS.",
  off: "Mac apps can't see your Windows files. Dropped files are copied into macOS.",
};
function renderShare(s) {
  if (!s || !s.mode) return;
  $("share-mode").value = s.mode;
  $("share-note").textContent = SHARE_NOTES[s.mode] || "";
  $("share-folders-row").hidden = s.mode !== "folders";
  const list = $("share-folders");
  list.replaceChildren();
  if (!s.folders.length) list.textContent = "No folders chosen yet: macOS sees nothing until you add one.";
  for (const f of s.folders) {
    const row = document.createElement("div"); row.className = "share-folder";
    const name = document.createElement("span"); name.className = "share-path"; name.title = f.path;
    name.textContent = f.path + (f.available ? "" : " (not found)");
    const ro = document.createElement("label"); ro.className = "share-ro";
    const cb = document.createElement("input"); cb.type = "checkbox"; cb.checked = f.read_only;
    cb.onchange = () => shareCall("/api/share/folders/access", `${cb.checked ? "ro" : "rw"} ${f.path}`);
    ro.append(cb, " Read-only");
    const rm = document.createElement("button"); rm.className = "btn"; rm.type = "button"; rm.textContent = "Remove";
    rm.onclick = () => shareCall("/api/share/folders/remove", f.path);
    row.append(name, ro, rm); list.appendChild(row);
  }
}
async function refreshShare() { try { renderShare(await api("/api/share")); } catch {} }
function shareError(msg) {
  toast(msg === "Not changed." ? "Sharing wasn't changed." : (msg || "Couldn't change sharing."), "bad");
}
async function shareCall(path, body) {
  let r;
  try { r = await api(path, { method: "POST", body }); } catch { r = { ok: false }; }
  // Wider access and new folders are answered in a Windows dialog; orchardd doesn't wait for it.
  if (r.pending) { renderShare(r); return waitShare(); }
  if (r.ok) { renderShare(r); return; }
  if (!r.cancelled) shareError(r.error);
  refreshShare();
}
async function waitShare() {
  for (let i = 0; i < 1200; ++i) {
    await new Promise((res) => setTimeout(res, 500));
    let s; try { s = await api("/api/share"); } catch { continue; }
    if (s.pending) continue;
    renderShare(s);
    if (s.message) shareError(s.message);
    return;
  }
}
$("share-mode").onchange = () => shareCall("/api/share/mode", $("share-mode").value);
$("share-add-rw").onclick = () => shareCall("/api/share/folders/add", "rw");
$("share-add-ro").onclick = () => shareCall("/api/share/folders/add", "ro");
$("export-report").onclick = async () => {
  const r = await api("/api/diagnostics/export", { method: "POST" });
  toast(r.ok ? `Report saved to ${r.path}. It's selected in File Explorer, ready to send.` : "Couldn't save the report.", r.ok ? "ok" : "bad");
};
$("show-runtime-password").onclick = () => {
  const input = $("runtime-password");
  if (input.type === "text") { input.value = ""; input.type = "password"; $("show-runtime-password").textContent = "Show"; return; }
  if (!window.chrome?.webview) { $("password-message").textContent = "Open Orchard to view the runtime password."; return; }
  window.chrome.webview.postMessage("runtime-password:get");
};
$("change-runtime-password").onclick = () => { $("password-change-form").hidden = !$("password-change-form").hidden; };
$("save-runtime-password").onclick = () => {
  const value = $("new-runtime-password").value;
  const message = $("password-message");
  if (value !== $("confirm-runtime-password").value) { message.textContent = "Passwords do not match."; return; }
  if (value.length < 8 || value.length > 128 || !/^[\x20-\x7e]+$/.test(value)) {
    message.textContent = "Use 8–128 standard printable characters."; return;
  }
  if (!window.chrome?.webview) { message.textContent = "Open Orchard to change the password."; return; }
  $("save-runtime-password").disabled = true; message.textContent = "Changing password…";
  window.chrome.webview.postMessage("runtime-password:set:" + value);
};
$("add-app").onclick = addApp;
$("empty-add").onclick = addApp;

// ---------- Mac desktop (#109) ----------
// All of macOS in one resizable window, like a VM; the app windows are hidden while it is open.
$("open-desktop").onclick = async () => {
  try {
    const r = await api("/api/stream/desktop", { method: "POST", body: "on" });
    if (r.ok === false) toast(r.error || "The Mac desktop couldn't open.", "bad");
    else if (!r.open) toast("Opening the Mac desktop…");
  } catch { toast("Orchard's background service isn't responding. Close and reopen Orchard.", "bad"); }
};

// ---------- toast ----------
let toastTimer;
function toast(msg, tone = "") {
  const t = $("toast");
  t.hidden = true; void t.offsetWidth;          // restart the entrance animation
  t.textContent = msg; t.dataset.tone = tone; t.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (t.hidden = true), tone === "bad" ? 7000 : 4200);
}

// ---------- polling ----------
async function refreshApps() {
  try { state.apps = await api("/api/apps"); if (!Array.isArray(state.apps)) state.apps = []; } catch { state.apps = []; }
  renderApps();
}
async function refreshRuntime() {
  try {
    const [vm, setup, wins] = await Promise.all([api("/api/vm/status"), api("/api/provision/status"), api("/api/windows")]);
    state.runtime = setup && setup.vm_exists === false ? "not_installed" : vm.state;
    state.setup = setup;
    state.running = new Set(Array.isArray(wins) ? wins.map((w) => w.title) : []);
    if (vm.ram_mb) {
      const used = vm.working_set_mb || 0;
      $("rt-mem").textContent = used
        ? `${(used / 1024).toFixed(1)} GB in use of ${(vm.ram_mb / 1024).toFixed(0)} GB`
        : `Up to ${(vm.ram_mb / 1024).toFixed(0)} GB while Mac apps are open`;
      $("rt-meter").style.width = `${Math.min(100, (used / vm.ram_mb) * 100).toFixed(0)}%`;
    }
    checkLowMemory(vm);
  } catch { state.runtime = "unknown"; }
  renderStatus();
  renderApps();
}

// Windows short of free memory can make Mac apps slow (Windows may page macOS's memory out). Say so
// once per session when it lasts ~10 s with macOS running, rather than leave it unexplained.
let lowMemPolls = 0;
function checkLowMemory(vm) {
  const free = vm && vm.host_free_mib;
  const running = vm && (vm.state === "ready" || vm.state === "running");
  lowMemPolls = running && free && free < 1024 ? lowMemPolls + 1 : 0;
  if (lowMemPolls < 4) return;
  let seen = false; try { seen = sessionStorage.getItem("orchard-low-mem") === "1"; } catch {}
  if (seen) return;
  try { sessionStorage.setItem("orchard-low-mem", "1"); } catch {}
  const msg = `Windows is low on memory (${(free / 1024).toFixed(1)} GB free), so Mac apps may be slow.`;
  const plain = `${msg} Close programs you aren't using, or give macOS less memory in Settings.`;
  api("/api/settings/idle-shutdown").then((r) => {
    toast(r && !r.enabled
      ? `${msg} Turn on Settings > Free memory when idle to get macOS's memory back whenever no Mac app is open, or give macOS less memory.`
      : plain, "bad");
  }).catch(() => toast(plain, "bad"));
}

// The runtime's disk speed matters more than anything else. Say so once if it's a hard disk.
async function checkStorage() {
  let s; try { s = await api("/api/system/storage"); } catch { return; }
  if (!s || !s.drive) return;
  $("storage-row").hidden = false;
  $("storage-note").textContent = s.slow
    ? `The runtime is on a hard disk (${s.drive}). Mac apps start much faster from an SSD.`
    : `The runtime is on ${s.drive}${s.bus === "nvme" ? " (NVMe SSD)" : s.bus === "usb" ? " (USB drive)" : ""}.`;
  let seen = false; try { seen = sessionStorage.getItem("orchard-slow-disk") === "1"; } catch {}
  if (s.slow && !seen) {
    toast(`Mac apps are on a hard disk (${s.drive}), so they'll start slowly. An SSD makes them start in seconds.`);
    try { sessionStorage.setItem("orchard-slow-disk", "1"); } catch {}
  }
}

// Storage chosen on a drive that is gone (#148): a lasting notice with a way back to the default
// location, rather than a Manager that only says macOS isn't installed. Clears itself when the
// drive comes back.
// A locked or not-yet-mounted drive still holds the runtime (retry_first): Check again comes first.
let storageHealth = null;
async function checkStorageHealth(announce) {
  let h; try { h = await api("/api/storage/health"); } catch { return; }
  storageHealth = h;
  let note = $("storage-health");
  if (!h || h.ok !== false) {
    if (note) { note.remove(); if (announce === true) { toast("Orchard's storage location can be opened again.", "ok"); refreshRuntime(); } }
    return;
  }
  if (announce === true) toast("Orchard's storage location still can't be opened.", "bad");
  if (!note) {
    note = document.createElement("div"); note.id = "storage-health"; note.className = "warn"; note.setAttribute("role", "alert");
    const again = document.createElement("button"); again.className = "btn"; again.type = "button";
    again.textContent = "Check again";
    again.onclick = async () => { again.disabled = true; await checkStorageHealth(true); again.disabled = false; };
    const reset = document.createElement("button"); reset.className = "btn"; reset.type = "button"; reset.id = "storage-reset";
    reset.textContent = "Use the default location";
    reset.onclick = async () => {
      const retry = storageHealth && storageHealth.retry_first;
      if (!confirm("Use Orchard's default storage location? macOS then has to be set up again. Nothing on the other drive is deleted." +
                   (retry ? "\n\nIf that drive is only locked or disconnected, select Cancel, unlock or reconnect it, then select Check again." : ""))) return;
      reset.disabled = true;
      const r = await api("/api/storage/reset", { method: "POST" }).catch(() => ({}));
      reset.disabled = false;
      if (r.ok && !r.error) { toast("Storage is back at the default location. Set up macOS again to continue.", "ok"); checkStorageHealth(); refreshRuntime(); }
      else toast(r.error || r.message || "The storage location couldn't be reset.", "bad");
    };
    note.append(document.createElement("span"), document.createElement("br"), again, " ", reset);
    document.querySelector("#library .lib-head").after(note);
  }
  note.firstChild.textContent = h.message;
  // Links this session may not follow (an Orchard started by an installer): the runtime is intact,
  // and a reset would only cut Orchard off from it.
  $("storage-reset").hidden = h.problem === "links_blocked";
}
checkStorageHealth();
setInterval(checkStorageHealth, 15000);

$("free-space").onclick = async () => {
  const r = await api("/api/vm/compact", { method: "POST" }).catch(() => null);
  toast(r && r.ok ? "Orchard will free up space the next time no Mac app is open for a few minutes." : "Couldn't schedule that. Try again.", r && r.ok ? "ok" : "bad");
};

refreshApps();
refreshRuntime();
pollInstall();
checkStorage();
setInterval(refreshRuntime, 2500);
// Pick up App Store registrations even if an automatic job starts and finishes between polls.
setInterval(refreshApps, 10000);

// Deep link: OrchardManager.exe --settings opens straight to Settings.
if (location.hash === "#settings") setSettings(true);
