#!/usr/bin/env python3
# written by fd21d69f9adc05e461ac
# modmium-launcherd - localhost daemon behind the Modmium launcher PWA. serves the launcher and runs
# the user's configured apps (as root). reachable only from 127.0.0.1, only with the token embedded
# in the served page, and it only runs commands stored in apps.json - never one from a request - so a
# stray web page can't drive it.
import http.server, json, os, re, secrets, shlex, shutil, signal, socketserver, subprocess, sys, threading, urllib.parse

DIR = os.environ.get("MODMIUM_LAUNCHER_DIR", "/usr/local/.modmium-launcher")
HERE = os.path.dirname(os.path.abspath(__file__))
WEB = os.path.abspath(os.environ.get("MODMIUM_LAUNCHER_WEB", os.path.join(HERE, "web")))
PORT = int(os.environ.get("MODMIUM_LAUNCHER_PORT", "7373"))
APPS = os.path.join(DIR, "apps.json")
TOKF = os.path.join(DIR, "token")
LOGDIR = os.path.join(DIR, "logs") # per-app launch logs, cleared on each launch
ROOTS = os.path.join(DIR, "roots") # nix GC roots, so added packages aren't garbage-collected
ICONS = os.path.join(DIR, "icons") # icons copied out of packages, served at /icons/<id>
UPLOADS = os.path.join(DIR, "apps") # uploaded binaries / folders, one subdir per app
NIX_SH = "/usr/bin/.nix-install.sh"
NIX_MARKER = "/usr/local/.nix_install_done"
NIX_LOG = os.path.join(DIR, "nix-install.log")
BUILD_LOG = os.path.join(DIR, "build.log")
WINE_SH = os.path.join(HERE, "install-wine.sh")
WINE_MARK = "/usr/local/.markers/wineGui" # modmium's marker, set after a successful wine setup
WINE_LOG = os.path.join(DIR, "wine-install.log")
STEAM_SH = os.path.join(HERE, "install-steam.sh")
STEAM_MARK = "/usr/local/.markers/steam" # set after a successful steam setup
STEAM_LOG = os.path.join(DIR, "steam-install.log")
STEAM_ID = "__steam__" # reserved running-id + log name for the Steam client
STEAM_HOME = "/usr/local/steam-home" # the Steam client, all installed games and save data
HOSTS = {f"localhost:{PORT}", f"127.0.0.1:{PORT}"}
MIME = {".html": "text/html", ".js": "text/javascript", ".css": "text/css",
  ".webmanifest": "application/manifest+json", ".png": "image/png", ".svg": "image/svg+xml"}

for d in (DIR, ROOTS, ICONS, LOGDIR, UPLOADS, "/usr/local/tmp"):
  os.makedirs(d, exist_ok=True)
if os.path.exists(TOKF):
  TOKEN = open(TOKF).read().strip()
else:
  TOKEN = secrets.token_urlsafe(32)
  open(TOKF, "w").write(TOKEN); os.chmod(TOKF, 0o600)

running = {} # app id -> Popen of the launched process (session leader); poll() reaps on exit
nix_proc = None # Popen of the nix installer, while it runs
wine_proc = None # Popen of the wine installer, while it runs
steam_proc = None # Popen of the steam installer, while it runs
apps_lock = threading.Lock()                                   # guards apps.json
add_state = {"busy": False, "attr": "", "error": "", "done": False}  # nixpkgs build in progress

def load():
  try: return json.load(open(APPS))
  except Exception: return []

def save(apps):
  json.dump(apps, open(APPS + ".tmp", "w"), indent=2)
  os.replace(APPS + ".tmp", APPS)

