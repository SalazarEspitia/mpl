#!/usr/bin/env python3
"""Cross-referenced source pages for SML code, from the compiler's def-use output.

Usage (from the repository root):
  mpl -stop tc -show-def-use du.txt docs/_xref/xref.mlb
  python3 docs/_xref/sml-xref.py du.txt basis-library/schedulers/spork docs/rts/sched/xref

-show-def-use writes, for every definition the elaborator sees, a line
"KIND NAME FILE LINE.COL [TYPE]" and then one indented "FILE LINE.COL" per use.
Basis files appear as $(SML_LIB)/basis/..., which is basis-library/... here.
This writes one page per .sml file in the given folder, with every identifier
the compiler resolved linked to its definition (in these pages, or on GitHub
for the rest of the basis), its kind and type on hover, and under the source
each definition with its uses; plus an index.html. Pages are plain HTML, which
Jekyll copies as they are.
"""
import html, os, re, subprocess, sys
from collections import defaultdict

ID = re.compile(r"[A-Za-z][A-Za-z0-9_']*|[!%&$#+\-/:<=>?@\\~`^|*]+")
REC = re.compile(r'^(\S+) (\S+) (\S+) (\d+)\.(\d+)(?: "(.*)")?$')
USE = re.compile(r'^\s+(\S+) (\d+)\.(\d+)$')


def repo_path(p):
    # only the basis library: the loader program (docs/_xref/xref.sml) and anything else is left out
    return p.replace('$(SML_LIB)/basis/', 'basis-library/') if p.startswith('$(SML_LIB)/basis/') else None


def parse(path):
    defs = []          # (kind, name, file, line, col, type, [uses])
    cur = None
    for line in open(path, encoding='utf-8', errors='replace'):
        line = line.rstrip('\n')
        m = USE.match(line)
        if m and cur is not None:
            if repo_path(m.group(1)):
                cur[6].append((repo_path(m.group(1)), int(m.group(2)), int(m.group(3))))
            continue
        m = REC.match(line)
        if m:
            kind, name, f, l, c, ty = m.groups()
            cur = (kind, name, repo_path(f), int(l), int(c), ty or '', [])
            defs.append(cur)
        else:
            cur = None
    return defs


