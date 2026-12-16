// written by fd21d69f9adc05e461ac
"use strict";
const TOKEN = window.MODMIUM_TOKEN;
const api = (path, opts = {}) => fetch(path, {
  ...opts,
  headers: { "X-Modmium-Token": TOKEN, ...(opts.body ? { "Content-Type": "application/json" } : {}), ...(opts.headers || {}) },
});

let apps = [];
let running = new Set();
let steam = { shown: false, installed: false, installing: false, icon: null };  // shown once Nix is installed
const STEAM_ID = "__steam__";
let editing = null;       // id being edited, or null when adding
let editingIcon = null;   // preserve a nixpkgs app's iconUrl across an edit
let editingRoot = null;   // preserve a nixpkgs app's GC root across an edit (needed to uninstall it)

const grid = document.getElementById("grid");
const empty = document.getElementById("empty");
const dlg = document.getElementById("dlg");
const form = document.getElementById("form");
const banner = document.getElementById("nix-banner");
const f = id => document.getElementById(id);

function render() {
  grid.innerHTML = "";
  empty.hidden = apps.length > 0 || steam.shown;
  if (steam.shown) {                                    // built-in Steam tile: installs, then launches
    const t = document.createElement("button");
    t.className = "tile steam" + (steam.installing ? " busy" : "");
    t.dataset.id = STEAM_ID;
    t.title = "Steam";
    const label = steam.installing ? "Installing…" : (steam.installed ? "Steam" : "Install Steam");
    const opts = (steam.installed && !steam.installing) ? `<span class="edit" title="Steam options">⋯</span>` : "";
    const glyph = steam.icon ? `<img src="${esc(steam.icon)}" alt="">` : "S";
    t.innerHTML = `<span class="glyph">${glyph}</span><span class="label">${esc(label)}</span>${opts}`;
    const o = t.querySelector(".edit");
    if (o) o.addEventListener("click", e => { e.stopPropagation(); openSteamDlg(); });
    t.addEventListener("click", steamTileClick);
    grid.appendChild(t);
  }
  for (const a of apps) {
    const tile = document.createElement("button");
    tile.className = "tile";
    tile.dataset.id = a.id;
    tile.title = a.name;
    const face = a.iconUrl
      ? `<span class="glyph"><img src="${esc(a.iconUrl)}" alt=""></span>`
      : `<span class="glyph">${esc(a.name.slice(0, 1).toUpperCase())}</span>`;
    tile.innerHTML = `${face}<span class="label">${esc(a.name)}</span><span class="edit" title="Edit">✎</span>`;
    tile.querySelector(".edit").addEventListener("click", e => { e.stopPropagation(); openForm(a); });
    tile.addEventListener("click", () => clickApp(a));
    grid.appendChild(tile);
  }
  markRunning();
}

function markRunning() {
  for (const tile of grid.children) tile.classList.toggle("running", running.has(tile.dataset.id));
}

async function clickApp(a) {
  if (running.has(a.id)) {
    if (!confirm(`${a.name} is already running.\nKill it and launch again?`)) return;
    await api("/api/kill", { method: "POST", body: JSON.stringify({ id: a.id }) });
    running.delete(a.id); markRunning();
  }
  await launch(a);
}

async function launch(a) {
  const tile = [...grid.children].find(t => t.dataset.id === a.id);
  tile && tile.classList.add("busy");
  try {
    const r = await api("/api/launch", { method: "POST", body: JSON.stringify({ id: a.id }) });
    if (!r.ok) throw new Error(await r.text());
    running.add(a.id); markRunning();
  } catch (e) {
    alert(`Couldn't launch ${a.name}:\n${e.message}`);
  } finally {
    setTimeout(() => tile && tile.classList.remove("busy"), 600);
  }
}

// ---- status polling: running apps + nix state ----
async function poll() {
  try {
    const s = await (await api("/api/status")).json();
    running = new Set(s.running);
    const ns = { shown: !!s.nix_installed, installed: !!s.steam_installed, installing: !!s.steam_installing, icon: s.steam_icon || null };
    const changed = ns.shown !== steam.shown || ns.installed !== steam.installed || ns.installing !== steam.installing || ns.icon !== steam.icon;
    steam = ns;
    if (changed) render(); else markRunning(); // re-render only when the Steam tile's state flips
    updateBanner(s);
  } catch {}
}

