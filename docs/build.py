#!/usr/bin/env python3
"""Build the documentation: docs/*.md to a folder of HTML.

    pip install -r docs/requirements.txt
    python docs/build.py [out_dir]          # default: build/docs
    python -m http.server -d build/docs     # then open http://localhost:8000

The pages and their order are in docs/nav.txt. A page is plain Markdown that also reads well on
GitHub. Two things are checked, and the build fails on either:

  - A code block under a line `<!-- from: path -->` quotes that file: each of its lines must be in
    the file, in that order. Lines may be left out, so a class can be shown by the members that
    matter. `[[nodiscard]]`, `noexcept`, a leading `inline` and a closing `;` or `{` are not compared.
  - A link to another page, or to a heading in one, must lead somewhere.

A line `<!-- class: name -->` in a page gives its <body> that class, for a look of its own.
"""

import html
import posixpath
import re
import shutil
import sys
import textwrap
from pathlib import Path

import markdown

DOCS = Path(__file__).resolve().parent
ROOT = DOCS.parent
REPO = "https://github.com/jorgen/vui/blob/master/"
ASSETS = {".png", ".jpg", ".jpeg", ".gif", ".svg", ".webp"}
DECL = "@@declaration@@"

problems = []
labels = {}  # page -> what the navigation calls it, where that is not its title


def problem(page, text):
    problems.append(f"{page}: {text}")


def read_nav():
    """[(section, [page, ...]), ...] from nav.txt: a section at the margin, its pages indented.

    A page may be followed by what the navigation is to call it, where its title will not do."""
    sections = []
    for line in (DOCS / "nav.txt").read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        if line[0].isspace():
            page, _, label = line.strip().partition(" ")
            sections[-1][1].append(page)
            if label.strip():
                labels[page] = label.strip()
        else:
            sections.append((line.strip(), []))
    return sections


def normal(line):
    line = line.replace("[[nodiscard]]", " ").replace("noexcept", " ")
    line = re.sub(r"^\s*inline\b", " ", line)
    line = " ".join(line.split())
    return line.rstrip(";{ ").strip()


def skipped(line):
    line = line.strip()
    return not line or line in ("{", "}", "};", "...", "// ...") or line.startswith("// ...")


def check_quote(page, source, lines, at):
    """Each line of a quoted block is in its source, in order."""
    path = ROOT / source
    if not path.is_file():
        problem(page, f"line {at}: quotes {source}, which is not there")
        return
    have = [normal(line) for line in path.read_text(encoding="utf-8").splitlines()]
    where = 0
    for offset, line in enumerate(lines):
        if skipped(line):
            continue
        want = normal(line)
        try:
            where = have.index(want, where) + 1
        except ValueError:
            problem(page, f"line {at + offset + 1}: not in {source} (or not in this order): {line.strip()}")
            return


def prepare(page, text):
    """Check the quotes and mark the blocks that quote a header as declarations."""
    out = []
    lines = text.splitlines()
    i = 0
    while i < len(lines):
        match = re.fullmatch(r"\s*<!--\s*from:\s*(\S+)\s*-->\s*", lines[i])
        if not match:
            out.append(lines[i])
            i += 1
            continue
        source = match.group(1)
        j = i + 1
        while j < len(lines) and not lines[j].strip():
            j += 1
        if j >= len(lines) or not lines[j].startswith("```"):
            problem(page, f"line {i + 1}: `from: {source}` is not followed by a code block")
            i += 1
            continue
        end = j + 1
        while end < len(lines) and not lines[end].startswith("```"):
            end += 1
        check_quote(page, source, lines[j + 1 : end], j + 1)
        if source.startswith("src/"):
            out += [DECL, ""]
        # A quote keeps the indentation it has in its file; the page shows it from the margin.
        out += [lines[j]] + textwrap.dedent("\n".join(lines[j + 1 : end])).split("\n")
        i = end
    return "\n".join(out) + "\n"


def convert(text):
    md = markdown.Markdown(
        extensions=["tables", "fenced_code", "codehilite", "toc", "sane_lists"],
        extension_configs={
            "codehilite": {"css_class": "code", "guess_lang": False},
            "toc": {"permalink": "#", "permalink_class": "anchor", "permalink_title": "Link to this heading"},
        },
        output_format="html5",
    )
    body = md.convert(text)
    body = body.replace(f'<p>{DECL}</p>\n<div class="code">', '<div class="code decl">')
    return body, md.toc_tokens


def plain(fragment):
    return html.unescape(re.sub(r"<[^>]+>", "", fragment)).strip()


def relative(target, start):
    return posixpath.relpath(target, posixpath.dirname(start) or ".")


