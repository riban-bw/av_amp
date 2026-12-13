#!/usr/bin/env python3
"""Build the browsable documentation pages in docs/.

  docs/design.html  DESIGN.md rendered to HTML, with a contents sidebar
  docs/index.html   landing page linking the design, hardware and emulator pages
  docs/.nojekyll    serve docs/ as-is on GitHub Pages (no Jekyll processing)

Every page is self-contained and links relatively, so docs/ works from GitHub
Pages (Settings -> Pages -> main, /docs) or opened straight from disk.
Needs python-markdown (pip install markdown).
"""
import html
import os
import re
import sys

try:
    import markdown
except ImportError:
    sys.exit("make_design_doc.py needs python-markdown: pip install markdown")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DOCS = os.path.join(ROOT, "docs")
REPO = "https://github.com/riban-bw/av_amp"

CSS = """
:root{color-scheme:light dark;--bg:light-dark(#ffffff,#121417);--ink:light-dark(#16181b,#e9e9e6);--dim:light-dark(#5d636b,#9aa1a9);--rule:light-dark(#dcdcd8,#2d3137);--panel:light-dark(#f4f3f0,#1b1e23);--acc:light-dark(#cf3a10,#ff7d54);--link:light-dark(#1554c0,#7eaaff)}
*{box-sizing:border-box;min-width:0}
html{scroll-padding-top:72px}
body{margin:0;background:var(--bg);color:var(--ink);font:16px/1.6 "IBM Plex Sans",system-ui,sans-serif}
a{color:var(--link)}
a:hover{color:var(--acc)}
nav.top{position:sticky;top:0;z-index:2;display:flex;gap:4px 22px;flex-wrap:wrap;align-items:baseline;padding:14px max(4vw,16px);background:var(--bg);border-bottom:1px solid var(--rule)}
nav.top b{font-weight:600;margin-right:10px}
nav.top a{text-decoration:none;color:var(--dim)}
nav.top a[aria-current]{color:var(--ink);font-weight:600}
nav.top a:hover{color:var(--acc)}
code,pre{font-family:"IBM Plex Mono",ui-monospace,monospace;font-size:.88em}
code{background:var(--panel);padding:1px 4px;border-radius:3px}
pre{background:var(--panel);padding:14px 16px;border-radius:6px;overflow-x:auto;line-height:1.35}
pre code{background:none;padding:0;font-size:inherit}
table{border-collapse:collapse;margin:14px 0;font-size:.93em;display:block;overflow-x:auto}
th,td{border:1px solid var(--rule);padding:5px 10px;text-align:left;vertical-align:top}
th{background:var(--panel);font-weight:600}
hr{border:0;border-top:1px solid var(--rule);margin:32px 0}
"""

DESIGN_CSS = """
.layout{display:grid;grid-template-columns:minmax(200px,270px) minmax(0,1fr);gap:48px;max-width:1320px;margin:0 auto;padding:28px max(4vw,16px) 80px}
aside{position:sticky;top:72px;align-self:start;max-height:calc(100vh - 90px);overflow-y:auto;font-size:14px;line-height:1.45}
aside .toc ul{list-style:none;margin:0;padding:0}
aside .toc ul ul{padding-left:14px;margin:2px 0 6px}
aside .toc li{margin:3px 0}
aside .toc a{text-decoration:none;color:var(--dim)}
aside .toc a:hover{color:var(--acc)}
aside .toc>ul>li>a{color:var(--ink);font-weight:600}
main{max-width:900px}
main h1{font-size:clamp(30px,4vw,42px);line-height:1.1;letter-spacing:-.02em;margin:0 0 18px}
main h2{font-size:26px;margin:44px 0 12px;padding-top:8px;border-top:1px solid var(--rule)}
hr+h2{border-top:0}
main h3{font-size:19px;margin:30px 0 8px}
main h2 a.hl,main h3 a.hl{color:inherit;text-decoration:none}
@media (max-width:860px){.layout{grid-template-columns:1fr}aside{position:static;max-height:none}}
"""

