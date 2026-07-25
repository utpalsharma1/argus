#!/usr/bin/env python3
"""
Markdown -> styled, print-ready HTML.

Written rather than pulled in, for the same reason as the logger and the FFT:
the alternative was asking every reader of this repo to install pandoc and a
LaTeX distribution to regenerate one document. This handles exactly the subset
of Markdown the docs actually use, in about 200 lines, with no dependencies
outside the Python standard library.

    python3 scripts/md_to_html.py input.md output.html "Document Title"
"""

import html
import re
import sys
from pathlib import Path

CSS = """
@page { size: A4; margin: 18mm 16mm 20mm 16mm; }

:root {
  --ink:      #1a1d21;
  --muted:    #5b6670;
  --rule:     #d9dee3;
  --accent:   #1f5f8b;
  --accent-2: #8a4b1f;
  --bg-soft:  #f6f8fa;
  --bg-quote: #f0f5f9;
}

* { box-sizing: border-box; }

body {
  font-family: "Segoe UI", -apple-system, "Helvetica Neue", Arial, sans-serif;
  font-size: 10.5pt;
  line-height: 1.55;
  color: var(--ink);
  margin: 0;
  -webkit-print-color-adjust: exact;
  print-color-adjust: exact;
}

/* ---- headings ------------------------------------------------------- */
h1 {
  font-size: 21pt;
  color: var(--accent);
  border-bottom: 2.5px solid var(--accent);
  padding-bottom: 6px;
  margin: 26px 0 14px;
  page-break-after: avoid;
  page-break-before: always;
}
h1:first-of-type { page-break-before: avoid; margin-top: 0; }

h2 {
  font-size: 15pt;
  color: var(--accent);
  margin: 22px 0 9px;
  padding-bottom: 3px;
  border-bottom: 1px solid var(--rule);
  page-break-after: avoid;
}

h3 {
  font-size: 12pt;
  color: var(--accent-2);
  margin: 16px 0 6px;
  page-break-after: avoid;
}

h4 { font-size: 10.8pt; margin: 12px 0 5px; page-break-after: avoid; }

p { margin: 0 0 9px; orphans: 3; widows: 3; }

/* ---- quotes: the spoken lines --------------------------------------- */
blockquote {
  margin: 12px 0;
  padding: 11px 16px;
  background: var(--bg-quote);
  border-left: 4px solid var(--accent);
  border-radius: 0 4px 4px 0;
  page-break-inside: avoid;
}
blockquote p { margin: 0 0 7px; }
blockquote p:last-child { margin-bottom: 0; }

/* ---- tables ---------------------------------------------------------- */
table {
  border-collapse: collapse;
  width: 100%;
  margin: 12px 0;
  font-size: 9.5pt;
  page-break-inside: avoid;
}
th {
  background: var(--accent);
  color: #fff;
  text-align: left;
  padding: 7px 9px;
  font-weight: 600;
}
td { padding: 6px 9px; border-bottom: 1px solid var(--rule); vertical-align: top; }
tr:nth-child(even) td { background: var(--bg-soft); }

/* ---- code ------------------------------------------------------------ */
code {
  font-family: "Cascadia Mono", Consolas, "SF Mono", monospace;
  font-size: 9pt;
  background: var(--bg-soft);
  padding: 1.5px 4px;
  border-radius: 3px;
  border: 1px solid var(--rule);
}
pre {
  background: var(--bg-soft);
  border: 1px solid var(--rule);
  border-left: 3px solid var(--muted);
  border-radius: 4px;
  padding: 10px 12px;
  overflow-x: auto;
  page-break-inside: avoid;
  margin: 11px 0;
}
pre code { background: none; border: none; padding: 0; font-size: 8.8pt; }

/* ---- lists ----------------------------------------------------------- */
ul, ol { margin: 0 0 10px; padding-left: 22px; }
li { margin: 3px 0; }

hr { border: none; border-top: 1px solid var(--rule); margin: 20px 0; }

strong { font-weight: 650; color: #000; }
em { color: var(--muted); }

a { color: var(--accent); text-decoration: none; }

/* ---- title block ----------------------------------------------------- */
.doc-title {
  text-align: center;
  padding: 0 0 18px;
  margin-bottom: 20px;
  border-bottom: 2.5px solid var(--accent);
}
.doc-title h1 {
  border: none;
  font-size: 27pt;
  margin: 0 0 5px;
  page-break-before: avoid;
  padding: 0;
}
.doc-title .sub { color: var(--muted); font-size: 11pt; }
"""


def inline(text: str) -> str:
    """Inline markup. Order matters: code first, so its contents are literal."""
    out = html.escape(text)

    placeholders = []

    def stash(m):
        placeholders.append(m.group(1))
        return f"\x00{len(placeholders) - 1}\x00"

    out = re.sub(r"`([^`]+)`", stash, out)

    out = re.sub(r"\*\*\*(.+?)\*\*\*", r"<strong><em>\1</em></strong>", out)
    out = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", out)
    out = re.sub(r"(?<![\w*])\*([^*\n]+?)\*(?![\w*])", r"<em>\1</em>", out)
    out = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r'<a href="\2">\1</a>', out)

    for i, code in enumerate(placeholders):
        out = out.replace(f"\x00{i}\x00", f"<code>{code}</code>")

    return out