def clean(apps): # normalise app entries. a command is semantic fields (target/fhs/args/wrapper/env),
  out = [] # not a pre-baked argv; old entries that still carry an "exec" list are kept as-is.
  for a in apps if isinstance(apps, list) else []:
    if not isinstance(a, dict): continue
    e = {"id": str(a.get("id") or secrets.token_hex(4)),
         "name": str(a.get("name") or "App")[:64]}
    iu = a.get("iconUrl") # daemon-set only; trust just /icons/ paths
    if isinstance(iu, str) and iu.startswith("/icons/"): e["iconUrl"] = iu
    target = a.get("target")
    if isinstance(target, str) and target.strip():
      e.update(target=target.strip(), fhs=bool(a.get("fhs")),
        args=str(a.get("args") or ""), wrapper=str(a.get("wrapper") or ""),
        env=[s for s in a.get("env", []) if isinstance(s, str) and "=" in s][:50])
      gr = a.get("gcRoot") # nixpkgs apps carry their GC root, so uninstall can drop it
      if isinstance(gr, str) and gr: e["gcRoot"] = gr
      out.append(e)
    elif isinstance(a.get("exec"), list) and a["exec"] and all(isinstance(x, str) and x for x in a["exec"]):
      e["exec"] = a["exec"]; out.append(e)
  return out

def appArgv(a): # wl [--fhs] [wrapper…] target [args…] (falls back to a legacy exec list)
  if a.get("target"):
    argv = ["wl"]
    if a.get("fhs"): argv.append("--fhs")
    argv += shlex.split(a.get("wrapper", ""))
    return argv + [a["target"]] + shlex.split(a.get("args", ""))
  return a["exec"]

def appEnv(a): # base launch env plus the app's KEY=VALUE lines
  e = launchEnv()
  for kv in a.get("env", []):
    k, _, v = kv.partition("="); e[k] = v
  return e

def runningIds(): # poll() reaps any that have exited
  return [i for i, p in running.items() if p.poll() is None]

def launchEnv(): # a complete base env (we may be started by Upstart with almost nothing set)
  e = dict(os.environ)
  e["HOME"] = "/root"
  e["USER"] = e["LOGNAME"] = "root"
  e["TMPDIR"] = "/usr/local/tmp" # /tmp is noexec on ChromeOS; Electron dlopen()s native modules from TMPDIR
  e["PATH"] = "/run/current-system/sw/bin:/nix/var/nix/profiles/default/bin:/root/.nix-profile/bin:" \
    + e.get("PATH", "/usr/local/bin:/usr/bin:/bin")
  return e

def nixInstalled():  # the installer's marker, or a real nix/nix-build in any usual location
  if os.path.exists(NIX_MARKER): return True

def nixInstalling():
  return nix_proc is not None and nix_proc.poll() is None

def wineInstalled():
  return os.path.exists(WINE_MARK)

def wineInstalling():
  return wine_proc is not None and wine_proc.poll() is None

def steamInstalled():
  return os.path.exists(STEAM_MARK)

def steamInstalling():
  return steam_proc is not None and steam_proc.poll() is None

def steamUninstall(): # remove Steam entirely: stop it, drop the marker, helper symlinks, GC roots,
  p = running.get(STEAM_ID) # icon and log, and the whole steam-home (client, games, saves)
  if p and p.poll() is None:
    try: os.killpg(os.getpgid(p.pid), signal.SIGTERM)
    except Exception: pass
    try: p.wait(timeout=5) # let it exit before deleting its home out from under it
    except Exception: pass
  running.pop(STEAM_ID, None)
  gone = [STEAM_MARK] + ["/usr/bin/" + s for s in
    ("steam-launch", "steam-patch-bwrap", "steam-set-compat", "steam-wine-daemon")] \
      + ["/usr/local/.nixroots/" + r for r in
        ("pkgsi686Linux.mesa", "pkgsCross.mingwW64.stdenv.cc", "pkgsCross.mingw32.stdenv.cc")] \
          + [os.path.join(ICONS, STEAM_ID + e) for e in (".png", ".svg")] \
          + [os.path.join(LOGDIR, STEAM_ID + ".log")]
  for f in gone:
    try: os.remove(f)
    except OSError: pass
  shutil.rmtree(STEAM_HOME, ignore_errors=True)
  return "Steam uninstalled. Removed " + STEAM_HOME + " (the Steam client, all installed games and save data)."

