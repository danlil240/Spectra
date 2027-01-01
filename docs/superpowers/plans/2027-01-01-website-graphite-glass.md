# Website "graphite glass" implementation plan

**Goal:** replace the look of the GitHub Pages site and its home page, without breaking a link.

**Architecture:** static HTML pages with one stylesheet. A small OpenUI bundle turns the language
samples into tabs. Figures are rendered by a script with the public Python API.

**Spec:** `docs/superpowers/specs/2027-01-01-website-graphite-glass-design.md`

## Global constraints

- Tokens, fonts and sizes as in the spec's "Look" table. No blue page colour, no request to Google.
- Every URL and `#anchor` that exists on `main` keeps working.
- Docs text stays as it is; only the home page gets new text.
- OpenUI: `@openuidev/react-components` 0.0.9, pinned exactly, tabs only.
- Without JavaScript all three language samples are visible.

## Review focus

- An old link to an anchor of the old home page (`index.html#python-api`): lands on the section
  that covers it. Pinned by the anchor list in task 1.
- The script fails to load or throws: the samples stay readable. Checked in task 5.
- A phone at 390 px: no page scrolls sideways. Checked on all 11 pages in task 6.
- A browser without `backdrop-filter`, or with reduced transparency: solid panes. Task 2.
- Very long code lines and wide tables: they scroll inside their pane, by keyboard too. Task 6.

## Task 1: link check

**Files:** create `tools/check_site_links.py`; create `tools/site_anchors.txt` (all
`page.html#id` of `main`); modify the CI format job.

**Produces:** `python tools/check_site_links.py [--site DIR]`, exit 1 and one line per problem.
It checks `href`/`src` in `docs/*.html`, links to the public site in tracked text files, and that
each line of `anchors.txt` still exists.

- [ ] Run on `main`'s pages: passes, or lists faults that exist today (fix them).
- [ ] Remove one id in a copy: fails and names it.
- [ ] Commit.

## Task 2: stylesheet and fonts

**Files:** rewrite `docs/styles.css`; create `docs/fonts/*.woff2`; licences in `licenses/` and
`THIRD_PARTY_NOTICES.md`.

**Produces:** the classes that the pages already use (`container`, `section`, `card`, `callout`,
`cmd-block`, `diagram-feature*`, `cmp-*`, ...) restyled, and the new ones `site-head`, `axis-nav`,
`pane`, `page`, `toc`.

- [ ] `@supports not (backdrop-filter: blur(1px))` and `prefers-reduced-transparency` give `#33362f`.
- [ ] Commit.

## Task 3: figures and diagrams

**Files:** create `docs/scripts/render_site_figures.py`, `docs/images/site/*`; recolour
`docs/images/{diagrams,figma}/*.svg`, export the PNG files again; modify `export-all-diagrams.mjs`.

- [ ] Figures: hero, lines, heatmap, imshow, surface, contour; transparent, twice the shown size.
- [ ] Each code sample on the home page is the code in the script.
- [ ] Commit.

## Task 4: pages

**Files:** rewrite `docs/index.html`; modify the other ten `docs/*.html`.

- [ ] Home: sections of the mockup, the app strip, old anchors kept.
- [ ] Facts only found on the old home page move to `features.html`.
- [ ] Docs pages: new header, no chips, tiles or eyebrows, no inline styles; contents list on
  getting started, features and ROS 2.
- [ ] `python tools/check_site_links.py` passes. Commit.

## Task 5: tabs and deploy

**Files:** create `docs/site/{package.json,package-lock.json,tabs.jsx,bundle.mjs}`; modify
`.github/workflows/deploy-pages.yml`, `.gitignore`.

**Consumes:** markup `<div class="samples"><section data-tab="Python"><h3>Python</h3><pre>…`.

- [ ] The bundle is imported when a `.samples` block comes near the screen.
- [ ] Workflow: Node step, and allow-list entries for the script, fonts and `images/site`.
- [ ] With the script blocked the samples are visible. Commit.

## Task 6: whole site

- [ ] Assemble `_site` with the workflow's own commands and serve it locally.
- [ ] All 11 pages at 1280 and 390 px: screenshots looked at, no sideways scrolling, no console errors.
- [ ] Contrast: text 7:1 on the page and 4.5:1 on the brightest pane, muted 4.5:1.
- [ ] Tabs with the arrow keys. Changelog line. Pull request.