def rewrite_links(page, body, pages):
    """Links between pages go to .html; links out of docs/ go to the file on GitHub."""
    wanted = []

    def fix(match):
        attribute, target = match.group(1), match.group(2)
        if re.match(r"[a-z][a-z0-9+.-]*:|#|//", target):
            if target.startswith("#"):
                wanted.append((page, target[1:]))
            return match.group(0)
        path, _, fragment = target.partition("#")
        resolved = posixpath.normpath(posixpath.join(posixpath.dirname(page), path))
        if resolved.startswith(".."):
            # Out of docs/: a file of the repository.
            inside = posixpath.normpath(posixpath.join("docs", posixpath.dirname(page), path))
            if not (ROOT / inside).exists():
                problem(page, f"links to {target}, which is not in the repository")
            base = REPO.replace("/blob/", "/tree/") if (ROOT / inside).is_dir() else REPO
            return f'{attribute}="{base}{inside}{"#" + fragment if fragment else ""}"'
        if resolved.endswith(".md"):
            if resolved not in pages:
                problem(page, f"links to {target}, which is not a page in nav.txt")
            if fragment:
                wanted.append((resolved, fragment))
            there = relative(resolved[:-3] + ".html", page)
            return f'{attribute}="{there}{"#" + fragment if fragment else ""}"'
        if not (DOCS / resolved).exists():
            problem(page, f"links to {target}, which is not there")
        return match.group(0)

    body = re.sub(r'(href|src)="([^"]+)"', fix, body)
    return body, wanted


def toc_html(tokens):
    rows = []
    for top in tokens:
        for h2 in top["children"] if top["level"] == 1 else [top]:
            rows.append(f'<li><a href="#{h2["id"]}">{h2["html"]}</a></li>')
            for h3 in h2["children"]:
                rows.append(f'<li class="sub"><a href="#{h3["id"]}">{h3["html"]}</a></li>')
    if len(rows) < 2:
        return ""
    return "<h2>On this page</h2>\n<ul>\n" + "\n".join(rows) + "\n</ul>"


def main():
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build" / "docs"
    sections = read_nav()
    order = [page for _, pages in sections for page in pages]
    pages = set(order)

    for path in sorted(DOCS.rglob("*.md")):
        name = path.relative_to(DOCS).as_posix()
        if name not in pages:
            problem(name, "is not in nav.txt")

    built = {}
    wanted = []
    for page in order:
        source = DOCS / page
        if not source.is_file():
            problem("nav.txt", f"names {page}, which is not there")
            continue
        text = source.read_text(encoding="utf-8")
        named = re.search(r"<!--\s*class:\s*([\w-]+)\s*-->", text)
        body, tokens = convert(prepare(page, text))
        body, links = rewrite_links(page, body, pages)
        wanted += [(page, target, anchor) for target, anchor in links]
        heading = re.search(r"<h1[^>]*>(.*?)</h1>", body, re.S)
        if not heading:
            problem(page, "has no `# ` heading to take its title from")
        first = re.search(r"<p>(.*?)</p>", body, re.S)
        built[page] = {
            "body": body,
            "tokens": tokens,
            "title": plain(re.sub(r'<a class="anchor".*?</a>', "", heading.group(1))) if heading else page,
            "description": plain(first.group(1))[:200] if first else "",
            "ids": set(re.findall(r'\bid="([^"]+)"', body)),
            "class": named.group(1) if named else "text",
        }

    for page, target, anchor in wanted:
        if target in built and anchor not in built[target]["ids"]:
            problem(page, f"links to #{anchor} in {target}, where no heading has that name")

    template = (DOCS / "_site" / "template.html").read_text(encoding="utf-8")
    if out.exists():
        shutil.rmtree(out)
    for index, page in enumerate(order):
        if page not in built:
            continue
        info = built[page]
        root = relative(".", page)
        root = "" if root == "." else root + "/"

        nav = []
        top = []
        for title, members in sections:
            members = [member for member in members if member in built]
            if not members:
                continue
            here = ' class="here"' if page in members else ""
            top.append(f'<a{here} href="{relative(members[0][:-3] + ".html", page)}">{html.escape(title)}</a>')
            nav.append(f"<h2>{html.escape(title)}</h2>\n<ul>")
            for member in members:
                here = ' class="here"' if member == page else ""
                label = labels.get(member, built[member]["title"])
                nav.append(f'<li><a{here} href="{relative(member[:-3] + ".html", page)}">{html.escape(label)}</a></li>')
            nav.append("</ul>")

        def pager(other, label, css):
            if other is None or other not in built:
                return "<span></span>"
            return f'<a class="{css}" href="{relative(other[:-3] + ".html", page)}"><small>{label}</small>{html.escape(built[other]["title"])}</a>'

        body_class = info["class"]
        values = {
            "title": html.escape(info["title"]),
            "page_title": "vui documentation" if page == "index.md" else html.escape(info["title"]) + " · vui",
            "description": html.escape(info["description"], quote=True),
            "root": root,
            "body_class": body_class,
            "top_links": "\n      ".join(top),
            "nav": "\n".join(nav),
            "toc": toc_html(info["tokens"]),
            "prev": pager(order[index - 1] if index > 0 else None, "Previous", "prev"),
            "next": pager(order[index + 1] if index + 1 < len(order) else None, "Next", "next"),
            "source_url": REPO + "docs/" + page,
        }
        text = template
        for key, value in values.items():
            text = text.replace("{{" + key + "}}", value)
        text = text.replace("{{content}}", info["body"])
        target = out / (page[:-3] + ".html")
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8", newline="\n")

    for path in DOCS.rglob("*"):
        if path.is_file() and (path.suffix.lower() in ASSETS or path.name == "style.css"):
            target = out / path.relative_to(DOCS)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, target)

    if problems:
        print(f"{len(problems)} problem(s):", file=sys.stderr)
        for line in problems:
            print("  " + line, file=sys.stderr)
        return 1
    print(f"{len(built)} pages in {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