def main():
    du, folder, out = sys.argv[1:4]
    folder = folder.rstrip('/')
    commit = subprocess.run(['git', 'rev-parse', 'HEAD'], capture_output=True, text=True, check=True).stdout.strip()
    repo = os.environ.get('GITHUB_REPOSITORY', 'MPLLang/mpl')
    files = sorted(f for f in os.listdir(folder) if f.endswith('.sml'))
    mine = {f'{folder}/{f}': f for f in files}
    defs = parse(du)
    at_def, at_use = {}, {}
    for i, d in enumerate(defs):
        if d[2] in mine:
            at_def[(d[2], d[3], d[4])] = i
        for u in d[6]:
            if u[0] in mine:
                at_use.setdefault(u, i)

    def anchor(i):
        d = defs[i]
        return f'd{d[3]}_{d[4]}'

    def def_href(i, here):
        d = defs[i]
        if d[2] in mine:
            page = mine[d[2]] + '.html'
            return ('' if d[2] == here else page) + '#' + anchor(i)
        if d[2]:
            return f'https://github.com/{repo}/blob/{commit}/{d[2]}#L{d[3]}'
        return None

    def title(i):
        d = defs[i]
        where = f'{d[2]}:{d[3]}' if d[2] else 'built in'
        return f'{d[0]} {d[1]}' + (f' : {d[5]}' if d[5] else '') + f' (defined at {where}; {len(d[6])} uses)'

    os.makedirs(out, exist_ok=True)
    style = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'xref.css')).read()
    head = ('<!DOCTYPE html><html lang="en"><head><meta charset="utf-8">'
            '<meta name="viewport" content="width=device-width, initial-scale=1">'
            f'<title>{{t}}</title><style>{style}</style></head><body>')
    stamp = (f'Generated from <code>{folder}</code> at <a href="https://github.com/{repo}/commit/{commit}">'
             f'<code>{commit[:9]}</code></a> by the compiler\'s <code>-show-def-use</code>.')
    used_elsewhere = []
    for path, f in mine.items():
        src = open(path, encoding='utf-8').read().split('\n')
        marks = defaultdict(list)    # line -> [(col, def index, is_def)]
        for (p, l, c), i in at_def.items():
            if p == path:
                marks[l].append((c, i, True))
        for (p, l, c), i in at_use.items():
            if p == path and (p, l, c) not in at_def:
                marks[l].append((c, i, False))
        rows = []
        for n, text in enumerate(src, 1):
            pieces, pos = [], 0
            for c, i, is_def in sorted(marks.get(n, [])):
                c -= 1
                if c < pos:
                    continue
                m = ID.match(text, c)
                if not m:
                    continue
                pieces.append(html.escape(text[pos:c]))
                tok = html.escape(m.group(0))
                t = html.escape(title(i), quote=True)
                if is_def:
                    pieces.append(f'<a class="def" id="{anchor(i)}" href="#u{defs[i][3]}_{defs[i][4]}" title="{t}">{tok}</a>')
                else:
                    h = def_href(i, path)
                    pieces.append(f'<a class="use" href="{h}" title="{t}">{tok}</a>' if h else f'<span class="use" title="{t}">{tok}</span>')
                pos = m.end()
            pieces.append(html.escape(text[pos:]))
            rows.append(f'<span class="ln" id="L{n}"><a href="#L{n}">{n}</a></span>{"".join(pieces)}')
        items = []
        for i in sorted({i for (p, _, _), i in at_def.items() if p == path}, key=lambda i: (defs[i][3], defs[i][4])):
            d = defs[i]
            uses = sorted(set(d[6]), key=lambda u: (u[0] or '', u[1], u[2]))
            links = []
            for p, l, c in uses:
                if p == path:
                    links.append(f'<a href="#L{l}">{l}</a>')
                elif p in mine:
                    links.append(f'<a href="{mine[p]}.html#L{l}">{mine[p]}:{l}</a>')
                elif p:
                    links.append(f'<a href="https://github.com/{repo}/blob/{commit}/{p}#L{l}">{html.escape(p)}:{l}</a>')
            if any(p != path and p is not None for p, _, _ in uses):
                used_elsewhere.append(i)
            ty = f' : <code>{html.escape(d[5])}</code>' if d[5] else ''
            items.append(f'<li id="u{d[3]}_{d[4]}"><a href="#L{d[3]}">{d[3]}</a> {d[0]} '
                         f'<a href="#{anchor(i)}"><code>{html.escape(d[1])}</code></a>{ty}'
                         + (f'<br><span class="uses">used at {", ".join(links)}</span>' if links else ' <span class="uses">(no uses)</span>')
                         + '</li>')
        page = (head.replace('{t}', f'{f} (cross-reference)')
                + f'<nav><a href="index.html">Scheduler cross-reference</a> / {f} '
                f'(<a href="https://github.com/{repo}/blob/{commit}/{path}">on GitHub</a>)</nav>'
                f'<p class="stamp">{stamp} Hover an identifier for its type; click a use to go to its definition, '
                'a definition to see its uses.</p>'
                f'<pre class="src">{chr(10).join(rows)}</pre>'
                f'<h2>Definitions ({len(items)})</h2><ul class="defs">{"".join(items)}</ul></body></html>')
        open(os.path.join(out, f + '.html'), 'w', encoding='utf-8').write(page)

    lis = []
    for path, f in mine.items():
        n = len(open(path, encoding='utf-8').read().split('\n'))
        k = sum(1 for (p, _, _) in at_def if p == path)
        lis.append(f'<li><a href="{f}.html">{f}</a>: {n} lines, {k} definitions</li>')
    cross = []
    for i in sorted(set(used_elsewhere), key=lambda i: (defs[i][2], defs[i][3])):
        d = defs[i]
        others = sorted({mine.get(p, p) for p, _, _ in d[6] if p and p != d[2]})
        ty = f' : <code>{html.escape(d[5])}</code>' if d[5] else ''
        cross.append(f'<li>{d[0]} <a href="{mine[d[2]]}.html#{anchor(i)}"><code>{html.escape(d[1])}</code></a>{ty} '
                     f'<span class="uses">({mine[d[2]]}; used in {html.escape(", ".join(others))})</span></li>')
    index = (head.replace('{t}', 'Scheduler cross-reference')
             + '<h1>Scheduler cross-reference</h1>'
             f'<p class="stamp">{stamp}</p>'
             '<p>The source of the spork scheduler, with every name the compiler resolved linked to where it is '
             'defined, and every definition listed with where it is used. Names defined elsewhere in the basis '
             'library link to GitHub.</p>'
             f'<h2>Files</h2><ul>{"".join(lis)}</ul>'
             f'<h2>Used outside the file that defines them ({len(cross)})</h2><ul class="defs">{"".join(cross)}</ul>'
             '</body></html>')
    open(os.path.join(out, 'index.html'), 'w', encoding='utf-8').write(index)
    print(f'{len(mine)} files, {len(at_def)} definitions, {len(at_use)} uses marked, {len(cross)} used across files')


main()
