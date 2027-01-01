#!/usr/bin/env python3
"""Tell search engines and link previews about the pages of an assembled web site.

Adds to the <head> of each page, from its own <title> and description:
  * its canonical address, so that index.html and / count as one page,
  * the Open Graph tags that chats and social sites make a preview of.
Writes sitemap.xml with all pages. The generated API reference has hundreds of
pages, so only its start page is listed.

Usage:  python3 tools/add_site_metadata.py SITE_DIR
It changes the files in SITE_DIR, so run it on the assembled site, not on docs/.
"""

from __future__ import annotations

import sys
from html import escape
from html.parser import HTMLParser
from pathlib import Path

PUBLIC = "https://danlil240.github.io/Spectra/"
CARD = "images/site/card.png"  # drawn by docs/scripts/render_site_card.py
CARD_ALT = "Spectra, plots drawn on the GPU for C++, Python and Rust: a signal that rises into a 3D surface"


class Head(HTMLParser):
    """The title and the description of a page, and whether it was done already."""

    def __init__(self, text: str):
        super().__init__()
        self.title = self.description = ""
        self.done = self.in_title = False
        self.feed(text.partition("</head>")[0])

    def handle_starttag(self, tag, attrs):
        values = dict(attrs)
        self.in_title = tag == "title"
        if tag == "meta" and values.get("name") == "description":
            self.description = " ".join((values.get("content") or "").split())
        self.done |= tag == "link" and values.get("rel") == "canonical"

    def handle_endtag(self, tag):
        self.in_title = False

    def handle_data(self, data):
        if self.in_title:
            self.title += data


def address(name: str) -> str:
    return PUBLIC + ("" if name == "index.html" else name)


def tags(name: str, head: Head) -> str:
    url = address(name)
    properties = {
        "og:type": "website",
        "og:site_name": "Spectra",
        "og:title": head.title.strip(),
        "og:description": head.description,
        "og:url": url,
        "og:image": PUBLIC + CARD,
        "og:image:width": "1200",
        "og:image:height": "630",
        "og:image:alt": CARD_ALT,
    }
    lines = [f'<link rel="canonical" href="{escape(url)}" />']
    lines += [f'<meta property="{key}" content="{escape(value)}" />' for key, value in properties.items()]
    lines += ['<meta name="twitter:card" content="summary_large_image" />']
    return "".join(f"  {line}\n  " for line in lines)


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    site = Path(sys.argv[1])
    pages = sorted(site.glob("*.html"))
    problems = [] if (site / CARD).is_file() else [f"{CARD}: no such file"]
    for page in pages:
        text = page.read_text(encoding="utf-8")
        head = Head(text)
        if head.done:
            continue
        problems += [f"{page.name}: no {what}" for what, value in
                     (("title", head.title.strip()), ("description", head.description),
                      ("</head>", "</head>" in text)) if not value]
        page.write_text(text.replace("</head>", tags(page.name, head) + "</head>", 1),
                        encoding="utf-8", newline="\n")

    urls = sorted(address(page.name) for page in pages)
    if (site / "api/html/index.html").is_file():
        urls.append(PUBLIC + "api/html/index.html")
    (site / "sitemap.xml").write_text(
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n'
        + "".join(f"  <url><loc>{escape(url)}</loc></url>\n" for url in urls)
        + "</urlset>\n", encoding="utf-8", newline="\n")

    for problem in problems:
        print(problem)
    print(f"{len(urls)} addresses in sitemap.xml, {len(problems)} problems")
    return 1 if problems or not pages else 0


if __name__ == "__main__":
    sys.exit(main())
