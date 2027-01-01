#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""MATHS's site (GitHub Pages), from this repository and a release package:

  index.html, fonts/, img/        the front page (site/), {{VERSION}} and {{PKG}} filled in
  manual/index.html, manual/img/  the user guide (docs/MANUAL.md, rendered by fm1-base's tools/manual_html.py)
  emu/                            the freshly built browser emulator (build/emu), restyled
  install/index.html              fm1-base's web installer (web/installer.html), as tools/make_site.py makes it
  firmware/                       the package, m-bootloader (MIT) and the licence texts that ship with the firmware

  python3 tools/site.py FM1_BASE build/maths-X.Y.fwsc X.Y OUT_DIR

fm1-base's own tools/make_site.py does much the same with Emscripten's emulator build; this one takes the emulator
built into emu/ (by tools/emcc-zig, no Emscripten needed) and keeps MATHS's own front page."""
import hashlib
import json
import re
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

APP = Path(__file__).resolve().parents[1]

# the manual's and the installer's pages in the firmware's look: its screen's black, three greys, the theme's two
# accents (the one picked on the front page), its face (Barlow Semi Condensed)
DARK = """<style>
@font-face { font-family: "Barlow SC"; src: url(../fonts/BarlowSemiCondensed-Medium.ttf); font-weight: 400 500; }
@font-face { font-family: "Barlow SC"; src: url(../fonts/BarlowSemiCondensed-Bold.ttf); font-weight: 600 700; }
:root { --paper: #000; --sheet: #111116; --rule: #222228; --ink: #f4f4f8; --muted: #9c9ca6;
  --hot: rgb(64,168,232); --hot-t: #10202c; --hot-ink: rgb(168,226,255); --cool: rgb(64,168,232); --cool-t: #0c1820;
  color-scheme: dark; }
body { font-family: "Barlow SC", "Barlow Semi Condensed", system-ui, sans-serif; font-weight: 500; color: #c8c8d0; }
h1, h2, h3, strong, th { color: var(--ink); }
h2 { border-top-color: var(--rule); }
img { max-width: 100%; height: auto; }
main img { width: 300px; margin: 4px 8px 4px 0; border: 2px solid var(--rule); }
th { border-bottom-color: var(--rule); }
a { color: var(--hot-ink); }
</style>
<script>
try { const T = {Glacier:["64,168,232","168,226,255"],Ember:["232,128,32","255,196,96"],Moss:["88,196,108","176,248,184"],
  Rose:["228,88,132","255,168,196"],Violet:["148,112,240","208,184,255"],Sunset:["240,100,64","255,208,128"],
  Lagoon:["40,168,168","128,236,220"],Gold:["204,164,40","255,228,128"],Mono:["184,184,192","244,244,248"]}[(localStorage.getItem("manifold-theme") || "Sunset")];
  if (T) { const r = document.documentElement.style; r.setProperty("--hot", `rgb(${T[0]})`); r.setProperty("--cool", `rgb(${T[0]})`);
    r.setProperty("--hot-ink", `rgb(${T[1]})`); } } catch (e) {}
</script>
"""


# the installer's own variables (web/installer.html), the same look
DARK_INSTALL = """<style>
@font-face { font-family: "Barlow SC"; src: url(../fonts/BarlowSemiCondensed-Medium.ttf); font-weight: 400 500; }
@font-face { font-family: "Barlow SC"; src: url(../fonts/BarlowSemiCondensed-Bold.ttf); font-weight: 600 700; }
:root, :root[data-theme], :root:not([data-theme="light"]) { --bg: #000; --fg: #f4f4f8; --dim: #9c9ca6;
  --accent: rgb(64,168,232); --on-accent: #000; --bad: #ff8a73; --focus: rgb(168,226,255); color-scheme: dark; }
body { font-family: "Barlow SC", "Barlow Semi Condensed", system-ui, sans-serif; font-weight: 500; }
button { border-radius: 2px; font-weight: 700; }
</style>
<script>
try { const T = {Glacier:"64,168,232",Ember:"232,128,32",Moss:"88,196,108",Rose:"228,88,132",Violet:"148,112,240",
  Sunset:"240,100,64",Lagoon:"40,168,168",Gold:"204,164,40",Mono:"184,184,192"}[(localStorage.getItem("manifold-theme") || "Sunset")];
  if (T) document.documentElement.style.setProperty("--accent", `rgb(${T})`); } catch (e) {}
</script>
"""


# the emulator's page (fm1-base web/emu/index.html): the same black and accents, the device drawn as it is
DARK_EMU = """<style>
@font-face { font-family: "Barlow SC"; src: url(../fonts/BarlowSemiCondensed-Medium.ttf); font-weight: 400 500; }
@font-face { font-family: "Barlow SC"; src: url(../fonts/BarlowSemiCondensed-Bold.ttf); font-weight: 600 700; }
:root, :root[data-theme], :root:not([data-theme="light"]) { --ground: #000; --ink: #f4f4f8; --muted: #9c9ca6;
  --rule: #222228; --accent: rgb(64,168,232); --teal: rgb(168,226,255); --card: #111116; --focus: rgb(168,226,255);
  color-scheme: dark; }
body { font-family: "Barlow SC", "Barlow Semi Condensed", system-ui, sans-serif; }
.start button { background: var(--accent); color: #000; border-radius: 2px; font-weight: 700; }
</style>
<script>
try { const T = {Glacier:["64,168,232","168,226,255"],Ember:["232,128,32","255,196,96"],Moss:["88,196,108","176,248,184"],
  Rose:["228,88,132","255,168,196"],Violet:["148,112,240","208,184,255"],Sunset:["240,100,64","255,208,128"],
  Lagoon:["40,168,168","128,236,220"],Gold:["204,164,40","255,228,128"],Mono:["184,184,192","244,244,248"]}[(localStorage.getItem("manifold-theme") || "Sunset")];
  if (T) { const r = document.documentElement.style; r.setProperty("--accent", `rgb(${T[0]})`); r.setProperty("--teal", `rgb(${T[1]})`); } } catch (e) {}
</script>
"""



def remove_external_information_links(html):
    # Unwrap external informational links; retain the installer's stock-firmware link.
    pattern = re.compile(r"(?is)(<a\b[^>]*>)(.*?)(</a\s*>)")

    def keep_or_unwrap(match):
        opening = match.group(1)
        if re.search(r"\bid\s*=\s*[\"']stocklink[\"']", opening, re.I):
            return match.group(0)
        href = re.search(r"\bhref\s*=\s*[\"']https?://[^\"']*[\"']", opening, re.I)
        if href:
            return match.group(2)
        return match.group(0)

    return pattern.sub(keep_or_unwrap, html)

# The generated backup page has its own body background rule. Keep all
# existing MATHS styling, but force the page canvas itself to black.
DARK_BACKUP = DARK + """<style>
html, body { background: #000 !important; background-color: #000 !important; }
</style>
"""



def restyle(path, css=DARK):
    html = path.read_text(encoding="utf-8")
    html = remove_external_information_links(html)
    # The upstream emulator and backup pages include Google Fonts links.
    # These pages already receive the locally bundled Barlow SC faces below,
    # so remove the remote links (including preconnect hints) for true offline use.
    html = re.sub(
        r"(?is)<link\b(?=[^>]*\bhref\s*=\s*[\"']https?://fonts\.(?:googleapis|gstatic)\.com(?:/|[\"']))[^>]*>\s*",
        "",
        html,
    )
    html = re.sub(
        r"(?is)@import\s+(?:url\(\s*)?[\"']?https?://fonts\.(?:googleapis|gstatic)\.com(?:/|[\"'])[^;]*;",
        "",
        html,
    )
    if "</head>" not in html:
        raise SystemExit(f"{path}: no </head>")
    path.write_text(html.replace("</head>", css + "</head>", 1), encoding="utf-8")



def write_offline_files(out):
    """Add a Windows localhost launcher and a self-contained offline ZIP."""
    launcher = r"""@echo off
setlocal
cd /d "%~dp0"

rem Find Python in the per-user installation folder first.
set "PYTHON_EXE="
if defined LOCALAPPDATA (
  for /d %%D in ("%LOCALAPPDATA%\Programs\Python\Python*") do (
    if not defined PYTHON_EXE if exist "%%~fD\python.exe" set "PYTHON_EXE=%%~fD\python.exe"
  )
)
if not defined PYTHON_EXE if exist "%ProgramFiles%\Python38-32\python.exe" set "PYTHON_EXE=%ProgramFiles%\Python38-32\python.exe"
if not defined PYTHON_EXE if exist "%ProgramFiles(x86)%\Python38-32\python.exe" set "PYTHON_EXE=%ProgramFiles(x86)%\Python38-32\python.exe"
if not defined PYTHON_EXE (
  for /f "delims=" %%P in ('where python.exe 2^>nul') do if not defined PYTHON_EXE set "PYTHON_EXE=%%P"
)
if not defined PYTHON_EXE (
  echo Python 3 was not found. Checked common installation folders and PATH.
  pause
  exit /b 1
)

"%PYTHON_EXE%" --version
if errorlevel 1 (
  echo Python could not be started:
  echo "%PYTHON_EXE%"
  pause
  exit /b 1
)

rem Start Python directly in its own console. Avoid nested CMD quoting.
start "MATHS Offline Toolset Server" "%PYTHON_EXE%" -m http.server 8765 --bind 127.0.0.1

rem Wait briefly using ping; timeout.exe is absent on some older setups.
ping 127.0.0.1 -n 3 >nul

rem Prefer Chrome by its normal per-user or machine-wide install path.
set "CHROME_EXE="
if defined LOCALAPPDATA if exist "%LOCALAPPDATA%\Google\Chrome\Application\chrome.exe" set "CHROME_EXE=%LOCALAPPDATA%\Google\Chrome\Application\chrome.exe"
if not defined CHROME_EXE if exist "%ProgramFiles%\Google\Chrome\Application\chrome.exe" set "CHROME_EXE=%ProgramFiles%\Google\Chrome\Application\chrome.exe"
if not defined CHROME_EXE if exist "%ProgramFiles(x86)%\Google\Chrome\Application\chrome.exe" set "CHROME_EXE=%ProgramFiles(x86)%\Google\Chrome\Application\chrome.exe"

if defined CHROME_EXE (
  start "" "%CHROME_EXE%" "http://127.0.0.1:8765/"
) else (
  rem Last resort: use the Windows default HTTP handler.
  start "" "http://127.0.0.1:8765/"
)
"""
    readme = """MATHS OFFLINE TOOLSET
=====================

1. Extract this folder completely (do not run the tools from inside the ZIP).
2. Double-click START-OFFLINE.bat.
3. Your browser opens http://127.0.0.1:8765/.
4. Keep the black server window open while using the tools.
5. Close that server window when finished.

REQUIREMENTS
- Windows 8.1 or later.
- Python 3 installed (the launcher checks common per-user locations and PATH).
- A current Chrome or Edge browser for USB/Web MIDI and firmware installation.
- The FM-1 must be connected by USB for updater and patch backup/restore.

The site, emulator, fonts, manual, installer, firmware package and backup page
are included locally. An internet connection is not required after extraction.
The local server is bound to 127.0.0.1 and is not exposed to the network.

If port 8765 is already in use, close the other local server and run the
launcher again.
"""
    with (out / "START-OFFLINE.bat").open("w", encoding="utf-8", newline="") as f:
        f.write(launcher.replace(chr(10), chr(13) + chr(10)))
    with (out / "OFFLINE-README.txt").open("w", encoding="utf-8", newline="") as f:
        f.write(readme.replace(chr(10), chr(13) + chr(10)))

    downloads = out / "downloads"
    downloads.mkdir(parents=True, exist_ok=True)
    archive = downloads / "maths-offline-toolset.zip"
    with zipfile.ZipFile(str(archive), "w", zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for path in sorted(out.rglob("*")):
            if path.is_file() and path.resolve() != archive.resolve():
                zf.write(str(path), path.relative_to(out).as_posix())
    if not archive.is_file() or archive.stat().st_size == 0:
        raise SystemExit("offline ZIP was not created")


def main(base, pkg, version, out):
    base, pkg, out = Path(base).resolve(), Path(pkg).resolve(), Path(out).resolve()
    sys.path.insert(0, str(base / "tools"))
    import make_site as ms                                  # fm1-base: its helpers, the same installer
    conf = ms.read_conf(APP / "fm1.toml")
    raw = pkg.read_bytes()
    product = ms.product_of(raw)
    if not re.fullmatch(re.escape(conf.get("id_prefix", "FM-1_0")) + r"\d{6}", product):
        raise SystemExit(f"{pkg}: identity {product!r}: make a release build (tools/build.py APP --release X.Y)")
    name = f"{conf['name'].lower()}-{re.sub(r'[^A-Za-z0-9.-]', '-', version)}.fwsc"
    repo = conf.get("repo", "")
    if out.exists():
        shutil.rmtree(out)
    shutil.copytree(APP / "site", out)
    html = (out / "index.html").read_text(encoding="utf-8")
    for k, v in (("VERSION", version), ("PKG", name), ("REPO", repo)):
        html = html.replace("{{" + k + "}}", v)
    (out / "index.html").write_text(html, encoding="utf-8")
    # the firmware, m-bootloader, the licence texts
    fw = out / "firmware"
    fw.mkdir()
    shutil.copy(pkg, fw / name)
    boot = base / "web" / "m-bootloader" / f"fm1-uboot-{ms.MBOOT_VERSION}.fwsc"
    boot_name = f"m-bootloader-{ms.MBOOT_VERSION}.fwsc"
    shutil.copy(boot, fw / boot_name)
    shutil.copy(base / "web" / "m-bootloader" / "LICENSE", fw / "m-bootloader-LICENSE.txt")
    shutil.copy(base / "LICENSE", fw / "MPL-2.0.txt")
    for lic in sorted((base / "LICENSES").glob("*.txt")):
        shutil.copy(lic, fw / lic.name)
    # the installer, filled as make_site.py fills it
    page = (base / "web" / "installer.html").read_text(encoding="utf-8")
    lib = "\n".join(ms.strip_module((base / "web" / f).read_text(encoding="utf-8"))
                    for f in ("fm1ports.js", "fm1pkg.js", "fm1ota.js"))
    meta = json.dumps({"version": version, "product": product, "pkg": "../firmware/" + name,
                       "backup": bool(conf.get("backup")), "res": None,
                       "boot": {"pkg": "../firmware/" + boot_name, "version": ms.MBOOT_VERSION,
                                "sha256": hashlib.sha256(boot.read_bytes()).hexdigest()}})
    credits = conf.get("credits", "")
    for key, val in (("RES", conf.get("resources_what", "{{NAME}}'s data")),
                     ("RES_JA", conf.get("resources_what_ja", "{{NAME}} のデータ")),
                     ("NAME", conf["name"]), ("REPO", repo), ("REPO_SHORT", re.sub(r"^https?://", "", repo)),
                     ("LICENSE", conf.get("licence", "MPL-2.0")), ("CREDITS", " " + credits if credits else "")):
        page = page.replace("{{" + key + "}}", val)
    (out / "install").mkdir()
    (out / "install" / "index.html").write_text(page.replace("/*LIB*/", lib).replace("/*META*/", meta)
                                                .replace("/*APP*/", "null"), encoding="utf-8")
    # the manual
    (out / "manual").mkdir()
    subprocess.run([sys.executable, str(base / "tools" / "manual_html.py"), str(APP / "docs" / "MANUAL.md"),
                    str(out / "manual" / "index.html"), "--name", conf["name"], "--repo", repo,
                    "--tagline", conf.get("tagline", "")], check=True, capture_output=True)
    shutil.copytree(APP / "docs" / "img", out / "manual" / "img")
    restyle(out / "manual" / "index.html")
    restyle(out / "install" / "index.html", DARK_INSTALL)
    # The browser emulator is built in this workflow from the pinned fm1-base
    # source. Never fall back to the repository's possibly stale emu/ directory.
    emu_src = APP / "build" / "emu"
    for required in ("app.wasm", "index.html", "worklet.js"):
        if not (emu_src / required).is_file() or (emu_src / required).stat().st_size == 0:
            raise SystemExit(f"{emu_src}: missing or empty required emulator file {required}")
    shutil.copytree(emu_src, out / "emu", ignore=shutil.ignore_patterns("README.md", "*.o"))
    restyle(out / "emu" / "index.html", DARK_EMU)

    # Use fm1-base's own page generator: it fills the USB-MIDI backup UI from
    # APP_BACKUP_* in app.h and the backup settings in fm1.toml.
    if not conf.get("backup"):
        raise SystemExit("fm1.toml must set backup = true to generate backup/index.html")
    generated = ms.tool_pages(APP, conf)
    if "backup/index.html" not in generated:
        raise SystemExit("fm1-base did not generate backup/index.html")
    for rel, content in generated.items():
        page = out / rel
        page.parent.mkdir(parents=True, exist_ok=True)
        page.write_text(content, encoding="utf-8")
        if rel == "backup/index.html":
            restyle(page, DARK_BACKUP)

    (out / ".nojekyll").write_text("")
    write_offline_files(out)
    print(f"site: {out}: emulator, backup/, manual/, install/, firmware/{name} ({len(raw)} B)")


if __name__ == "__main__":
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    main(*sys.argv[1:5])