def safeRel(rel): # a user/browser-supplied relative path -> a safe path under an upload dir
  rel = urllib.parse.unquote(rel).replace("\\", "/")
  parts = [p for p in rel.split("/") if p not in ("", ".")]
  if not parts or any(p == ".." for p in parts):
    return None
  return "/".join(parts)

def tail(path, n=4000):
  try:
    with open(path, "rb") as f:
      f.seek(0, 2); f.seek(max(0, f.tell() - n))
      return f.read().decode(errors="replace")
  except Exception:
    return ""

def buildEnv(): # nix needs root's channels (HOME=/root, already set by launch_env) and nix on PATH; allow unfree
  e = launchEnv(); e["NIXPKGS_ALLOW_UNFREE"] = "1"
  return e

def desktopEntry(out): # first .desktop under the package; returns its [Desktop Entry] fields
  appdir = os.path.join(out, "share", "applications")
  for name in sorted(os.listdir(appdir)) if os.path.isdir(appdir) else []:
    if not name.endswith(".desktop"): continue
    fields, in_entry = {}, False
    for line in open(os.path.join(appdir, name), errors="replace"):
      line = line.strip()
      if line.startswith("["):
        in_entry = line == "[Desktop Entry]"
      elif in_entry and "=" in line and not line.startswith("#"):
        k, v = line.split("=", 1); fields.setdefault(k, v)
    if fields.get("Exec") and fields.get("NoDisplay", "").lower() != "true":
      return fields
  return None

def execArgv(exec_line): # a .desktop Exec= to an argv, dropping field codes like %U %f %i
  argv = shlex.split(re.sub(r"%[fFuUdDnNickvm]", "", exec_line).replace("%%", "%"))
  return [a for a in argv if a]

def findIcon(out, icon): # resolve a .desktop Icon= (name or path) to a png/svg inside the package
  if not icon: return None
  if os.path.isabs(icon):
    return icon if os.path.exists(icon) else None
  hic = os.path.join(out, "share", "icons", "hicolor")
  for size in ("512x512", "256x256", "128x128", "scalable", "64x64", "48x48"):
    for ext in (".png", ".svg"):
      p = os.path.join(hic, size, "apps", icon + ext)
      if os.path.exists(p): return p
  for ext in (".png", ".svg"):
    p = os.path.join(out, "share", "pixmaps", icon + ext)
    if os.path.exists(p): return p
  return None

def appFromStore(out, attr, name): # build an apps.json entry from a built package
  appid = secrets.token_hex(4)
  de = desktopEntry(out)
  if de:
    argv = execArgv(de["Exec"])
    if argv and not argv[0].startswith("/"): # a bare "equibop" -> the package's bin/equibop
      cand = os.path.join(out, "bin", argv[0])
      if os.path.exists(cand): argv[0] = cand
    label = name or de.get("Name") or attr
    iconsrc = findIcon(out, de.get("Icon", ""))
  else:                                   # no .desktop: fall back to a binary in bin/
    bindir = os.path.join(out, "bin")
    bins = sorted(os.listdir(bindir)) if os.path.isdir(bindir) else []
    pick = attr if attr in bins else (bins[0] if bins else None)
    if not pick: raise Exception("package has no .desktop entry and no executable in bin/")
    argv = [os.path.join(bindir, pick)]; label = name or attr; iconsrc = None
  entry = {"id": appid, "name": str(label)[:64], "target": argv[0], "fhs": False,
           "args": " ".join(shlex.quote(x) for x in argv[1:]), "wrapper": "", "env": []}
  if iconsrc: # copy the icon out (the GC root keeps the original anyway)
    ext = ".svg" if iconsrc.endswith(".svg") else ".png"
    shutil.copyfile(iconsrc, os.path.join(ICONS, appid + ext))
    entry["iconUrl"] = f"/icons/{appid}{ext}"
  return entry