function updateBanner(s) {
  f("add-nix").hidden = !s.nix_installed;
  f("upload").hidden = !s.nix_installed;
  f("logs").hidden = !s.nix_installed;
  if (s.nix_installed) { banner.hidden = true; return; }
  banner.hidden = false;
  f("nix-install").disabled = s.nix_installing;
  f("nix-msg").textContent = s.nix_installing
    ? "Installing Nix… this can take a few minutes."
    : "Nix isn't installed — it's needed to run apps.";
}

f("nix-install").addEventListener("click", async () => {
  f("nix-install").disabled = true;
  await api("/api/nix/install", { method: "POST", body: "{}" });
  poll();
});

// ---- add / edit form ----
function openForm(app) {
  editing = app ? app.id : null;
  editingIcon = app ? app.iconUrl : null;
  editingRoot = app ? app.gcRoot : null;
  f("dlg-title").textContent = app ? "Edit app" : "Add app";
  f("f-name").value = app ? app.name : "";
  // new entries carry target/fhs/args/wrapper/env; migrate an old exec-based entry on the fly
  const v = app ? (app.target !== undefined ? app : fromExec(app.exec)) : { target: "", args: "", fhs: true };
  f("f-target").value = v.target || "";
  f("f-args").value = v.args || "";
  f("f-fhs").checked = app ? !!v.fhs : true; // default on for a new (foreign) binary
  f("f-wrapper").value = v.wrapper || "";
  f("f-env").value = (v.env || []).join("\n");
  f("f-del").hidden = !app;
  dlg.showModal();
}

function fromExec(exec) { // migrate a legacy ["wl","--fhs",target,...args] entry
  const argv = exec.slice(1);
  const fhs = argv[0] === "--fhs";
  if (fhs) argv.shift();
  return { target: argv.shift() || "", args: argv.join(" "), fhs, wrapper: "", env: [] };
}

form.addEventListener("submit", async e => {
  if (!e.submitter || e.submitter.value !== "save") return; // cancel just closes
  e.preventDefault();
  if (!f("f-name").value.trim() || !f("f-target").value.trim()) return;
  const entry = {
    id: editing || "", name: f("f-name").value.trim(),
    target: f("f-target").value.trim(), fhs: f("f-fhs").checked,
    args: f("f-args").value.trim(), wrapper: f("f-wrapper").value.trim(),
    env: f("f-env").value.split("\n").map(s => s.trim()).filter(s => s.includes("=")),
  };
  if (editingIcon) entry.iconUrl = editingIcon; // keep a nixpkgs icon through an edit
  if (editingRoot) entry.gcRoot = editingRoot; // keep its GC root, so uninstall still works
  apps = editing ? apps.map(a => a.id === editing ? entry : a) : [...apps, entry];
  await persist();
  dlg.close();
});

f("f-del").addEventListener("click", async () => {
  if (!editing) return;
  const a = apps.find(x => x.id === editing);
  if (!a) return;
  if (!confirm(`Uninstall ${a.name}?\nThis removes it from the launcher and deletes the files Modmium installed for it.`)) return;
  f("f-del").disabled = true;
  try {
    const r = await api("/api/uninstall", { method: "POST", body: JSON.stringify({ id: editing }) });
    if (!r.ok) throw new Error(await r.text());
    await load();
    dlg.close();
  } catch (e) {
    alert("Couldn't uninstall: " + e.message);
  } finally {
    f("f-del").disabled = false;
  }
});

// ---- per-app log viewer ----
const logdlg = document.getElementById("logdlg");
let logTimer = null, logApp = null;

document.getElementById("logs").addEventListener("click", async () => {
  await fillLogApps();
  logdlg.showModal();
  await refreshLog(true);
  logTimer = setInterval(refreshLog, 1500);
});
logdlg.addEventListener("close", () => { clearInterval(logTimer); logTimer = null; });

async function fillLogApps() {
  let items = [];
  try { items = await (await api("/api/logs")).json(); } catch {}
  const sel = f("log-app"), prev = sel.value;
  sel.innerHTML = "";
  if (!items.length) {
    sel.insertAdjacentHTML("beforeend", `<option value="">(nothing launched yet)</option>`);
    logApp = null; f("log-out").textContent = ""; return;
  }
  items.sort((a, b) => (b.running === true) - (a.running === true));   // running first
  for (const it of items) {
    const o = document.createElement("option");
    o.value = it.id; o.textContent = it.name + (it.running ? " (running)" : "");
    sel.appendChild(o);
  }
  sel.value = items.some(i => i.id === prev) ? prev : items[0].id;
  logApp = sel.value;
}

