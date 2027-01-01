# Website redesign: graphite glass

Status: approved on 2027-01-01.

## Intent

The site (GitHub Pages, `docs/*.html`) looks like a generic dark-blue template. It should look
like the work of someone who makes plots, be easy on the eyes, and show what Spectra does in
the first screen. The approved direction is "Graphite glass": the layout of option A, an
olive-grey page without blue, and plots on translucent panes.

## Goals

- A new home page that follows the approved mockup.
- The other 10 pages share the look: same header, type, colours, panes and footer.
- Real Spectra renders that suit the page, not edited pictures.
- Every existing URL and `#anchor` keeps working (README, release notes, PyPI and the
  apt instructions link to them).

## Non-goals

- No rewrite of the docs text. Only the home page gets new text.
- No light mode, no search, no AI "describe a plot" box (it needs a server and a key).
- The Doxygen API reference keeps its own look.
- The browser demo stays hidden.

## Approaches

1. **Static HTML, one stylesheet, OpenUI for the tabs (chosen).** The pages stay plain HTML.
   All 11 already share `styles.css` and its classes, so most of the restyle is one file.
   OpenUI replaces the language samples with tabs after the page has loaded.
2. Everything as OpenUI/React components. Text and styles would appear only after JavaScript
   runs, and every docs edit would need a build. Too much for a documentation site.
3. No OpenUI: about 1 KB of own script for the tabs. The lightest, but it drops the library
   that was asked for.

### What OpenUI costs

Measured with `@openuidev/react-components` 0.0.9, minified and gzipped:

| Part | Download |
|---|---|
| Tabs, with React | 92 KB |
| Tabs and its code block | 321 KB |

So OpenUI draws the tabs only. Code blocks stay HTML, with a small copy button of our own.
The script loads only on pages that have tabs, and only when they come near the screen.
Version 0.0.9 is very new: the version is pinned exactly.

## Look

| Token | Value | Use |
|---|---|---|
| page | `#262824` | background |
| text | `#e4e4d9` | text, main rules |
| muted | `#b4b6a8` | notes, text under links |
| accent | `#ec967d` | the `"r--o"` example, current page, selected tab |
| hover | `#c9d8b4` | links under the pointer |
| pane | `rgb(232 238 222)` at 15% to 5% | figures, code, tables |

- Type: STIX Two Text for headings and captions, IBM Plex Sans for text, IBM Plex Mono for
  code. Served from our own site, so no request goes to Google.
- The navigation is drawn as an axis with ticks. The current page has the accent tick.
- Panes: 1 px edge, brighter on top, 5 px corners, blur behind.
- The soft light behind the page is on the home page only. Docs pages have one faint glow at
  the top and a flat background behind the text.
- Without blur support, or with "reduce transparency" set, panes are a solid `#33362f`.

## Pages

**Home:** the mockup, section by section: the `sp.plot(x, y, "r--o")` figure, five figures
beside the code that makes them, the benchmark table, first figure in three languages, links.
A strip with the desktop app (`app_flight_log.png`) is added after the figures, because the
mockup does not show the app. The feature lists of today's home page mostly exist in
`features.html`; anything found only on the home page moves there.

**Docs pages:** same HTML content. The cards, chips, metric tiles and uppercase labels become
plain headings, rules and tables. Long pages (getting started, ROS 2, features) get a contents
list on the left on wide screens, and above the text on narrow ones.

**Diagrams:** the 13 diagrams in use are white pictures and would glare. Their SVG sources are
recoloured to the palette and exported again with the existing export script.

## Plots

- A script, `docs/scripts/render_site_figures.py`, makes all home page figures with the public
  Python API: `savefig(..., theme="dark", transparent=True)` at twice the display size.
- The code shown beside a figure is the code that draws it. The hero line is a real render too.
- Figure 2 says "paper style" in the mockup. Its text will name the style that is really used.
- Benchmark numbers stay as in the README, with version and machine beside them.

## Build and deploy

- `docs/site/` holds the tab script, its `package.json` and the lock file.
- `deploy-pages.yml` gets a Node step (`npm ci`, one esbuild call) and three new allow-list
  entries: the script, the fonts and the new images. If that build fails, the deploy stops and
  the old site stays up.
- The check that refuses internal files stays as it is.
- `THIRD_PARTY_NOTICES.md` lists the fonts (OFL), OpenUI (MIT) and React (MIT). Their license texts
  are published with the site, not in `licenses/`, which goes into every Spectra package.

## Errors and edge cases

- No JavaScript, or the script fails: all three language samples are visible, one below the
  other, each with its name.
- Phone: wide tables and code scroll inside their pane. The labels under `"r--o"` are larger
  than in the mockup, where they are too small to read.

## Checks before merging

- Every internal link and `#anchor` resolves, also those used from the README and the release
  workflow. This becomes a small script that CI runs.
- Main text has at least 7:1 contrast on the page and 4.5:1 on the brightest pane. Muted text
  has at least 4.5:1 wherever it is used.
- Screenshots of all 11 pages at 1280 and 390 px. Tabs work with the keyboard.
- The assembled site is opened locally, with and without JavaScript.

## Delivery

One branch, `site/graphite-glass`, and one pull request at the end, because the deploy workflow
changes. Merging it puts the new site live.
