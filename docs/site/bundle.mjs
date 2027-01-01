// Bundles the tabs into dist/tabs.js:  npm ci && npm run build
import { readFileSync, readdirSync, writeFileSync } from "node:fs";
import { build } from "esbuild";

const { metafile } = await build({
  entryPoints: ["tabs.jsx"],
  outdir: "dist",
  bundle: true,
  minify: true,
  format: "esm",
  target: "es2022",
  jsx: "automatic",
  define: { "process.env.NODE_ENV": '"production"' },
  // The only CSS in the package is that of its formula renderer, which the tabs do not use.
  loader: { ".css": "empty" },
  legalComments: "none",
  metafile: true,
});

// The licence of every package that ended up in the bundle goes next to it.
const used = metafile.outputs["dist/tabs.js"].inputs;
const packages = new Set(
  Object.keys(used)
    .filter((file) => used[file].bytesInOutput > 0)
    .map((file) => file.match(/^node_modules\/(?:@[^/]+\/)?[^/]+/)?.[0])
    .filter(Boolean),
);
const texts = [...packages].sort().map((dir) => {
  const { name, version, license } = JSON.parse(readFileSync(`${dir}/package.json`, "utf8"));
  const file = readdirSync(dir).find((entry) => /^licen[cs]e/i.test(entry));
  return `${name} ${version} (${license})\n\n${file ? readFileSync(`${dir}/${file}`, "utf8").trim() : "No licence file in the package."}\n`;
});
writeFileSync("dist/tabs.js.LICENSES.txt", texts.join(`\n${"-".repeat(72)}\n\n`));
