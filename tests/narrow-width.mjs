// At a phone's width every state of the view fits: nothing passes the view's
// right edge or the card it sits in; the bar's actions fold into its ⋯ menu,
// and that menu and the dashboard picker open as sheets in a phone-wide window.
// Widened again, the actions are back in the bar. Every test file shares one
// window size, so this narrows the view itself. Run with `nix run .#ui-tests`.
//
// Prometheus and Grafana are stand-ins written below; Prometheus answers with
// one Delivery node whose version, the node's own text, is long, and exits on
// start while FAIL exists (the error state).
import { chmodSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

const work = mkdtempSync(join(tmpdir(), "openmetrics-ui-narrow-"));
const tools = join(work, "tools");
mkdirSync(join(work, "grafana-home"), { recursive: true });
mkdirSync(tools, { recursive: true });
const FAIL = join(work, "fail");
const VERSION = "v0.37.1-rc.2+build.20261203.0123456789abcdef";
const service = join(tools, "fake-service.mjs");
writeFileSync(service, `
import { createServer } from "node:http";
import { existsSync, readFileSync } from "node:fs";
const [kind, ...args] = process.argv.slice(2);
if (kind === "prometheus" && existsSync(${JSON.stringify(FAIL)})) process.exit(1);
const port = kind === "prometheus"
  ? Number(args.find((a) => a.startsWith("--web.listen-address=")).split(":").pop())
  : Number(/^http_port\\s*=\\s*(\\d+)/m.exec(readFileSync(args[args.indexOf("--config") + 1], "utf8"))[1]);
function answer(query) {
  const now = Date.now() / 1000;
  if (query.startsWith("count by (module)"))
    return [{ metric: { module: "delivery_module" }, value: [now, "412"] }];
  if (query.startsWith("logos_delivery_version"))
    return [{ metric: { version: ${JSON.stringify(VERSION)} }, value: [now, "1"] }];
  return query.startsWith("libp2p_peers{") ? [{ metric: {}, value: [now, "12"] }] : [];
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
process.env.OPENMETRICS_UI_PROMETHEUS = join(tools, "prometheus");
process.env.OPENMETRICS_UI_GRAFANA = join(tools, "grafana");
process.env.OPENMETRICS_UI_GRAFANA_HOME = join(work, "grafana-home");
process.env.OPENMETRICS_UI_DATA_DIR = join(work, "data");

const root = process.env.LOGOS_QT_MCP || new URL("../result-mcp", import.meta.url).pathname;
const { test, run } = await import(resolve(root, "test-framework/framework.mjs"));

// What the app gets in a 390 px window beside Basecamp's sidebar.
const PHONE = 290;
const WIDE = 1100;

// Evaluated in the context of the view's root, so its ids resolve.
async function view(app, expression) {
  const match = ((await app.findByProperty("objectName", "openmetricsUi")).matches ?? [])[0];
  if (!match) throw new Error("no openmetricsUi");
  const res = await app.inspector.send("evaluate", { objectId: match.id, expression });
  if (res.error) throw new Error(res.error);
  return res.result;
}

async function until(app, expression, what, timeout = 30000) {
  let last;
  await app.waitFor(async () => {
    last = await view(app, expression);
    if (last !== true) throw new Error(`${what}: ${await view(app, "stackState + ' ' + statusText")}`);
  }, { timeout, interval: 300, description: what });
}

// The outermost visible items whose right edge passes the view's, or the right
// edge of the bordered box they sit in. A sideways scroller's content is its own.
const PAST_THE_EDGE = `(function () {
  var out = [];
  function name(it) { return String(it).replace(/\\(0x.*$/, "").replace(/_QMLTYPE_\\d+/, ""); }
  function walk(it, limit, box) {
    if (!it || !it.visible || it.width <= 0) return;
    var right = it.mapToItem(root, 0, 0).x + it.width;
    if (right > limit + 1) {
      out.push(name(it) + (it.text !== undefined ? " '" + it.text + "'" : "") + " to " + Math.round(right)
               + " past " + box + " at " + Math.round(limit));
      return;
    }
    if (it.contentWidth !== undefined && it.flickableDirection !== undefined && it.contentWidth > it.width + 1)
      return;
    var bordered = it.border !== undefined && it.border.width > 0;
    for (var i = 0; i < it.children.length; i++)
      walk(it.children[i], bordered ? right : limit, bordered ? name(it) : box);
  }
  walk(root, root.width, "the view");
  return JSON.stringify(out);
})()`;

// Text that is cut: the version, the Grafana sign-in note, the data path.
const CUT = `(function () {
  var out = [], seen = 0;
  function walk(it) {
    if (!it || !it.visible) return;
    if (typeof it.text === "string" && it.truncated !== undefined
        && (it.text.indexOf(${JSON.stringify(VERSION)}) >= 0 || it.text.indexOf("admin / admin") >= 0
            || it.text.indexOf("Data in ") === 0)) {
      ++seen;
      if (it.truncated) out.push("'" + it.text + "'");
    }
    for (var i = 0; i < it.children.length; i++) walk(it.children[i]);
  }
  walk(root);
  return JSON.stringify({ seen: seen, cut: out });
})()`;

async function nothingCut(app, what) {
  let res;
  await app.waitFor(async () => {
    res = JSON.parse(await view(app, CUT));
    if (res.seen < 3) throw new Error(`only ${res.seen} of the version, the sign-in note and the data path shown`);
    if (res.cut.length) throw new Error("cut: " + res.cut.join(", "));
  }, { timeout: 5000, interval: 250, description: `${what}: nothing cut` });
}

async function nothingPastTheEdge(app, what) {
  let past = [];
  await app.waitFor(async () => {
    past = JSON.parse(await view(app, PAST_THE_EDGE));
    if (past.length) throw new Error(past.join(", "));
  }, { timeout: 5000, interval: 250, description: `${what} inside the view` });
}

test("narrow width: the stack runs, with a Delivery node", async (app) => {
  await until(app, `stackState === "running" && delivery !== null && delivery.peers === 12`,
              "the stack running with a Delivery node", 60000);
});

test("narrow width: the dashboard picker is a dropdown beside a wide page", async (app) => {
  await view(app, `root.width = ${WIDE}`);
  await until(app, "!barActions.folded && picker.visible", "the picker in the bar");
  await view(app, "picker.popup.open()");
  try {
    await until(app, "picker.popup.visible", "the picker open", 5000);
    if (await view(app, "picker.sheet") !== false) throw new Error("a sheet beside a wide page");
  } finally {
    await view(app, "picker.popup.close()");
  }
});

// A select measures its window's overlay, so that is what is narrowed here.
test("narrow width: in a phone-wide window the dashboard picker is a sheet", async (app) => {
  const full = await view(app, "Overlay.overlay.width");
  await view(app, "Overlay.overlay.width = 360");
  try {
    await view(app, "picker.popup.open()");
    await until(app, "picker.popup.visible && picker.sheet", "the picker as a sheet", 5000);
  } finally {
    await view(app, `picker.popup.close(); Overlay.overlay.width = ${full}`);
  }
});

// Folded beside a page that is not a phone's, the menu is a dropdown: wide
// enough for its items.
test("narrow width: folded on a wider page, the bar's menu fits its items", async (app) => {
  await view(app, "root.width = 450");
  await until(app, "barActions.folded && bar.menu === barMenu", "the actions folded into ⋯");
  await view(app, "barMenu.popupUnder(bar.moreButtonItem)");
  try {
    await until(app, "barMenu.visible && !barMenu.sheet", "the menu as a dropdown", 5000);
    const cut = JSON.parse(await view(app, `(function () {
      var out = [];
      for (var i = 0; i < barMenu.count; ++i) {
        var item = barMenu.itemAt(i);
        if (item.contentItem.implicitWidth > item.availableWidth + 0.5) out.push(item.text);
      }
      return JSON.stringify(out);
    })()`));
    if (cut.length) throw new Error("cut: " + cut.join(", "));
  } finally {
    await view(app, "barMenu.close()");
  }
});

test("narrow width: at a phone's width the bar's actions fold into its menu", async (app) => {
  await view(app, `root.width = ${PHONE}`);
  await until(app, "barActions.folded && bar.menu === barMenu", "the actions folded into ⋯");
  await nothingPastTheEdge(app, "the running stack");
});

test("narrow width: at a phone's width the version, the sign-in note and the data path are whole", async (app) => {
  await nothingCut(app, "the running stack");
});

test("narrow width: in a phone-wide window the bar's menu is a sheet", async (app) => {
  const full = await view(app, "Overlay.overlay.width");
  await view(app, "Overlay.overlay.width = 360");
  try {
    await view(app, "barMenu.popupUnder(bar.moreButtonItem)");
    await until(app, "barMenu.visible && barMenu.sheet", "the menu as a sheet", 5000);
    if (await view(app, "barMenu.width") !== 360) throw new Error("not the window's width");
  } finally {
    await view(app, `barMenu.close(); Overlay.overlay.width = ${full}`);
  }
});

test("narrow width: stopped, it fits a phone", async (app) => {
  await view(app, "backend.stop()");
  await until(app, `stackState === "stopped"`, "stopped");
  await nothingPastTheEdge(app, "the stopped stack");
});

test("narrow width: failed, it fits a phone", async (app) => {
  writeFileSync(FAIL, "");
  await view(app, "restart()");
  await until(app, `stackState === "error"`, "the error");
  await nothingPastTheEdge(app, "the error");
  rmSync(FAIL);
});

test("narrow width: widened again, the actions are back in the bar", async (app) => {
  await view(app, "restart()");
  await until(app, `stackState === "running" && delivery !== null`, "running again", 60000);
  await view(app, `root.width = ${WIDE}`);
  await until(app, "!barActions.folded && bar.menu === null", "the actions in the bar");
  await nothingPastTheEdge(app, "the running stack");
  await nothingCut(app, "the running stack");
});

run();
