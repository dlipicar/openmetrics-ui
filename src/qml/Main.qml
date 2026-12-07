import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls
import Logos.Layouts

// Logos Metrics UI v2 — Sandboxed Qt-free C++20 `openmetrics_ui_backend` over LogosQmlBridge v2.
// Zero `QProcess` spawning, zero `curl | tar` binary downloads (SEC-0010).
Rectangle {
    id: root
    objectName: "openmetricsUi"
    color: Theme.palette.background

    readonly property string moduleName: "openmetrics_ui"
    readonly property var backend: typeof logos !== "undefined" && logos ? logos.module(moduleName) : null
    readonly property var targetsModel: typeof logos !== "undefined" && logos
        ? logos.model(moduleName, "targets", true) : null
    readonly property var metricsModel: typeof logos !== "undefined" && logos
        ? logos.model(moduleName, "metrics", true) : null

    property bool ready: backend !== null && typeof logos !== "undefined" && logos
        ? logos.isViewModuleReady(moduleName) : false
    property string externalDashboardUrl: "http://127.0.0.1:3000"
    property var historySeries: []
    property string statusBanner: ""

    readonly property bool exporterRunning: ready && backend ? !!backend.running : false
    readonly property string scrapeUrl: ready && backend ? (backend.scrapeUrl || "") : ""
    readonly property int pollIntervalMs: ready && backend ? Number(backend.pollIntervalMs || 5000) : 5000
    readonly property int targetsTotal: ready && backend ? Number(backend.targetsTotal || 0) : 0
    readonly property int samplesTotal: ready && backend ? Number(backend.samplesTotal || 0) : 0
    readonly property real margin: Theme.pageMargin(width)

    function formatErr(err, fallback) {
        if (!err) return fallback
        if (typeof err === "string") return err
        const f = err.failure || err.error || err
        if (typeof f === "string") return f
        const msg = (f && (f.detail || f.message || f.reason || f.code)) || (err.detail || err.message || err.reason || err.code)
        return msg ? String(msg) : fallback
    }

    function refreshAll() {
        if (!root.ready || !root.backend || typeof logos === "undefined" || !logos)
            return
        logos.watch(root.backend.refreshInfo(), function () {
            root.statusBanner = ""
        }, function (err) {
            root.statusBanner = root.formatErr(err, "Failed to refresh info")
        })
        logos.watch(root.backend.scrapeNow(), function () {
            root.statusBanner = ""
            root.refreshHistory()
        }, function (err) {
            root.statusBanner = root.formatErr(err, "Scrape failed")
        })
    }

    function refreshHistory() {
        if (!root.ready || !root.backend || typeof logos === "undefined" || !logos)
            return
        logos.watch(
            root.backend.historySnapshot({ max_points: 60 }),
            function (snap) {
                root.historySeries = (snap && snap.series) ? snap.series.slice(0, 6) : []
            },
            function () {}
        )
    }

    function toggleExporter() {
        if (!root.ready || !root.backend || typeof logos === "undefined" || !logos)
            return
        const call = root.exporterRunning ? root.backend.stopExporter() : root.backend.startExporter()
        logos.watch(call, function () {
            root.statusBanner = ""
            root.refreshAll()
        }, function (err) {
            root.statusBanner = (err && (err.detail || err.message || err.code)) || "Exporter toggle failed"
        })
    }

    function copyScrapeEndpoint() {
        if (!root.scrapeUrl || typeof logos === "undefined" || !logos)
            return
        logos.request("copyToClipboard", { text: root.scrapeUrl }, function () {})
    }

    function openExternalDashboard() {
        const url = externalUrlField.text.trim() || root.externalDashboardUrl
        if (!url || typeof logos === "undefined" || !logos)
            return
        logos.request("openUrl", { url: url }, function (env) {
            if (env && !env.ok)
                root.statusBanner = "Could not open external dashboard URL"
        })
    }

    Timer {
        id: pollTimer
        interval: Math.max(500, root.pollIntervalMs)
        repeat: true
        running: root.ready && root.exporterRunning
        onTriggered: root.refreshAll()
    }

    Connections {
        target: typeof logos !== "undefined" && logos ? logos : null
        ignoreUnknownSignals: true

        function onViewModuleReadyChanged(mod, isReady) {
            if (mod !== root.moduleName)
                return
            root.ready = isReady && root.backend !== null
            if (root.ready)
                root.refreshAll()
        }

        function onViewModuleCrashed(mod) {
            if (mod !== root.moduleName)
                return
            root.ready = false
            root.statusBanner = "openmetrics_ui_backend disconnected"
        }
    }

    Component.onCompleted: {
        if (root.ready)
            root.refreshAll()
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        LogosPageBar {
            id: bar
            Layout.fillWidth: true
            leading: RowLayout {
                spacing: Theme.spacing.medium
                LogosText {
                    text: "Metrics"
                    font.pixelSize: bar.titleItem.font.pixelSize
                    font.weight: bar.titleItem.font.weight
                }
                LogosBadge {
                    text: root.exporterRunning ? "running" : (root.ready ? "stopped" : "connecting")
                    color: root.exporterRunning ? Theme.palette.success : Theme.palette.textSecondary
                }
            }
            actions: [
                RowLayout {
                    spacing: Theme.spacing.small

                    LogosButton {
                        objectName: "scrapeNowButton"
                        text: "Scrape now"
                        compact: true
                        enabled: root.ready
                        onClicked: root.refreshAll()
                    }
                    LogosButton {
                        objectName: "toggleExporterButton"
                        text: root.exporterRunning ? "Stop exporter" : "Start exporter"
                        variant: root.exporterRunning ? LogosButton.Variant.Secondary : LogosButton.Variant.Primary
                        compact: true
                        enabled: root.ready
                        onClicked: root.toggleExporter()
                    }
                }
            ]
        }

        LogosScrollView {
            id: scroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth

            ColumnLayout {
                width: scroll.availableWidth - 2 * root.margin
                x: root.margin
                y: root.margin
                spacing: Theme.spacing.xlarge

                LogosText {
                    visible: root.statusBanner !== "" || (root.ready && root.backend && root.backend.lastError !== "")
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.palette.error
                    text: root.statusBanner !== "" ? root.statusBanner : (root.backend ? root.backend.lastError : "")
                }

                // ── Module Summary Cards ─────────────────────────────────────
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing.medium

                    LogosText {
                        text: "Module Summaries"
                        font.pixelSize: Theme.typography.subtitleText
                        font.weight: Theme.typography.weightBold
                    }

                    LogosCardGrid {
                        Layout.fillWidth: true
                        maximumColumns: 4
                        maximumWidth: width

                        LogosStatCard {
                            label: "Storage Module"
                            value: root.ready && root.backend ? String(root.backend.storagePeers) + " peers" : "–"
                            caption: (root.ready && root.backend ? root.backend.storageSeries : 0) + " series"
                        }
                        LogosStatCard {
                            label: "Delivery Module"
                            value: root.ready && root.backend ? String(root.backend.deliveryPeers) + " peers" : "–"
                            caption: (root.ready && root.backend ? root.backend.deliverySeries : 0) + " series"
                        }
                        LogosStatCard {
                            label: "Blockchain Module"
                            value: root.ready && root.backend ? ("slot " + String(root.backend.blockchainTipSlot)) : "–"
                            caption: (root.ready && root.backend ? root.backend.blockchainSeries : 0) + " series"
                        }
                        LogosStatCard {
                            label: "Total Samples"
                            value: String(root.samplesTotal)
                            caption: root.targetsTotal + " targets"
                        }
                    }
                }

                // ── Live Time-Series Sparklines ──────────────────────────────
                ColumnLayout {
                    Layout.fillWidth: true
                    visible: root.historySeries.length > 0
                    spacing: Theme.spacing.medium

                    RowLayout {
                        Layout.fillWidth: true
                        LogosText {
                            text: "Live Series Charts"
                            font.pixelSize: Theme.typography.subtitleText
                            font.weight: Theme.typography.weightBold
                            Layout.fillWidth: true
                        }
                        LogosButton {
                            text: "Clear history"
                            compact: true
                            variant: LogosButton.Variant.Secondary
                            enabled: root.ready
                            onClicked: {
                                logos.watch(root.backend.clearHistory(), function () {
                                    root.historySeries = []
                                }, function () {})
                            }
                        }
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: width > 720 ? 3 : 1
                        columnSpacing: Theme.spacing.medium
                        rowSpacing: Theme.spacing.medium

                        Repeater {
                            model: root.historySeries
                            LogosFrame {
                                Layout.fillWidth: true
                                backgroundColor: Theme.palette.backgroundSecondary
                                borderColor: Theme.palette.borderSubtle
                                radius: Theme.spacing.radiusLarge

                                ColumnLayout {
                                    anchors.fill: parent
                                    spacing: Theme.spacing.tiny

                                    LogosText {
                                        Layout.fillWidth: true
                                        elide: Text.ElideRight
                                        text: modelData.name + (modelData.module_label ? (" · " + modelData.module_label) : "")
                                        font.weight: Theme.typography.weightBold
                                    }
                                    SparklineCanvas {
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: 56
                                        points: modelData.points || []
                                    }
                                }
                            }
                        }
                    }
                }

                // ── Scrape Endpoint & External Dashboard ─────────────────────
                LogosFrame {
                    Layout.fillWidth: true
                    backgroundColor: Theme.palette.backgroundSecondary
                    borderColor: Theme.palette.borderSubtle
                    radius: Theme.spacing.radiusLarge

                    ColumnLayout {
                        anchors.fill: parent
                        spacing: Theme.spacing.medium

                        LogosText {
                            text: "Exporter Endpoint & External Dashboard"
                            font.pixelSize: Theme.typography.subtitleText
                            font.weight: Theme.typography.weightBold
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.spacing.small
                            LogosText {
                                Layout.fillWidth: true
                                font.family: Theme.typography.mono
                                text: root.scrapeUrl !== "" ? root.scrapeUrl : "Exporter stopped"
                                elide: Text.ElideMiddle
                            }
                            LogosButton {
                                objectName: "copyScrapeEndpointButton"
                                text: "Copy Scrape Endpoint"
                                compact: true
                                enabled: root.scrapeUrl !== ""
                                onClicked: root.copyScrapeEndpoint()
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.spacing.small
                            LogosTextField {
                                id: externalUrlField
                                Layout.fillWidth: true
                                text: root.externalDashboardUrl
                                placeholderText: "External Grafana / Prometheus dashboard URL"
                            }
                            LogosButton {
                                objectName: "openExternalDashboardButton"
                                text: "Open External Dashboard"
                                variant: LogosButton.Variant.Secondary
                                compact: true
                                onClicked: root.openExternalDashboard()
                            }
                        }
                    }
                }

                // ── Scrape Targets ───────────────────────────────────────────
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing.medium

                    LogosText {
                        text: "Targets Reporting (" + (root.targetsModel ? root.targetsModel.count : 0) + ")"
                        font.pixelSize: Theme.typography.subtitleText
                        font.weight: Theme.typography.weightBold
                    }

                    ListView {
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.min(220, Math.max(56, count * 46))
                        clip: true
                        spacing: Theme.spacing.tiny
                        model: root.targetsModel

                        delegate: Rectangle {
                            width: ListView.view.width
                            height: 42
                            radius: Theme.spacing.radiusMedium
                            color: Theme.palette.backgroundSecondary

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: Theme.spacing.small
                                anchors.rightMargin: Theme.spacing.small
                                spacing: Theme.spacing.small

                                LogosText {
                                    Layout.fillWidth: true
                                    text: model.name + " (" + model.label + ")"
                                    elide: Text.ElideRight
                                }
                                LogosBadge { text: model.format }
                                LogosText {
                                    text: model.seriesTotal + " series"
                                    color: Theme.palette.textSecondary
                                }
                                LogosButton {
                                    text: "Collect"
                                    compact: true
                                    variant: LogosButton.Variant.Secondary
                                    enabled: root.ready
                                    onClicked: {
                                        logos.watch(
                                            root.backend.collectTargetMetrics({
                                                target_name: model.name,
                                                format: model.format
                                            }),
                                            function () { root.refreshHistory() },
                                            function (err) {
                                                root.statusBanner = (err && (err.detail || err.message || err.code)) || "Collect failed"
                                            }
                                        )
                                    }
                                }
                            }
                        }
                    }
                }

                // ── Live Metrics Table ───────────────────────────────────────
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing.medium

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spacing.small

                        LogosText {
                            text: "Live Metrics (" + (root.metricsModel ? root.metricsModel.count : 0) + ")"
                            font.pixelSize: Theme.typography.subtitleText
                            font.weight: Theme.typography.weightBold
                            Layout.fillWidth: true
                        }
                        LogosTextField {
                            id: filterModuleField
                            Layout.preferredWidth: 160
                            placeholderText: "Module filter"
                        }
                        LogosTextField {
                            id: filterQueryField
                            Layout.preferredWidth: 200
                            placeholderText: "Search metric / label…"
                        }
                        LogosButton {
                            text: "Filter"
                            compact: true
                            enabled: root.ready
                            onClicked: {
                                logos.watch(
                                    root.backend.setFilter({
                                        module_label: filterModuleField.text.trim(),
                                        query: filterQueryField.text.trim()
                                    }),
                                    function () {},
                                    function () {}
                                )
                            }
                        }
                    }

                    ListView {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 320
                        clip: true
                        spacing: Theme.spacing.tiny
                        model: root.metricsModel

                        delegate: Rectangle {
                            width: ListView.view.width
                            height: 44
                            radius: Theme.spacing.radiusMedium
                            color: Theme.palette.backgroundSecondary

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: Theme.spacing.small
                                anchors.rightMargin: Theme.spacing.small
                                spacing: Theme.spacing.small

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 1
                                    LogosText {
                                        Layout.fillWidth: true
                                        text: model.name
                                        font.family: Theme.typography.mono
                                        elide: Text.ElideRight
                                    }
                                    LogosText {
                                        Layout.fillWidth: true
                                        text: model.labelsText || model.help || model.moduleLabel
                                        color: Theme.palette.textSecondary
                                        font.pixelSize: Theme.typography.secondaryText
                                        elide: Text.ElideRight
                                    }
                                }
                                LogosBadge { text: model.kind }
                                LogosText {
                                    text: model.valueText
                                    font.family: Theme.typography.mono
                                    font.weight: Theme.typography.weightBold
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