f("log-app").addEventListener("change", e => { logApp = e.target.value; refreshLog(true); });

async function refreshLog(force) {
  if (!logApp) return;
  try {
    const s = await (await api("/api/logs/" + encodeURIComponent(logApp))).json();
    const out = f("log-out");
    const atBottom = out.scrollTop + out.clientHeight >= out.scrollHeight - 20;
    out.textContent = s.log || "(empty)";
    if (force || atBottom) out.scrollTop = out.scrollHeight;
  } catch {}
}

f("log-copy").addEventListener("click", async () => {
  const b = f("log-copy"), t = b.textContent;
  try { await navigator.clipboard.writeText(f("log-out").textContent); b.textContent = "Copied!"; }
  catch { b.textContent = "Copy failed"; }
  setTimeout(() => { b.textContent = t; }, 1200);
});

// ---- add from nixpkgs ----
const nixdlg = document.getElementById("nixdlg");
document.getElementById("add-nix").addEventListener("click", () => {
  f("n-attr").value = ""; f("n-name").value = "";
  f("n-progress").hidden = true; f("n-log").textContent = ""; f("n-error").hidden = true;
  f("n-go").disabled = false;
  nixdlg.showModal();
});

document.getElementById("nixform").addEventListener("submit", async e => {
  if (!e.submitter || e.submitter.value !== "go") return;    // Close just dismisses
  e.preventDefault();
  const attr = f("n-attr").value.trim();
  if (!attr) return;
  f("n-go").disabled = true; f("n-error").hidden = true; f("n-progress").hidden = false;
  const r = await api("/api/nix/add", { method: "POST", body: JSON.stringify({ attr, name: f("n-name").value.trim() }) });
  if (!r.ok) { showNixErr((await r.json()).error || "couldn't start build"); return; }
  pollAdd();
});

async function pollAdd() {
  let s;
  try { s = await (await api("/api/nix/add")).json(); } catch { return setTimeout(pollAdd, 1500); }
  f("n-log").textContent = s.log || "";
  f("n-log").scrollTop = f("n-log").scrollHeight;
  if (s.busy) return void setTimeout(pollAdd, 1500);
  if (s.error) return showNixErr(s.error);
  if (s.done) { await load(); nixdlg.close(); }
  f("n-go").disabled = false;
}

function showNixErr(msg) {
  f("n-error").textContent = msg + " — check the build log above.";
  f("n-error").hidden = false;
  f("n-go").disabled = false;
}

// ---- Steam: install (dialog) or launch (the steam-launch client) ----
const steamdlg = document.getElementById("steamdlg");
let steamTimer = null;
let uninstallArmed = false, uninstallTimer = null; // uninstall needs two presses (it wipes steam-home)

function disarmUninstall() {
  clearTimeout(uninstallTimer); uninstallArmed = false;
  f("s-uninstall").textContent = "Uninstall Steam";
  f("s-error").hidden = true;
}

function steamTileClick() {
  if (steam.installed && !steam.installing) return void steamLaunch();
  openSteamDlg(); // not installed, or install in progress
}

function openSteamDlg() {
  const done = steam.installed && !steam.installing; // installed: offer uninstall instead of install
  f("s-error").hidden = true;
  f("s-progress").hidden = !steam.installing;
  f("s-title").textContent = done ? "Steam" : "Install Steam";
  f("s-hint").hidden = done;
  f("s-go").hidden = done;
  f("s-go").disabled = steam.installing;
  f("s-uninstall").hidden = !done;
  f("s-uninstall").disabled = false;
  disarmUninstall(); // start un-armed every time the dialog opens
  if (!steam.installing) f("s-log").textContent = "";
  steamdlg.showModal();
  if (steam.installing) pollSteam();
}
steamdlg.addEventListener("close", () => { clearInterval(steamTimer); steamTimer = null; disarmUninstall(); });

