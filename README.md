# openmetrics-ui

A Logos UI module (`openmetrics_ui`, shown as **Metrics**) that gives Basecamp a
local Prometheus + Grafana for every running module, with a Logos Delivery
dashboard out of the box.

```
 modules (delivery_module, …)
        │  collectOpenMetricsText() / collectMetrics()
        ▼
 openmetrics module ── GET /metrics ──▶ Prometheus ──▶ Grafana ──▶ Metrics tab
        ▲                                  (local, 127.0.0.1)    (summary + Grafana)
        └── configured by this module's backend
```

When the tab opens, Basecamp starts its backend, the core module
`openmetrics_ui_backend` (`"backend": "module"` in `metadata.json`), which:

1. Lists every module in `ready` state through `modules_state` and probes each
   one for a metrics convention by calling it — `collectOpenMetricsText()`
   (scraped with `"format": "text"`) or `collectMetrics()` (`"format": "data"`).
   Method introspection returns nothing for universal modules over the current
   transport, so a call answered with the right shape (a string, or an object
   with a `metrics` array) is the signal. The list is
   re-checked every 5 s and a module is probed again when its process changes;
   when the set changes,
   [`openmetrics`](https://github.com/logos-co/openmetrics-module) is restarted
   with it. Decisions are logged to `logs/openmetrics_ui.log`.
2. Finds Prometheus and Grafana (see [Binaries](#binaries)), downloading the
   pinned upstream releases on first run.
3. Writes their configuration into the data directory, provisions a Prometheus
   datasource and the bundled dashboards, and runs both as child processes bound
   to `127.0.0.1`. They stop with the tab (and with the host process on Linux).
4. Shows a native summary of the Delivery node (peers, relay peers, messages,
   relay traffic, peer store, Kademlia, Mix pool, uptime) and the modules
   reporting, queried from Prometheus every 5 s, plus **Open in browser** for the
   full dashboards.

The tab does not embed Grafana: the view has no web view and opens no network
path of its own. It shows the native summary and opens Grafana in the browser.
The backend launches the browser: Basecamp's plugin sandbox blocks `http:` URLs
from QML, including `Qt.openUrlExternally`.

The view is built on the Logos design system (`Logos.Theme`, `Logos.Controls`,
`Logos.Layouts`) provided by the host, so it needs a host that bundles
`Logos.Layouts` and runs app backends as core modules: Basecamp 0.4.0 or later.

![Metrics tab in Basecamp](docs/basecamp.png)

Every series carries a `module="<name>"` label (added by openmetrics), so the
dashboards select a module with the **Module** variable.

## Dashboards

| Dashboard | Contents |
|-----------|----------|
| **Logos Delivery** (`logos-delivery`, home) | Node overview, connectivity, relay traffic and message rates, Store/Filter/Lightpush, discovery (Kademlia, service discovery, peer exchange), Mix, RLN, process stats. Derived from logos-delivery's `apps/logos_delivery_node/docker/monitoring` dashboard, ported to the `logos_delivery_*` metric names and the metrics the module emits today. |
| **Logos Modules** (`logos-modules`) | Scrape health, which modules report, series per module, memory/CPU and the metric families of the selected module. |

![Logos Delivery dashboard](docs/grafana-delivery.png)

The JSON lives in [`src/dashboards/`](src/dashboards) and is compiled into the
plugin. Dashboards are re-provisioned on every start; edits made in Grafana
persist until then — export the JSON to keep them.

Grafana allows anonymous read access. To edit dashboards permanently or manage
Grafana, sign in as `admin` / `admin` (the stack only listens on `127.0.0.1`).

## Binaries

Prometheus and Grafana are resolved in this order:

| Order | Source |
|-------|--------|
| 1 | `OPENMETRICS_UI_PROMETHEUS` / `OPENMETRICS_UI_GRAFANA` — path to the binary (`OPENMETRICS_UI_GRAFANA_HOME` overrides Grafana's home path) |
| 2 | A previous download in `<data dir>/bin/` |
| 3 | `prometheus` / `grafana` on `PATH` (a Nix-provided Grafana works: its home is found under `share/grafana`) |
| 4 | Download of the pinned release: Prometheus 3.16.0 from GitHub, Grafana OSS 13.3.2 from `dl.grafana.com` (Linux/macOS/Windows, amd64/arm64) |

The first run downloads ~100 MB (Prometheus) and ~450 MB (Grafana) with
`curl` and unpacks them with `tar`; the tab shows progress. To skip the
download, put the tools on `PATH`, e.g.

```bash
nix shell nixpkgs#prometheus nixpkgs#grafana
```

## Data directory

`~/.local/share/logos/openmetrics_ui` on Linux,
`~/Library/Application Support/logos/openmetrics_ui` on macOS (override with
`OPENMETRICS_UI_DATA_DIR`):

```
bin/                 downloaded Prometheus / Grafana
prometheus/          prometheus.yml + TSDB (15 days / 2 GB retention)
grafana/             grafana.ini, provisioning/, dashboards/, data/
logs/                openmetrics_ui.log (discovery), prometheus.log, grafana.log
```

It is the same folder the backend used when it ran in `ui-host`, so an earlier
download and the Prometheus history stay. If it cannot be created, the backend
uses its own module data folder (`module_data/openmetrics_ui_backend/` in the
Basecamp profile).

## Ports

| Service | Preferred port | URL |
|---------|----------------|-----|
| openmetrics | 9464 | `http://127.0.0.1:9464/metrics` |
| Prometheus | 9465 | `http://127.0.0.1:9465` |
| Grafana | 9466 | `http://127.0.0.1:9466` |

A busy port is skipped for the next free one; the **Services** card in the tab shows the
URLs in use.

## Build and run

```bash
nix build            # the plugin
nix build .#lgx      # a .lgx package for Basecamp
nix build .#install  # an install root for Basecamp's --module

# In Basecamp's standalone mode, with openmetrics installed beside it
# (Basecamp master, or LOGOS_BASECAMP=github:logos-co/logos-basecamp/<rev>;
# no other modules loaded, so no Delivery data):
QT_QUICK_BACKEND=software QT_XCB_GL_INTEGRATION=none nix run .

nix run .#ui-tests   # tests/*.mjs against that Basecamp
```

To see Delivery metrics, run it next to an app that starts a Delivery node, e.g.
the Delivery demo:

```bash
QT_QUICK_BACKEND=software QT_XCB_GL_INTEGRATION=none \
  nix run . -- --app delivery_demo=github:logos-co/logos-delivery-demo
```

Create a node in the **Delivery Demo** tab, then open **Metrics**.

On a remote Linux VM, Grafana listens on the VM's `127.0.0.1`; forward it to
open it locally: `ssh -L 9466:127.0.0.1:9466 <vm>`.

### Installing into an existing Basecamp

`openmetrics_ui` depends on the `openmetrics` core module, which is published
in the [`logos-modules-dev`](https://github.com/logos-co/logos-modules-dev)
catalog but not in the release catalog. Install it first (from that catalog,
or from a local package), then this module:

```bash
nix build github:logos-co/openmetrics-module#lgx-portable -o openmetrics-lgx-portable
nix build .#lgx-portable -o openmetrics-ui-lgx-portable
```

Use `#lgx` instead of `#lgx-portable` for a Basecamp built from source
(`nix run github:logos-co/logos-basecamp`).

## Module contract

The view talks to its backend through [`src/openmetrics_ui.rep`](src/openmetrics_ui.rep):

| PROP | Meaning |
|------|---------|
| `state` | `starting`, `downloading`, `running`, `stopped` or `error` |
| `statusText` | Human-readable progress or error |
| `grafanaUrl` / `prometheusUrl` / `metricsUrl` | Local endpoints, empty until up |
| `scrapedModules` | JSON array of `{name, format}` currently scraped |
| `summary` | JSON with the Delivery stats and `{name, series}` per reporting module |
| `dataDir`, `versions` | Where state lives; tool versions in use |

| SLOT | Effect |
|------|--------|
| `restart()` | Stop and start the whole stack |
| `stop()` | Stop Prometheus, Grafana and openmetrics |
| `rescan()` | Probe every module again now |
| `openDashboard(uid)` | Open a Grafana dashboard in the system browser (`open` / `xdg-open` / `rundll32`) |

## Making a module show up

Implement one of the openmetrics conventions in the module (see the
[openmetrics README](https://github.com/logos-co/openmetrics-module#how-modules-expose-metrics)):

```cpp
std::string collectOpenMetricsText();   // already-rendered exposition text
LogosMap collectMetrics();              // structured {"metrics": [...]}
```

Nothing needs to be configured here: once the module is loaded, it appears in
the tab header within a few seconds and its series are in Prometheus.
