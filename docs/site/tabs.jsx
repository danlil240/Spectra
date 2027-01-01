// Turns <div class="samples"> with one <section data-tab="Name"> per language into tabs.
import { createTheme, Tabs, TabsContent, TabsList, TabsTrigger, ThemeProvider } from "@openuidev/react-components";
import { flushSync } from "react-dom";
import { createRoot } from "react-dom/client";

const theme = createTheme({ interactiveAccentDefault: "#ec967d" });

function Samples({ samples, label }) {
  return (
    <ThemeProvider mode="dark" darkTheme={theme} cssSelector=".samples">
      <Tabs defaultValue={samples[0].name}>
        <TabsList aria-label={label}>
          {samples.map(({ name }) => <TabsTrigger key={name} value={name} text={name} />)}
        </TabsList>
        {samples.map(({ name, nodes }) => (
          // All samples stay in the page, so that their links and copy buttons go on working.
          <TabsContent key={name} value={name} forceMount>
            <div ref={(box) => box?.append(...nodes)} />
          </TabsContent>
        ))}
      </Tabs>
    </ThemeProvider>
  );
}

export function makeTabs(block) {
  const samples = [...block.querySelectorAll(":scope > [data-tab]")].map((section) => ({
    name: section.dataset.tab,
    // The tab has the name already, so the heading is not repeated.
    nodes: [...section.children].filter((child) => child.tagName !== "H3"),
  }));
  if (samples.length < 2) return;
  const host = document.createElement("div");
  flushSync(() => createRoot(host).render(<Samples samples={samples} label={block.dataset.label ?? "Language"} />));
  block.replaceChildren(host);
}
