import { resolve } from "node:path";

const root = process.env.LOGOS_QT_MCP || new URL("../result-mcp", import.meta.url).pathname;
const { test, run } = await import(resolve(root, "test-framework/framework.mjs"));

test("openmetrics_ui: loads the view", async (app) => {
  await app.waitFor(
    async () => { await app.expectTexts(["Metrics", "Open in browser", "Restart"]); },
    { timeout: 20000, interval: 500, description: "view to load" }
  );
});

test("openmetrics_ui: backend starts the stack", async (app) => {
  await app.waitFor(
    async () => { await app.expectTexts(["OpenMetrics http://127.0.0.1:9464/metrics"]); },
    { timeout: 30000, interval: 500, description: "backend to pick ports and start openmetrics" }
  );
});

run();
