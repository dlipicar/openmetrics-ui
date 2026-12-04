// When its data directory cannot be created, the backend falls back to its own
// data folder (module_data/openmetrics_ui_backend/...) and never to a shared
// temp directory, where another user could leave binaries for it to run.
// Run with `nix run .#ui-tests`.
import { chmodSync, mkdirSync, mkdtempSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

const work = mkdtempSync(join(tmpdir(), "openmetrics-ui-fallback-"));
// Under a regular file, so it can never be created.
writeFileSync(join(work, "file"), "");
process.env.OPENMETRICS_UI_DATA_DIR = join(work, "file", "data");
// Stand-ins that never become healthy: nothing is downloaded or run for real.
const tools = join(work, "tools");
mkdirSync(join(work, "grafana-home"), { recursive: true });
mkdirSync(tools, { recursive: true });
for (const kind of ["prometheus", "grafana"]) {
  writeFileSync(join(tools, kind), `#!/bin/sh\nexec "${process.execPath}" -e "setInterval(() => {}, 1e9)"\n`);
  chmodSync(join(tools, kind), 0o755);
}
process.env.OPENMETRICS_UI_PROMETHEUS = join(tools, "prometheus");
process.env.OPENMETRICS_UI_GRAFANA = join(tools, "grafana");
process.env.OPENMETRICS_UI_GRAFANA_HOME = join(work, "grafana-home");

const root = process.env.LOGOS_QT_MCP || new URL("../result-mcp", import.meta.url).pathname;
const { test, run } = await import(resolve(root, "test-framework/framework.mjs"));

async function view(app, expression) {
  const match = ((await app.findByProperty("objectName", "openmetricsUi")).matches ?? [])[0];
  if (!match) throw new Error("no openmetricsUi");
  const res = await app.inspector.send("evaluate", { objectId: match.id, expression });
  if (res.error) throw new Error(res.error);
  return res.result;
}

test("data dir fallback: the backend's own data folder, not a temp dir", async (app) => {
  const own = join(process.env.BASECAMP_TEST_USER_DIR, "module_data", "openmetrics_ui_backend");
  let dataDir;
  await app.waitFor(async () => {
    dataDir = await view(app, "ready && backend ? backend.dataDir : ''");
    if (!dataDir || dataDir === process.env.OPENMETRICS_UI_DATA_DIR) throw new Error(`dataDir: ${dataDir}`);
  }, { timeout: 60000, interval: 500, description: "the backend to pick its data folder" });
  if (!dataDir.startsWith(own + "/")) throw new Error(`dataDir ${dataDir} is not under ${own}`);
});

run();
