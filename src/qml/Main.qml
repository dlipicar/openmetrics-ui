import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls
import Logos.Layouts
import Logos.View 1.0

// Logos Metrics UI v2 — Sandboxed Qt-free C++20 `openmetrics_ui_backend` over `Logos.View 1.0`
// (`qt-host.presentation.1`). Zero `QProcess` spawning, zero `curl | tar` binary downloads (SEC-0010),
// zero external URL launch (`Q-B2-4` / `B2-C5`).
Rectangle {
    id: root
    objectName: "openmetricsUi"
    color: Theme.palette.background

    readonly property bool ready: Backend.ready
    readonly property var targetsModel: Backend.targets
    readonly property var metricsModel: Backend.metrics

    property string externalDashboardUrl: "http://127.0.0.1:3000"
    property var historySeries: []
    property string statusBanner: ""
    property string copyFeedback: ""

    readonly property bool exporterRunning: root.ready && Boolean(Backend.running)
    readonly property string scrapeUrl: root.ready ? (Backend.scrapeUrl ?? "") : ""
    readonly property int pollIntervalMs: root.ready ? Number(Backend.pollIntervalMs ?? 5000) : 5000
    readonly property int targetsTotal: root.ready ? Number(Backend.targetsTotal ?? 0) : 0
    readonly property int samplesTotal: root.ready ? Number(Backend.samplesTotal ?? 0) : 0
    readonly property real margin: Theme.pageMargin(width)

    function formatErr(err, fallback) {
        if (!err) return fallback
        if (typeof err === "string") return err
        const d = err.detail
        if (d && typeof d === "object") {
            const dMsg = d.detail || d.message || d.reason || d.code
            if (dMsg) return String(dMsg)
        }
        const f = err.failure || err.error || err
        if (typeof f === "string") return f
        const msg = (f && (f.detail || f.message || f.reason || f.code)) || (err.detail || err.message || err.reason || err.code)
        return msg ? String(msg) : fallback
    }

    function refreshAll() {
        if (!root.ready)
            return
        Backend.refreshInfo().then(function () {
            root.statusBanner = ""
        }, function (err) {
            root.statusBanner = root.formatErr(err, "Failed to refresh info")
        })
        Backend.scrapeNow().then(function () {
            root.statusBanner = ""
            root.refreshHistory()
        }, function (err) {
            root.statusBanner = root.formatErr(err, "Scrape failed")
        })
    }

    function refreshHistory() {
        if (!root.ready)
            return
        Backend.historySnapshot({ maxPoints: 60 }).then(
            function (snap) {
                root.historySeries = (snap && snap.series) ? snap.series.slice(0, 6) : []
            },
            function () {}
        )
    }

    function toggleExporter() {
        if (!root.ready)
            return
        const call = root.exporterRunning ? Backend.stopExporter() : Backend.startExporter()
        call.then(function () {
            root.statusBanner = ""
            root.refreshAll()
        }, function (err) {
            root.statusBanner = root.formatErr(err, "Exporter toggle failed")
        })
    }

    function showCopyFeedback(label) {
        root.copyFeedback = label
        copyFeedbackTimer.restart()
    }

    function copyScrapeEndpoint() {
        if (!root.scrapeUrl)
            return
        clipboard.copy(root.scrapeUrl)
        root.showCopyFeedback("Scrape endpoint copied (or select the URL text directly).")
    }

    function copyExternalDashboardUrl() {
        const url = externalUrlField.text.trim() || root.externalDashboardUrl
        if (!url)
            return
        clipboard.copy(url)
        root.showCopyFeedback("Dashboard URL copied — paste it into your browser (or select the URL text directly).")
    }

    ClipboardProxy {
        id: clipboard
    }

    Timer {
        id: copyFeedbackTimer
        interval: 4000
        repeat: false
        onTriggered: root.copyFeedback = ""
    }

    Timer {
        id: pollTimer
        interval: Math.max(500, root.pollIntervalMs)
        repeat: true
        running: root.ready && root.exporterRunning
        onTriggered: root.refreshAll()
    }

    Connections {
        target: Backend

        function onReadyChanged() {
            if (Backend.ready)
                root.refreshAll()
        }

        function onStopped(error) {
            root.statusBanner = root.formatErr(error, "openmetrics_ui_backend disconnected")
        }

        function onError(event) {
            const msg = event && (event.message || event.code)
            if (msg)
                root.statusBanner = String(msg)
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
                    visible: root.statusBanner !== "" || (root.ready && (Backend.lastError ?? "") !== "")
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.palette.error
                    text: root.statusBanner !== "" ? root.statusBanner : (Backend.lastError ?? "")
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
                            value: root.ready ? (String(Backend.storagePeers ?? "0") + " peers") : "–"
                            caption: String(root.ready ? (Backend.storageSeries ?? 0) : 0) + " series"
                        }
                        LogosStatCard {
                            label: "Delivery Module"
                            value: root.ready ? (String(Backend.deliveryPeers ?? "0") + " peers") : "–"
                            caption: String(root.ready ? (Backend.deliverySeries ?? 0) : 0) + " series"
                        }
                        LogosStatCard {
                            label: "Blockchain Module"
                            value: root.ready ? ("slot " + String(Backend.blockchainTipSlot ?? "0")) : "–"
                            caption: String(root.ready ? (Backend.blockchainSeries ?? 0) : 0) + " series"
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
                                if (!root.ready)
                                    return
                                Backend.clearHistory().then(function () {
                                    root.historySeries = []
                                }, function (err) {
                                    root.statusBanner = root.formatErr(err, "Failed to clear history")
                                })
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
                                        text: modelData.name + (modelData.moduleLabel ? (" · " + modelData.moduleLabel) : "")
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
                            SelectableText {
                                objectName: "scrapeEndpointText"
                                Layout.fillWidth: true
                                font.family: Theme.typography.mono
                                wrapMode: TextEdit.WrapAnywhere
                                text: root.scrapeUrl !== "" ? root.scrapeUrl : "Exporter stopped"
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
                                objectName: "externalDashboardUrlField"
                                Layout.fillWidth: true
                                text: root.externalDashboardUrl
                                placeholderText: "External Grafana / Prometheus dashboard URL"
                            }
                            LogosButton {
                                objectName: "copyExternalDashboardButton"
                                text: "Copy Dashboard URL"
                                variant: LogosButton.Variant.Secondary
                                compact: true
                                enabled: (externalUrlField.text.trim() || root.externalDashboardUrl) !== ""
                                onClicked: root.copyExternalDashboardUrl()
                            }
                        }

                        SelectableText {
                            objectName: "externalDashboardUrlDisplay"
                            Layout.fillWidth: true
                            font.family: Theme.typography.mono
                            font.pixelSize: Theme.typography.secondaryText
                            color: Theme.palette.textSecondary
                            wrapMode: TextEdit.WrapAnywhere
                            text: externalUrlField.text.trim() || root.externalDashboardUrl
                        }

                        LogosText {
                            objectName: "copyFeedbackText"
                            visible: root.copyFeedback !== ""
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            font.pixelSize: Theme.typography.secondaryText
                            color: Theme.palette.textSecondary
                            text: root.copyFeedback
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
                                        if (!root.ready)
                                            return
                                        Backend.collectTargetMetrics({
                                            targetName: model.name,
                                            format: model.format
                                        }).then(
                                            function () { root.refreshHistory() },
                                            function (err) {
                                                root.statusBanner = root.formatErr(err, "Collect failed")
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
                                if (!root.ready)
                                    return
                                Backend.setFilter({
                                    moduleLabel: filterModuleField.text.trim(),
                                    query: filterQueryField.text.trim()
                                }).then(
                                    function () {},
                                    function (err) {
                                        root.statusBanner = root.formatErr(err, "Failed to apply filter")
                                    }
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