def convert(md: str) -> str:
    lines = md.split("\n")
    out = []
    i = 0
    n = len(lines)

    while i < n:
        line = lines[i]

        # --- fenced code ---
        if line.startswith("```"):
            i += 1
            block = []
            while i < n and not lines[i].startswith("```"):
                block.append(html.escape(lines[i]))
                i += 1
            i += 1
            out.append("<pre><code>" + "\n".join(block) + "</code></pre>")
            continue

        # --- table ---
        if line.strip().startswith("|") and i + 1 < n and \
                re.match(r"^\s*\|[\s:|-]+\|\s*$", lines[i + 1]):
            header = [c.strip() for c in line.strip().strip("|").split("|")]
            i += 2
            rows = []
            while i < n and lines[i].strip().startswith("|"):
                rows.append([c.strip() for c in lines[i].strip().strip("|").split("|")])
                i += 1
            t = ["<table><thead><tr>"]
            t += [f"<th>{inline(c)}</th>" for c in header]
            t.append("</tr></thead><tbody>")
            for r in rows:
                t.append("<tr>" + "".join(f"<td>{inline(c)}</td>" for c in r) + "</tr>")
            t.append("</tbody></table>")
            out.append("".join(t))
            continue

        # --- blockquote (may span several lines and contain blanks) ---
        if line.startswith(">"):
            block = []
            while i < n and (lines[i].startswith(">") or
                             (lines[i].strip() == "" and i + 1 < n and
                              lines[i + 1].startswith(">"))):
                stripped = lines[i][1:].lstrip() if lines[i].startswith(">") else ""
                block.append(stripped)
                i += 1
            paras, cur = [], []
            for b in block:
                if b.strip() == "":
                    if cur:
                        paras.append(" ".join(cur))
                        cur = []
                else:
                    cur.append(b)
            if cur:
                paras.append(" ".join(cur))
            out.append("<blockquote>" +
                       "".join(f"<p>{inline(p)}</p>" for p in paras) +
                       "</blockquote>")
            continue

        # --- headings ---
        m = re.match(r"^(#{1,4})\s+(.*)$", line)
        if m:
            lvl = len(m.group(1))
            out.append(f"<h{lvl}>{inline(m.group(2))}</h{lvl}>")
            i += 1
            continue

        # --- horizontal rule ---
        if re.match(r"^\s*---+\s*$", line):
            out.append("<hr>")
            i += 1
            continue

        # --- lists ---
        if re.match(r"^\s*[-*]\s+", line):
            items = []
            while i < n and re.match(r"^\s*[-*]\s+", lines[i]):
                items.append(re.sub(r"^\s*[-*]\s+", "", lines[i]))
                i += 1
            out.append("<ul>" + "".join(f"<li>{inline(x)}</li>" for x in items) + "</ul>")
            continue

        if re.match(r"^\s*\d+\.\s+", line):
            items = []
            while i < n and re.match(r"^\s*\d+\.\s+", lines[i]):
                items.append(re.sub(r"^\s*\d+\.\s+", "", lines[i]))
                i += 1
            out.append("<ol>" + "".join(f"<li>{inline(x)}</li>" for x in items) + "</ol>")
            continue

        # --- paragraph ---
        if line.strip():
            para = [line]
            i += 1
            while i < n and lines[i].strip() and not re.match(
                    r"^(#{1,4}\s|>|```|\s*[-*]\s|\s*\d+\.\s|\s*\|)", lines[i]) \
                    and not re.match(r"^\s*---+\s*$", lines[i]):
                para.append(lines[i])
                i += 1
            out.append(f"<p>{inline(' '.join(para))}</p>")
            continue

        i += 1

    return "\n".join(out)


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2

    src = Path(sys.argv[1])
    dst = Path(sys.argv[2])
    title = sys.argv[3] if len(sys.argv) > 3 else src.stem
    subtitle = sys.argv[4] if len(sys.argv) > 4 else ""

    md = src.read_text(encoding="utf-8")

    # The document's own H1 becomes the cover title, so drop it from the body.
    md = re.sub(r"^#\s+.*?\n", "", md, count=1)

    body = convert(md)

    header = (f'<div class="doc-title"><h1>{html.escape(title)}</h1>'
              f'<div class="sub">{html.escape(subtitle)}</div></div>')

    dst.write_text(
        f"<!DOCTYPE html><html><head><meta charset='utf-8'>"
        f"<title>{html.escape(title)}</title><style>{CSS}</style></head>"
        f"<body>{header}{body}</body></html>",
        encoding="utf-8")

    print(f"wrote {dst}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