def steamIconUrl(): # Steam's own icon from the nixpkgs steam package, copied once to /icons/__steam__.*
  for ext in (".png", ".svg"):
    if os.path.exists(os.path.join(ICONS, STEAM_ID + ext)):
      return f"/icons/{STEAM_ID}{ext}"
  if not steamInstalled(): return None
  try:
    out = subprocess.run(["nix-build", "<nixpkgs>", "-A", "steam", "--no-out-link"],
      env=buildEnv(), capture_output=True, text=True, timeout=180).stdout.strip().splitlines()
    out = out[-1] if out else ""
    src = findIcon(out, (desktopEntry(out) or {}).get("Icon", "") or "steam") if out else None
    if src:
      os.makedirs(ICONS, exist_ok=True)
      ext = ".svg" if src.endswith(".svg") else ".png"
      shutil.copyfile(src, os.path.join(ICONS, STEAM_ID + ext))
      return f"/icons/{STEAM_ID}{ext}"
  except Exception: pass
  return None

def doAdd(attr, name): # build a nixpkgs attr, add a GC root, and register it as an app (in a thread)
  add_state.update(busy=True, attr=attr, error="", done=False)
  try:
    if not re.fullmatch(r"[A-Za-z0-9_.\-]+", attr):
      raise Exception("invalid attribute name")
    root = os.path.join(ROOTS, attr.replace(".", "_"))
    with open(BUILD_LOG, "w") as log:
      r = subprocess.run(["nix-build", "<nixpkgs>", "-A", attr, "-o", root],
                         stdout=log, stderr=subprocess.STDOUT, env=buildEnv())
    if r.returncode != 0:
      raise Exception("nix-build failed - see build log")
    entry = appFromStore(os.path.realpath(root), attr, name)
    entry["gcRoot"] = root # remembered so uninstall can drop the GC root
    with apps_lock:
      save(clean(load() + [entry]))
    add_state.update(done=True)
  except Exception as e:
    add_state.update(error=str(e))
  finally:
    add_state.update(busy=False)

def uninstall(app): # remove whatever Modmium created for this app; the caller drops the entry
  aid = app.get("id", "")
  target = app.get("target", "") or ""
  note = "Removed from the launcher."
  root = app.get("gcRoot")
  if not (isinstance(root, str) and os.path.dirname(root) == ROOTS and os.path.lexists(root)):
    root = None
    if target.startswith("/nix/store/"): # legacy entry with no recorded root: find it
      for r in sorted(os.listdir(ROOTS)):
        rp = os.path.join(ROOTS, r); real = os.path.realpath(rp)
        if target == real or target.startswith(real + os.sep): root = rp; break
  if root: # drop the GC root, then delete the path if now unreferenced
    store = os.path.realpath(root)
    try: os.remove(root)
    except OSError: pass
    subprocess.run(["nix-store", "--delete", store], env=buildEnv(),
      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) # no-op while still referenced
    note = "Nix package uninstalled."
  elif target.startswith(UPLOADS + os.sep): # uploaded program: delete its upload directory
    updir = os.path.join(UPLOADS, target[len(UPLOADS) + 1:].split("/", 1)[0])
    if os.path.dirname(updir) == UPLOADS:
      shutil.rmtree(updir, ignore_errors=True)
      note = "Uploaded files deleted."
  iu = app.get("iconUrl", "") or "" # the icon we copied, and the log
  if iu.startswith("/icons/"):
    ic = os.path.normpath(os.path.join(ICONS, iu[len("/icons/"):]))
    if ic.startswith(ICONS + os.sep):
      try: os.remove(ic)
      except OSError: pass
  try: os.remove(os.path.join(LOGDIR, aid + ".log"))
  except OSError: pass
  return note

