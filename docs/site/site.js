// Copy buttons, and the tabs of the code samples. The pages are complete without this file.

for (const code of document.querySelectorAll("pre, .cmd-block")) {
  const button = document.createElement("button");
  button.className = "copy";
  button.type = "button";
  button.textContent = "Copy";
  button.addEventListener("click", async () => {
    try {
      await navigator.clipboard.writeText(code.innerText.replaceAll("\u00a0", " ").trim());
      button.textContent = "Copied";
    } catch {
      button.textContent = "Press Ctrl+C";
      getSelection().selectAllChildren(code);
    }
    setTimeout(() => (button.textContent = "Copy"), 2000);
  });
  const box = document.createElement("div");
  box.className = "code";
  code.replaceWith(box);
  box.append(code, button);
  // A long line scrolls inside its box: let the keyboard do it too.
  if (code.scrollWidth > code.clientWidth) code.tabIndex = 0;
}

for (const box of document.querySelectorAll(".diagram-feature-canvas")) {
  if (box.scrollWidth > box.clientWidth) box.tabIndex = 0;
}

// On a phone the navigation is a strip that scrolls: show the page we are on.
const current = document.querySelector(".axis-nav [aria-current]");
if (current) current.parentElement.scrollLeft = current.offsetLeft - current.parentElement.offsetLeft - 60;

// The tabs are some 90 KB, so they are fetched only when a reader gets near them.
const near = new IntersectionObserver(
  (entries) => {
    for (const { isIntersecting, target } of entries) {
      if (!isIntersecting) continue;
      near.unobserve(target);
      import("./dist/tabs.js").then(({ makeTabs }) => makeTabs(target)).catch(console.warn);
    }
  },
  { rootMargin: "800px" },
);
document.querySelectorAll(".samples").forEach((block) => near.observe(block));
