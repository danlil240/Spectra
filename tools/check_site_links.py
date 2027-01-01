#!/usr/bin/env python3
"""Check the links of the web site (docs/*.html).

Reports
  * a link or an image of a page whose file or #anchor does not exist,
  * a link to a raw Markdown file, or to GitHub for a guide that has a page,
  * a link to the public site, anywhere in the repository, that leads nowhere,
  * an anchor in tools/site_anchors.txt that a page lost: other sites and old
    release notes link to these, so a page that is rewritten keeps them.

Usage:  python3 tools/check_site_links.py [--site DIR]
With --site it checks an assembled site, where every linked file must exist.
Without it, the pages that docs/site/ makes from the Markdown guides are checked
too if they were built (npm ci && npm run build in docs/site).
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import unquote, urlsplit

ROOT = Path(__file__).resolve().parent.parent
PUBLIC = "https://danlil240.github.io/Spectra/"
ANCHORS = ROOT / "tools" / "site_anchors.txt"
GUIDES = json.loads((ROOT / "docs/site/guides.json").read_text(encoding="utf-8"))
SOURCE = "https://github.com/danlil240/Spectra/blob/main/"
# Made by the deploy workflow, so they are not in docs/.
BUILT = {"api", "apt", "demo", "install.ps1", "install.sh", "site"}


class Page(HTMLParser):
    def __init__(self, text: str):
        super().__init__()
        self.ids: set[str] = set()
        self.double: list[str] = []
        self.links: list[tuple[int, str]] = []
        self.feed(text)

    def handle_starttag(self, tag, attrs):
        for name, value in attrs:
            if name == "id" and value:
                if value in self.ids:
                    self.double.append(value)
                self.ids.add(value)
            elif name in ("href", "src") and value is not None:
                self.links.append((self.getpos()[0], value))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--site", type=Path, help="an assembled site instead of docs/")
    args = parser.parse_args()
    base = (args.site or ROOT / "docs").resolve()
    pages = {p.name: Page(p.read_text(encoding="utf-8")) for p in sorted(base.glob("*.html"))}
    guides = ROOT / "docs/site/dist/guides"
    if not args.site:
        pages |= {p.name: Page(p.read_text(encoding="utf-8")) for p in sorted(guides.glob("*.html"))}
    unbuilt = {guide["page"] for guide in GUIDES.values()} - set(pages)
    if unbuilt and not args.site:
        print(f"note: {len(unbuilt)} guide pages are not built, links to them are not checked")
    problems: list[str] = []

    def check(where: str, page: str, link: str) -> None:
        url = urlsplit(link)
        if url.scheme or url.netloc:
            return
        path, anchor = unquote(url.path), unquote(url.fragment)
        if path.split("/")[0] in BUILT and not args.site:
            return
        name = path or page
        if name in unbuilt and not args.site:
            return
        if name in pages:
            if anchor and anchor not in pages[name].ids:
                problems.append(f"{where}: {link}: {name} has no #{anchor}")
        elif not (base / name).exists():
            problems.append(f"{where}: {link}: no such file")

    for name, page in pages.items():
        problems += [f"docs/{name}: the id {i!r} is there twice" for i in page.double]
        for line, link in page.links:
            check(f"docs/{name}:{line}", name, link)
            source = link.split("#")[0].removeprefix(SOURCE)
            if ".md" in link and not urlsplit(link).scheme:
                problems.append(f"docs/{name}:{line}: {link}: raw Markdown, not a page")
            elif link.startswith(SOURCE) and source in GUIDES and GUIDES[source]["page"] != name:
                problems.append(f"docs/{name}:{line}: {link}: the site has {GUIDES[source]['page']}")

    files = subprocess.run(["git", "grep", "-lI", "-F", PUBLIC], cwd=ROOT, text=True,
                           capture_output=True, encoding="utf-8").stdout.split("\n")
    for file in filter(None, files):
        text = (ROOT / file).read_text(encoding="utf-8", errors="replace")
        for number, line in enumerate(text.split("\n"), 1):
            for link in re.findall(re.escape(PUBLIC) + r"([\w./#-]*)", line):
                if link := link.rstrip("."):
                    check(f"{file}:{number}", "index.html", link)

    for entry in ANCHORS.read_text(encoding="utf-8").split():
        name, anchor = entry.split("#")
        if name not in pages or anchor not in pages[name].ids:
            problems.append(f"{ANCHORS.relative_to(ROOT).as_posix()}: {entry} is gone")

    for problem in problems:
        print(problem)
    print(f"{len(pages)} pages, {len(problems)} problems")
    return 1 if problems or not pages else 0


if __name__ == "__main__":
    sys.exit(main())