class Handler(http.server.BaseHTTPRequestHandler):
  def reply(self, code, body=b"", ctype="application/json"):
    if isinstance(body, str): body = body.encode()
    self.send_response(code)
    self.send_header("Content-Type", ctype)
    self.send_header("Content-Length", str(len(body)))
    self.end_headers()
    self.wfile.write(body)

  def okHost(self): return self.headers.get("Host", "") in HOSTS
  def okToken(self): return self.headers.get("X-Modmium-Token", "") == TOKEN

  def do_GET(self):
    if not self.okHost(): return self.reply(403, "forbidden", "text/plain")
    path = urllib.parse.urlparse(self.path).path
    if path in ("/", "/index.html"):
      try:
        html = open(os.path.join(WEB, "index.html")).read().replace("__TOKEN__", TOKEN)
      except Exception:
        return self.reply(500, "launcher page missing", "text/plain")
      return self.reply(200, html, "text/html")
    if path.startswith("/api/"):
      if not self.okToken(): return self.reply(403, "forbidden", "text/plain")
      if path == "/api/apps":
        return self.reply(200, json.dumps(load()))
      if path == "/api/status":
        return self.reply(200, json.dumps({
          "running": runningIds(),
          "nix_installed": nixInstalled(),
          "nix_installing": nixInstalling(),
          "steam_installed": steamInstalled(),
          "steam_installing": steamInstalling(),
          "steam_icon": steamIconUrl()}))
      if path == "/api/steam":
        return self.reply(200, json.dumps({"installed": steamInstalled(),
          "installing": steamInstalling(),
          "icon": steamIconUrl(), "log": tail(STEAM_LOG)}))
      if path == "/api/nix/log":
        return self.reply(200, json.dumps({"log": tail(NIX_LOG), "installing": nixInstalling(),
          "installed": nixInstalled()}))
      if path == "/api/nix/add":
        return self.reply(200, json.dumps({**add_state, "log": tail(BUILD_LOG)}))
      if path == "/api/wine":
        return self.reply(200, json.dumps({"installed": wineInstalled(),
          "installing": wineInstalling(), "log": tail(WINE_LOG)}))
      if path == "/api/logs": # apps that have a log, with running state
        run = set(runningIds())
        items = [{"id": a["id"], "name": a["name"], "running": a["id"] in run}
          for a in load() if os.path.isfile(os.path.join(LOGDIR, a["id"] + ".log"))]
        if os.path.isfile(os.path.join(LOGDIR, STEAM_ID + ".log")):   # the Steam client's own log
          items.insert(0, {"id": STEAM_ID, "name": "Steam", "running": STEAM_ID in run})
        return self.reply(200, json.dumps(items))
      if path.startswith("/api/logs/"): # one app's log
        aid = path[len("/api/logs/"):]
        lp = os.path.normpath(os.path.join(LOGDIR, aid + ".log"))
        if re.fullmatch(r"[A-Za-z0-9_-]+", aid) and lp.startswith(LOGDIR + os.sep) and os.path.isfile(lp):
          return self.reply(200, json.dumps({"log": tail(lp, 40000)}))
        return self.reply(404, "not found", "text/plain")
      return self.reply(404, "not found", "text/plain")
    if path.startswith("/icons/"):
      fp = os.path.normpath(os.path.join(ICONS, path[len("/icons/"):]))
      if (fp.startswith(ICONS + os.sep)) and os.path.isfile(fp):
        return self.reply(200, open(fp, "rb").read(), MIME.get(os.path.splitext(fp)[1], "application/octet-stream"))
      return self.reply(404, "not found", "text/plain")
    fp = os.path.normpath(os.path.join(WEB, path.lstrip("/")))
    if (fp == WEB or fp.startswith(WEB + os.sep)) and os.path.isfile(fp):
      return self.reply(200, open(fp, "rb").read(), MIME.get(os.path.splitext(fp)[1], "application/octet-stream"))
    return self.reply(404, "not found", "text/plain")

  def do_PUT(self): # streaming upload of one file into an upload dir: PUT /api/upload/<uid>, X-Rel header
    if not self.okHost() or not self.okToken(): return self.reply(403, "forbidden", "text/plain")
    m = re.fullmatch(r"/api/upload/([a-f0-9]+)", urllib.parse.urlparse(self.path).path)
    updir = os.path.join(UPLOADS, m.group(1)) if m else None
    if not updir or not os.path.isdir(updir): return self.reply(404, "no such upload", "text/plain")
    rel = safeRel(self.headers.get("X-Rel", "file"))
    if not rel: return self.reply(400, "bad path", "text/plain")
    dest = os.path.join(updir, rel)
    os.makedirs(os.path.dirname(dest) or updir, exist_ok=True)
    left = int(self.headers.get("Content-Length", "0") or 0)
    with open(dest, "wb") as out:
      while left > 0:
        chunk = self.rfile.read(min(1 << 20, left))
        if not chunk: break
        out.write(chunk); left -= len(chunk)
    return self.reply(200, json.dumps({"ok": True}))

  def do_POST(self):
    global nix_proc, wine_proc, steam_proc
    if not self.okHost() or not self.okToken(): return self.reply(403, "forbidden", "text/plain")
    path = urllib.parse.urlparse(self.path).path
    n = int(self.headers.get("Content-Length", "0") or 0)
    try:
      data = json.loads(self.rfile.read(n) or b"{}")
    except Exception:
      return self.reply(400, "bad json", "text/plain")

    if path == "/api/apps":
      apps = clean(data); save(apps)
      return self.reply(200, json.dumps(apps))

    if path == "/api/launch":
      app = next((a for a in load() if a["id"] == str(data.get("id", ""))), None)
      if not app: return self.reply(404, "no such app", "text/plain")
      try:
        lp = os.path.join(LOGDIR, app["id"] + ".log")          # "w" clears last run's log
        p = subprocess.Popen(appArgv(app), stdout=open(lp, "w"), stderr=subprocess.STDOUT,
          start_new_session=True, env=appEnv(app))
      except Exception as e:
        return self.reply(500, json.dumps({"error": str(e)}))
      running[app["id"]] = p
      return self.reply(200, json.dumps({"launched": app["id"]}))

    if path == "/api/kill":
      p = running.get(str(data.get("id", "")))
      if p and p.poll() is None:
        try: os.killpg(os.getpgid(p.pid), signal.SIGTERM)
        except Exception: pass
      return self.reply(200, json.dumps({"ok": True}))

    if path == "/api/uninstall":
      aid = str(data.get("id", ""))
      with apps_lock:
        apps = load()
        app = next((a for a in apps if a.get("id") == aid), None)
        if not app: return self.reply(404, json.dumps({"error": "no such app"}))
        p = running.get(aid) # stop it first if it's running
        if p and p.poll() is None:
          try: os.killpg(os.getpgid(p.pid), signal.SIGTERM)
          except Exception: pass
        note = uninstall(app)
        save([a for a in apps if a.get("id") != aid])
      running.pop(aid, None)
      return self.reply(200, json.dumps({"ok": True, "note": note}))

    if path == "/api/nix/install":
      if nixInstalled(): return self.reply(409, json.dumps({"error": "already installed"}))
      if not nixInstalling():
        nix_proc = subprocess.Popen(["bash", NIX_SH], stdout=open(NIX_LOG, "w"),
          stderr=subprocess.STDOUT, start_new_session=True, env=launchEnv())
      return self.reply(200, json.dumps({"installing": True}))

    if path == "/api/nix/add":
      attr = str(data.get("attr", "")).strip()
      if not attr: return self.reply(400, json.dumps({"error": "no attribute given"}))
      if add_state["busy"]: return self.reply(409, json.dumps({"error": "a build is already running"}))
      add_state.update(busy=True, attr=attr, error="", done=False) # set before the thread, so the first poll sees it
      open(BUILD_LOG, "w").close()
      threading.Thread(target=doAdd, args=(attr, str(data.get("name", "")).strip()), daemon=True).start()
      return self.reply(200, json.dumps({"busy": True}))

    if path == "/api/upload": # begin an upload; returns a fresh dir id
      uid = secrets.token_hex(6)
      os.makedirs(os.path.join(UPLOADS, uid), exist_ok=True)
      return self.reply(200, json.dumps({"uid": uid}))

    m = re.fullmatch(r"/api/upload/([a-f0-9]+)/finish", path)
    if m: # register an uploaded program as an app
      updir = os.path.join(UPLOADS, m.group(1))
      exe = safeRel(str(data.get("exe", "")))
      name = (str(data.get("name", "")).strip() or "App")[:64]
      if not os.path.isdir(updir) or not exe: return self.reply(400, "bad request", "text/plain")
      exepath = os.path.join(updir, exe)
      if not os.path.isfile(exepath): return self.reply(404, json.dumps({"error": "that file isn't in the upload"}))
      head = open(exepath, "rb").read(4)
      if head[:2] == b"MZ":    kind = "win"
      elif head[:4] == b"\x7fELF": kind = "elf"
      else: return self.reply(200, json.dumps({"error": "not a Linux (ELF) or Windows (.exe) program"}))
      if kind == "win" and not wineInstalled():
        return self.reply(200, json.dumps({"needWine": True}))
      subprocess.run(["chmod", "-R", "a+rX", updir]); os.chmod(exepath, 0o755)
      entry = {"id": secrets.token_hex(4), "name": name, "target": exepath, "args": "", "env": [],
        "fhs": kind == "elf", # native binaries need the FHS env
        "wrapper": "wine" if kind == "win" else ""} # .exe runs under wine (DLLs live in the wineprefix)
      with apps_lock:
        save(clean(load() + [entry]))
      return self.reply(200, json.dumps({"app": entry}))

      m = re.fullmatch(r"/api/upload/([a-f0-9]+)/cancel", path)
      if m: # discard an unfinished upload so cancelled picks don't pile up
        updir = os.path.join(UPLOADS, m.group(1))
        if os.path.dirname(updir) == UPLOADS and os.path.isdir(updir):
          shutil.rmtree(updir, ignore_errors=True)
        return self.reply(200, json.dumps({"ok": True}))

    if path == "/api/wine/install":
      if wineInstalled(): return self.reply(409, json.dumps({"error": "already installed"}))
      if not wineInstalling():
        wine_proc = subprocess.Popen(["bash", WINE_SH], stdout=open(WINE_LOG, "w"),
          stderr=subprocess.STDOUT, start_new_session=True, env=launchEnv())
      return self.reply(200, json.dumps({"installing": True}))

    if path == "/api/steam/install":
      if steamInstalled(): return self.reply(409, json.dumps({"error": "already installed"}))
      if not steamInstalling():
        steam_proc = subprocess.Popen(["bash", STEAM_SH], stdout=open(STEAM_LOG, "w"),
          stderr=subprocess.STDOUT, start_new_session=True, env=buildEnv())
      return self.reply(200, json.dumps({"installing": True}))

    if path == "/api/steam/uninstall":
      if steamInstalling(): return self.reply(409, json.dumps({"error": "install in progress"}))
      note = steamUninstall()
      return self.reply(200, json.dumps({"ok": True, "note": note}))

    if path == "/api/steam/launch":                # the Steam client runs via steam-launch (its own env, not wl)
      if not steamInstalled(): return self.reply(409, json.dumps({"error": "Steam isn't installed"}))
      p = running.get(STEAM_ID)
      if p and p.poll() is None: return self.reply(200, json.dumps({"launched": STEAM_ID}))
      try:
        lp = os.path.join(LOGDIR, STEAM_ID + ".log")
        p = subprocess.Popen(["steam-launch"], stdout=open(lp, "w"), stderr=subprocess.STDOUT,
          start_new_session=True, env=launchEnv())
      except Exception as e:
        return self.reply(500, json.dumps({"error": str(e)}))
      running[STEAM_ID] = p
      return self.reply(200, json.dumps({"launched": STEAM_ID}))

    return self.reply(404, "not found", "text/plain")

  def log_message(self, *a): pass

class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
  daemon_threads = True

if __name__ == "__main__":
  print(f"modmium-launcher: http://127.0.0.1:{PORT}  (web {WEB})", file=sys.stderr)
  Server(("127.0.0.1", PORT), Handler).serve_forever()