document.getElementById("steamform").addEventListener("submit", async e => {
  const v = e.submitter && e.submitter.value;
  if (v === "uninstall") {
    e.preventDefault();
    const btn = f("s-uninstall");
    if (!uninstallArmed) { // first press: arm + warn, don't delete yet
      uninstallArmed = true;
      btn.textContent = "Delete everything — press again";
      f("s-error").textContent = "This permanently deletes /usr/local/steam-home: the Steam client, every installed game and all save data (several GB). This cannot be undone.";
      f("s-error").hidden = false;
      clearTimeout(uninstallTimer);
      uninstallTimer = setTimeout(disarmUninstall, 6000); // auto-disarm if they hesitate
      return;
    }
    clearTimeout(uninstallTimer); uninstallArmed = false; // second press: do it
    btn.disabled = true;
    try {
      const r = await api("/api/steam/uninstall", { method: "POST", body: "{}" });
      if (!r.ok) throw new Error(await r.text());
      steamdlg.close(); poll();
    } catch (err) {
      f("s-error").textContent = "Uninstall failed: " + err.message; f("s-error").hidden = false;
      btn.disabled = false; btn.textContent = "Uninstall Steam";
    }
    return;
  }
  if (v !== "go") return; // Close just dismisses
  e.preventDefault();
  f("s-go").disabled = true; f("s-error").hidden = true; f("s-progress").hidden = false;
  f("s-status").textContent = "Installing… several GB, this can take a while.";
  const r = await api("/api/steam/install", { method: "POST", body: "{}" });
  if (!r.ok) { f("s-error").textContent = ((await r.json()).error || "couldn't start"); f("s-error").hidden = false; f("s-go").disabled = false; return; }
  pollSteam();
});

function pollSteam() {
  clearInterval(steamTimer);
  steamTimer = setInterval(async () => {
    let s; try { s = await (await api("/api/steam")).json(); } catch { return; }
    f("s-log").textContent = s.log || ""; f("s-log").scrollTop = f("s-log").scrollHeight;
    if (!s.installing) {
      clearInterval(steamTimer); steamTimer = null;
      if (s.installed) { steamdlg.close(); poll(); } // tile flips to launch
      else { f("s-error").textContent = "Install failed — see the log above."; f("s-error").hidden = false; f("s-go").disabled = false; }
    }
  }, 2000);
}

async function steamLaunch() {
  if (running.has(STEAM_ID)) {
    if (!confirm("Steam is already running.\nStop it and start again?")) return;
    await api("/api/kill", { method: "POST", body: JSON.stringify({ id: STEAM_ID }) });
    running.delete(STEAM_ID); markRunning();
  }
  const tile = [...grid.children].find(t => t.dataset.id === STEAM_ID);
  tile && tile.classList.add("busy");
  try {
    const r = await api("/api/steam/launch", { method: "POST", body: "{}" });
    if (!r.ok) throw new Error(await r.text());
    running.add(STEAM_ID); markRunning();
    steamStartingNotice(); // warn that the first-launch blank window is normal
  } catch (e) {
    alert("Couldn't launch Steam:\n" + e.message);
  } finally {
    setTimeout(() => tile && tile.classList.remove("busy"), 800);
  }
}

const startdlg = document.getElementById("startdlg");
function steamStartingNotice() {
  try { if (localStorage.getItem("modmium-hide-steam-start") === "1") return; } catch {}
  startdlg.showModal();
}
startdlg.addEventListener("close", () => {
  try { if (f("start-hide").checked) localStorage.setItem("modmium-hide-steam-start", "1"); } catch {}
});

// ---- upload a binary / folder ----
const updlg = document.getElementById("updlg");
let upUid = null, upFiles = [], upWineTimer = null, upDone = false;

document.getElementById("upload").addEventListener("click", () => {
  upUid = null; upFiles = []; upDone = false;
  ["u-name"].forEach(i => f(i).value = "");
  f("u-file").value = ""; f("u-dir").value = "";
  for (const id of ["u-chosen", "u-progress", "u-exewrap", "u-wine", "u-log", "u-error"]) f(id).hidden = true;
  f("u-bar").value = 0; f("u-exe").innerHTML = ""; f("u-log").textContent = "";
  f("u-add").disabled = true;
  clearInterval(upWineTimer); upWineTimer = null;
  updlg.showModal();
});

