// The backend runs as the core module openmetrics_ui_backend ("backend": "module"):
// it is loaded and restricted to this app, keeps its files where the ui-host
// backend kept them, reaches Prometheus over the network, and "Open in browser"
// is still launched by the backend. Run with `nix run .#ui-tests`.
//
// Prometheus, Grafana and the browser are stand-ins written below, so nothing
// is downloaded and no browser opens.
import { chmodSync, existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { randomBytes } from "node:crypto";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

const work = mkdtempSync(join(tmpdir(), "openmetrics-ui-"));
const tools = join(work, "tools");
const bin = join(work, "bin");
const grafanaHome = join(work, "grafana-home");
for (const dir of [tools, bin, grafanaHome]) mkdirSync(dir, { recursive: true });

// Answers Prometheus' and Grafana's health checks, and Prometheus queries with
// one Delivery node, so the summary has something to show.
const service = join(tools, "fake-service.mjs");
writeFileSync(service, `
import { createServer } from "node:http";
import { readFileSync } from "node:fs";
const [kind, ...args] = process.argv.slice(2);
const port = kind === "prometheus"
  ? Number(args.find((a) => a.startsWith("--web.listen-address=")).split(":").pop())
  : Number(/^http_port\\s*=\\s*(\\d+)/m.exec(readFileSync(args[args.indexOf("--config") + 1], "utf8"))[1]);
const values = { libp2p_peers: "12", logos_delivery_peer_store_size: "40", mix_pool_size: "3" };
function answer(query) {
  const now = Date.now() / 1000;
  if (query.startsWith("count by (module)"))
    return [{ metric: { module: "delivery_module" }, value: [now, "412"] }];
  if (query.startsWith("logos_delivery_version"))
    return [{ metric: { version: "v0.37.1" }, value: [now, "1"] }];
  const name = Object.keys(values).find((k) => query.startsWith(k + "{"));
  return name ? [{ metric: {}, value: [now, values[name]] }] : [];
}
createServer((req, res) => {
  const url = new URL(req.url, "http://127.0.0.1");
  res.setHeader("content-type", "application/json");
  res.end(url.pathname === "/api/v1/query"
    ? JSON.stringify({ status: "success", data: { resultType: "vector", result: answer(url.searchParams.get("query") || "") } })
    : "{}");
}).listen(port, "127.0.0.1");
process.on("SIGTERM", () => process.exit(0));
`);
for (const kind of ["prometheus", "grafana"]) {
  const file = join(tools, kind);
  writeFileSync(file, `#!/bin/sh\nexec "${process.execPath}" "${service}" ${kind} "$@"\n`);
  chmodSync(file, 0o755);
}

// The browser launcher the backend runs on Linux: records what it was given.
const BROWSER_LOG = join(work, "browser.log");
const MARKER = randomBytes(8).toString("hex");
writeFileSync(join(bin, "xdg-open"),
  `#!/bin/sh\nprintf '%s %s\\n' "$OPENMETRICS_UI_TEST_MARKER" "$*" >> "${BROWSER_LOG}"\n`);
chmodSync(join(bin, "xdg-open"), 0o755);

// The app and its backend inherit this environment.
process.env.OPENMETRICS_UI_PROMETHEUS = join(tools, "prometheus");
process.env.OPENMETRICS_UI_GRAFANA = join(tools, "grafana");
process.env.OPENMETRICS_UI_GRAFANA_HOME = grafanaHome;
process.env.OPENMETRICS_UI_TEST_MARKER = MARKER;
process.env.PATH = `${bin}:${process.env.PATH}`;
// Where the ui-host backend kept its files on Linux: <XDG_DATA_HOME>/logos/openmetrics_ui.
process.env.XDG_DATA_HOME = join(work, "data");
const DATA_DIR = join(process.env.XDG_DATA_HOME, "logos", "openmetrics_ui");

const root = process.env.LOGOS_QT_MCP || new URL("../result-mcp", import.meta.url).pathname;
const { test, run } = await import(resolve(root, "test-framework/framework.mjs"));

const APP = "openmetrics_ui";
const BACKEND = `${APP}_backend`;
const linux = process.platform === "linux";

function sessionLog() {
  const logs = join(process.env.BASECAMP_TEST_USER_DIR, "logs");
  const file = readdirSync(logs).filter((f) => /^basecamp_.*\.log$/.test(f)).sort().pop();
  if (!file) throw new Error(`no session log in ${logs}`);
  return readFileSync(join(logs, file), "utf8");
}

// Evaluated in the context of the view's root, so its properties resolve.
async function view(app, expression) {
  const match = ((await app.findByProperty("objectName", "openmetricsUi")).matches ?? [])[0];
  if (!match) throw new Error("no openmetricsUi");
  const res = await app.inspector.send("evaluate", { objectId: match.id, expression });
  if (res.error) throw new Error(res.error);
  return res.result;
}

test("backend module: the stack runs", async (app) => {
  let state;
  await app.waitFor(async () => {
    state = await view(app, "stackState");
    if (state !== "running") throw new Error(`stackState: ${state}`);
  }, { timeout: 60000, interval: 500, description: `the stack to run (last: ${state})` });
});

test("backend module: loaded as a core module, restricted to the app", async () => {
  const log = sessionLog();
  const restricted = log.indexOf(`Restricted ${BACKEND} to ${APP}`);
  const loaded = log.indexOf(`Module loaded: ${BACKEND}`);
  if (restricted < 0) throw new Error("no restriction line in the session log");
  if (loaded < 0) throw new Error("no load line for the backend in the session log");
  if (restricted > loaded) throw new Error("the backend was loaded before its restriction");
});

test("backend module: no ui-host deprecation for the app", async () => {
  const hit = sessionLog().split("\n").find((l) => l.includes("DEPRECATED") && l.includes(APP));
  if (hit) throw new Error(`deprecation logged: ${hit}`);
});

test("backend module: its files stay where the ui-host backend kept them", async (app) => {
  if (!linux) return;
  const dataDir = await view(app, "backend.dataDir");
  if (dataDir !== DATA_DIR) throw new Error(`dataDir ${dataDir}, want ${DATA_DIR}`);
  for (const f of ["prometheus/prometheus.yml", "grafana/grafana.ini"])
    if (!existsSync(join(DATA_DIR, f))) throw new Error(`${f} is not in ${DATA_DIR}`);
});

test("backend module: the summary comes from Prometheus", async (app) => {
  await app.waitFor(async () => {
    const peers = await view(app, "delivery ? delivery.peers : -1");
    if (Number(peers) !== 12) throw new Error(`delivery.peers: ${peers}`);
  }, { timeout: 20000, interval: 500, description: "the Delivery summary" });
  await app.expectTexts(["Connected peers", "12"]);
});

test("backend module: it does not probe itself for metrics", async () => {
  const log = readFileSync(join(DATA_DIR, "logs", "openmetrics_ui.log"), "utf8");
  const hit = log.split("\n").find((l) => l.includes(`probe ${BACKEND}`));
  if (hit) throw new Error(`probed itself: ${hit}`);
});

test("backend module: Open in browser is launched by the backend", async (app) => {
  // macOS runs `open` and Windows `rundll32`: only the Linux launcher is stood in for.
  if (!linux) return;
  await app.click("Open in browser");
  let line = "";
  await app.waitFor(async () => {
    line = existsSync(BROWSER_LOG) ? readFileSync(BROWSER_LOG, "utf8").trim() : "";
    if (!line) throw new Error("the browser was not launched");
  }, { timeout: 10000, interval: 300, description: "the browser launcher to run" });
  const [marker, url] = line.split(" ");
  if (marker !== MARKER) throw new Error(`launched without the app's environment: ${line}`);
  if (!/^http:\/\/127\.0\.0\.1:\d+\/d\/logos-delivery\?orgId=1&refresh=10s$/.test(url))
    throw new Error(`launched with ${url}`);
});

run();