INDEX_CSS = """
main{max-width:1080px;margin:0 auto;padding:clamp(28px,5vw,64px) max(4vw,16px) 80px}
h1{font-size:clamp(34px,5vw,52px);line-height:1.05;letter-spacing:-.02em;margin:0 0 14px}
.lede{font-size:18px;color:var(--dim);max-width:760px;margin:0 0 36px}
.cards{display:grid;grid-template-columns:repeat(auto-fit,minmax(240px,1fr));gap:18px}
.card{display:block;padding:22px 22px 20px;border:1px solid var(--rule);border-radius:8px;text-decoration:none;color:var(--ink);background:var(--panel)}
.card:hover{border-color:var(--acc);color:var(--ink)}
.card h2{font-size:20px;margin:0 0 8px}
.card p{margin:0;color:var(--dim);font-size:15px}
.more{margin-top:36px;color:var(--dim);font-size:15px}
"""

FONTS = ('<link rel="preconnect" href="https://fonts.googleapis.com">\n'
         '<link rel="preconnect" href="https://fonts.gstatic.com" crossorigin>\n'
         '<link href="https://fonts.googleapis.com/css2?family=IBM+Plex+Mono&family=IBM+Plex+Sans:wght@400;600&display=swap" rel="stylesheet">')

PAGES = [("index.html", "Home"), ("design.html", "Design"), ("hardware/index.html", "Hardware"),
         ("emulator/index.html", "Emulator")]


def nav(current):
    links = "".join(f'<a href="{href}"{" aria-current=page" if href == current else ""}>{name}</a>'
                    for href, name in PAGES)
    return f'<nav class="top"><b>riban AV Amp</b>{links}<a href="{REPO}">Source</a></nav>'


def page(title, current, css, body, desc):
    return f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{html.escape(title)}</title>
<meta name="description" content="{html.escape(desc)}">
{FONTS}
<style>{CSS}{css}</style>
</head>
<body>
{nav(current)}
{body}
</body>
</html>
"""


def fix_links(text):
    # DESIGN.md links relative to docs/; send links into the source tree to GitHub.
    def sub(m):
        href = m.group(1)
        if href.startswith("../"):
            return f'href="{REPO}/blob/main/{href[3:]}"'
        return m.group(0)
    return re.sub(r'href="([^"#:]+)"', sub, text)


def build_design():
    src = open(os.path.join(DOCS, "DESIGN.md"), encoding="utf-8").read()
    md = markdown.Markdown(extensions=["tables", "fenced_code", "sane_lists", "toc"],
                           extension_configs={"toc": {"toc_depth": "2-3"}})
    body = fix_links(md.convert(src))
    title = re.search(r"^# (.+)$", src, re.M).group(1)
    out = (f'<div class="layout"><aside><div class="toc">{md.toc}</div></aside>'
           f'<main>{body}</main></div>')
    with open(os.path.join(DOCS, "design.html"), "w", encoding="utf-8") as f:
        f.write(page(title, "design.html", DESIGN_CSS, out,
                     "Design of the riban AV Amp: hardware architecture, clocking, firmware, "
                     "control interfaces, assumptions, verification and open questions."))


def build_index():
    cards = [
        ("design.html", "Design",
         "How it works: requirements, clocking, pins, digital inputs, firmware architecture, "
         "control interfaces, verification and open questions."),
        ("hardware/index.html", "Hardware",
         "Wiring sheets, connector pinouts and the parts list for building one."),
        ("emulator/index.html", "Front panel emulator",
         "The firmware's own menu code running in the browser: try the display, encoder and remote."),
        ("hardware/bom.csv", "Parts list (CSV)", "The bill of materials as a spreadsheet file."),
    ]
    items = "".join(f'<a class="card" href="{h}"><h2>{t}</h2><p>{d}</p></a>' for h, t, d in cards)
    body = (f'<main><h1>riban AV Amp</h1>'
            f'<p class="lede">An audio-video amplifier built on a Raspberry Pi Pico 2 W: up to four '
            f'analogue line inputs, HDMI ARC and optical S/PDIF with Dolby Digital 5.1, USB audio, '
            f'HDMI CEC control and three stereo class-D amplifiers.</p>'
            f'<div class="cards">{items}</div>'
            f'<p class="more">Firmware, tools and the source of these pages: '
            f'<a href="{REPO}">{REPO.split("//")[1]}</a>.</p></main>')
    with open(os.path.join(DOCS, "index.html"), "w", encoding="utf-8") as f:
        f.write(page("riban AV Amp documentation", "index.html", INDEX_CSS, body,
                     "Documentation for the riban AV Amp: design, hardware and a front panel emulator."))


if __name__ == "__main__":
    build_design()
    build_index()
    open(os.path.join(DOCS, ".nojekyll"), "w").close()
    print("wrote docs/design.html, docs/index.html and docs/.nojekyll")