f("u-file").addEventListener("change", e => startUpload([...e.target.files].map(file => ({ file, rel: file.name }))));
f("u-dir").addEventListener("change", e => startUpload([...e.target.files].map(file => ({ file, rel: file.webkitRelativePath || file.name }))));

async function startUpload(items) {
  if (!items.length) return;
  if (upUid) api("/api/upload/" + upUid + "/cancel", { method: "POST", body: "{}" });
  upUid = null;
  if (!f("u-name").value.trim() && items.length === 1) f("u-name").value = items[0].rel.replace(/\.[^.]+$/, "");
  upFiles = items;
  for (const id of ["u-error", "u-wine", "u-log", "u-exewrap"]) f(id).hidden = true; // reset from a prior pick
  f("u-chosen").hidden = false; f("u-chosen").textContent = items.length === 1 ? items[0].rel : items.length + " files";
  f("u-progress").hidden = false; f("u-add").disabled = true;
  try {
    upUid = (await (await api("/api/upload", { method: "POST", body: "{}" })).json()).uid;
    for (let i = 0; i < items.length; i++) {
      f("u-status").textContent = `Uploading ${i + 1} of ${items.length}…`;
      const r = await fetch("/api/upload/" + upUid, { method: "PUT",
        headers: { "X-Modmium-Token": TOKEN, "X-Rel": encodeURIComponent(items[i].rel) }, body: items[i].file });
      if (!r.ok) throw new Error(await r.text());
      f("u-bar").value = Math.round(((i + 1) / items.length) * 100);
    }
    f("u-status").textContent = "Uploaded.";
  } catch (err) { return showUpErr("upload failed: " + err.message); }
  if (items.length === 1) { f("u-add").disabled = false; return; }
  const sel = f("u-exe"); sel.innerHTML = "";
  for (const it of items) sel.insertAdjacentHTML("beforeend", `<option value="${esc(it.rel)}">${esc(it.rel)}</option>`);
  f("u-exewrap").hidden = false; f("u-add").disabled = false;
}

f("u-add").addEventListener("click", finishUpload);

async function finishUpload() {
  if (!upUid) return;
  const exe = upFiles.length === 1 ? upFiles[0].rel : f("u-exe").value;
  f("u-add").disabled = true; f("u-error").hidden = true;
  let r;
  try { r = await (await api("/api/upload/" + upUid + "/finish", { method: "POST", body: JSON.stringify({ name: f("u-name").value.trim(), exe }) })).json(); }
  catch (e) { return showUpErr("couldn't add: " + e.message); }
  if (r.needWine) { f("u-wine").hidden = false; f("u-add").disabled = false; return; }
  if (r.error) return showUpErr(r.error);
  if (r.app) { upDone = true; await load(); updlg.close(); }
}

f("u-winebtn").addEventListener("click", async () => {
  f("u-winebtn").disabled = true; f("u-log").hidden = false; f("u-log").textContent = "starting…";
  await api("/api/wine/install", { method: "POST", body: "{}" });
  upWineTimer = setInterval(async () => {
    let s; try { s = await (await api("/api/wine")).json(); } catch { return; }
    f("u-log").textContent = s.log || "installing…"; f("u-log").scrollTop = f("u-log").scrollHeight;
    if (!s.installing) {
      clearInterval(upWineTimer); upWineTimer = null; f("u-winebtn").disabled = false;
      if (s.installed) { f("u-wine").hidden = true; f("u-log").hidden = true; finishUpload(); }
      else showUpErr("Wine install failed — see the log above.");
    }
  }, 2000);
});

function showUpErr(msg) { f("u-error").textContent = msg; f("u-error").hidden = false; f("u-add").disabled = false; f("u-progress").hidden = true; }
updlg.addEventListener("close", () => {
  clearInterval(upWineTimer); upWineTimer = null;
  if (upUid && !upDone) api("/api/upload/" + upUid + "/cancel", { method: "POST", body: "{}"  });
  upUid = null; upDone = false;
});

async function persist() {
  apps = await (await api("/api/apps", { method: "POST", body: JSON.stringify(apps) })).json();
  render();
}

async function load() {
  try { apps = await (await api("/api/apps")).json(); } catch { apps = []; }
  render();
  poll();
}

function esc(s) { return s.replace(/[&<>"']/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c])); }

if ("serviceWorker" in navigator) navigator.serviceWorker.register("/sw.js").catch(() => {});
load();
setInterval(poll, 2500);
