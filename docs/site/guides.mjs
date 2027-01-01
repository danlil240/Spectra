// Makes a page of the site from each Markdown guide in guides.json.
// The header and the footer are those of docs/webgpu.html, so there is one navigation to edit.
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import path from "node:path/posix";
import GithubSlugger from "github-slugger";
import { Marked } from "marked";

const root = new URL("../../", import.meta.url);
const read = (file) => readFileSync(new URL(file, root), "utf8").replaceAll("\r\n", "\n");
const guides = JSON.parse(read("docs/site/guides.json"));
const github = "https://github.com/danlil240/Spectra";

const frame = read("docs/webgpu.html").replace(' aria-current="page"', "");
const header = frame.match(/<a class="skip"[^]*?<\/header>/)[0];
const footer = frame.match(/<footer[^]*?<\/script>/)[0];

const escape = (text) => text.replace(/[&<>"]/g, (c) => `&#${c.charCodeAt(0)};`);
const plain = (html) => html.replace(/<[^>]+>/g, "");

// A link of a guide, as a link of its page: to another guide, into the site, or to GitHub.
function target(link, file) {
  const own = `${github}/blob/main/`;
  if (/^(#|mailto:)/.test(link) || (/^[a-z]+:/.test(link) && !link.startsWith(own))) return link;
  const [where, anchor] = link.split("#");
  const to = where.startsWith(own) ? where.slice(own.length) : path.join(path.dirname(file), where);
  const hash = anchor ? `#${anchor}` : "";
  if (guides[to]) return guides[to].page + hash;
  if (/^docs\/(images\/|api\/|[\w-]+\.html$)/.test(to)) return to.slice("docs/".length) + hash;
  return `${github}/${to.endsWith("/") ? "tree" : "blob"}/main/${to}${hash}`;
}

// A phone stacks the cells of a row: in a table of three columns each value then needs the name of its column.
function label(table) {
  const names = [...table.matchAll(/<th\b[^>]*>([^]*?)<\/th>/g)].map(([, name]) => plain(name));
  if (names.length !== 3) return table;
  return table.replace(/<tr>[^]*?<\/tr>/g, (row) => {
    let column = 0;
    return row.replace(/<td\b/g, (cell) => (column++ ? `${cell} data-label="${names[column - 1]}"` : cell));
  });
}

function build(file, { page, title, nav = page }) {
  const slugger = new GithubSlugger(); // the same #anchors as on GitHub
  const marked = new Marked({
    walkTokens(token) {
      if (token.type === "link" || token.type === "image") token.href = target(token.href, file);
    },
    renderer: {
      heading({ tokens, depth }) {
        const html = this.parser.parseInline(tokens);
        const id = slugger.slug(plain(html).replace(/&#39;/g, "'").replace(/&quot;/g, '"').replace(/&amp;/g, "&").replace(/&lt;/g, "<").replace(/&gt;/g, ">"));
        return `<h${depth} id="${id}">${html}</h${depth}>\n`;
      },
    },
  });
  const html = marked
    .parse(read(file).replace(/<!--[^]*?-->/g, ""))
    .replace(/<table>[^]*?<\/table>/g, label)
    .replaceAll("<table>", '<div class="scroll" tabindex="0" role="region" aria-label="Table"><table>')
    .replaceAll("</table>", "</table></div>")
    .replace(/<p>(<img src="images\/diagrams[^>]*>)<\/p>/g, '<div class="diagram" tabindex="0" role="region" aria-label="Diagram">$1</div>')
    .replaceAll("<hr>\n", "")
    .replace(/<h2 id="contents">[^]*?(?=<h2 )/, ""); // the page has its own list

  // The title, then one section for what comes before the first <h2> and one for each <h2>.
  const [, top, name, rest] = html.match(/<h1 id="([^"]*)">([^]*?)<\/h1>\s*([^]*)/);
  const [intro, ...sections] = rest.split(/(?=<h2 )/);
  const section = (body) =>
    body.trim() && `<section class="section">\n<div class="container">\n${body.trim()}\n</div>\n</section>`;
  const contents = sections
    .map((body) => body.match(/<h2 id="([^"]*)">([^]*?)<\/h2>/))
    .map(([, id, text]) => `<li><a href="#${id}">${plain(text)}</a></li>`);

  const toc = contents.length > 2;
  return `<!doctype html>
<html lang="en">
  <head>
    <meta charset="UTF-8" />
    <meta name="viewport" content="width=device-width, initial-scale=1.0" />
    <title>${escape(title)} – Spectra</title>
    <meta name="description" content="${escape(title)}: a guide to the Spectra plotting library and app." />
    <meta name="theme-color" content="#262824" />
    <link rel="icon" href="images/site/icon.png" />
    <link rel="stylesheet" href="styles.css" />
  </head>
  <body id="top" class="docs-page guide">
    ${header.replace(`href="${nav}"`, `href="${nav}" aria-current="page"`)}

    <div class="page-hero" id="content">
      <div class="container">
        <div class="breadcrumb"><a href="index.html">Docs</a><span>/</span><span>${escape(title)}</span></div>
        <h1 id="${top}">${name}</h1>
        <p class="links"><a href="${github}/blob/main/${file}">Source of this page</a></p>
      </div>
    </div>

    <div class="layout${toc ? " with-toc" : ""}">
${toc ? `<nav class="toc" aria-label="On this page">\n<h2>On this page</h2>\n<ul>\n${contents.join("\n")}\n</ul>\n</nav>` : ""}
<main class="content">
${[intro, ...sections].map(section).filter(Boolean).join("\n")}
</main>
    </div>

    ${footer}
  </body>
</html>
`;
}

const out = new URL("docs/site/dist/guides/", root);
mkdirSync(out, { recursive: true });
for (const [file, guide] of Object.entries(guides)) writeFileSync(new URL(guide.page, out), build(file, guide));
console.log(`${Object.keys(guides).length} guides`);
