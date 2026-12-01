import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

Rectangle {
    id: root
    color: Theme.palette.background

    readonly property var backend: logos.module("openmetrics_ui")
    property bool ready: false

    readonly property string stackState: ready && backend ? backend.state : "connecting"
    readonly property string statusText: ready && backend ? backend.statusText : "Connecting to backend…"
    readonly property string grafanaUrl: ready && backend ? backend.grafanaUrl : ""
    readonly property var scraped: parse(ready && backend ? backend.scrapedModules : "", [])
    readonly property var summary: parse(ready && backend ? backend.summary : "", {})
    readonly property var delivery: summary.delivery || null

    property string dashboard: "logos-delivery"
    readonly property string dashboardUrl: grafanaUrl === "" ? ""
        : grafanaUrl + "/d/" + dashboard + "?orgId=1&refresh=10s"

    // Basecamp crashes when QtWebView is initialised after its QApplication.
    readonly property bool canEmbed: Qt.application.name === "LogosStandalone"
    property var webView: null

    Connections {
        target: logos
        function onViewModuleReadyChanged(moduleName, isReady) {
            if (moduleName === "openmetrics_ui")
                root.ready = isReady && root.backend !== null
        }
    }
    Component.onCompleted: root.ready = root.backend !== null && logos.isViewModuleReady("openmetrics_ui")

    onDashboardUrlChanged: updateWebView()
    onStackStateChanged: updateWebView()

    function parse(json, fallback) {
        try { return json ? JSON.parse(json) : fallback } catch (e) { return fallback }
    }

    function call(reply) {
        logos.watch(reply, function () {}, function (e) { console.warn("openmetrics_ui:", e) })
    }

    function openGrafana() {
        call(backend.openDashboard(dashboard))
    }

    function updateWebView() {
        if (!canEmbed)
            return
        const show = stackState === "running" && dashboardUrl !== ""
        if (show && !webView) {
            try {
                webView = Qt.createQmlObject("import QtQuick; import QtWebView; WebView { anchors.fill: parent }", webHost)
            } catch (e) {
                console.warn("openmetrics_ui: embedded browser unavailable:", e)
                return
            }
        }
        if (webView) {
            webView.visible = show
            if (show && webView.url.toString() !== dashboardUrl)
                webView.url = dashboardUrl
        }
    }

    function stateColor(s) {
        return s === "running" ? Theme.palette.success
             : s === "error" ? Theme.palette.error
             : s === "stopped" ? Theme.palette.textSecondary
             : Theme.palette.warning
    }

    function fmt(v, unit) {
        if (v === undefined || v === null || isNaN(v))
            return "–"
        if (unit === "bps") {
            const units = ["bps", "kbps", "Mbps", "Gbps"]
            let i = 0
            while (v >= 1000 && i < units.length - 1) { v /= 1000; i++ }
            return v.toFixed(i === 0 ? 0 : 1) + " " + units[i]
        }
        if (unit === "s") {
            if (v < 120) return Math.round(v) + " s"
            if (v < 7200) return Math.round(v / 60) + " min"
            if (v < 172800) return (v / 3600).toFixed(1) + " h"
            return (v / 86400).toFixed(1) + " d"
        }
        return Number.isInteger(v) ? v.toString() : v.toFixed(1)
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.spacing.small
        spacing: Theme.spacing.small

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: header.implicitHeight + Theme.spacing.medium * 2
            color: Theme.palette.backgroundSecondary
            radius: Theme.spacing.radiusMedium
            border.width: 1
            border.color: Theme.palette.borderHairline

            RowLayout {
                id: header
                anchors.fill: parent
                anchors.margins: Theme.spacing.medium
                spacing: Theme.spacing.medium

                LogosText {
                    text: "Metrics"
                    font.pixelSize: Theme.typography.panelTitleText
                    font.weight: Theme.typography.weightBold
                }

                LogosBadge {
                    text: root.stackState.toUpperCase()
                    color: root.stateColor(root.stackState)
                }

                Flow {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    spacing: Theme.spacing.small
                    clip: true
                    Repeater {
                        model: root.scraped
                        LogosBadge {
                            text: modelData.name
                            color: Theme.palette.info
                        }
                    }
                    LogosText {
                        visible: root.scraped.length === 0 && root.ready
                        text: "no modules exporting metrics yet"
                        color: Theme.palette.textSecondary
                        font.pixelSize: Theme.typography.secondaryText
                    }
                }

                LogosComboBox {
                    Layout.preferredWidth: 180
                    textRole: "title"
                    valueRole: "uid"
                    model: [
                        { title: "Logos Delivery", uid: "logos-delivery" },
                        { title: "Logos Modules", uid: "logos-modules" }
                    ]
                    onActivated: root.dashboard = currentValue
                }

                LogosButton {
                    text: "Open in browser"
                    compact: true
                    enabled: root.dashboardUrl !== ""
                    onClicked: root.openGrafana()
                }
                LogosButton {
                    text: "Restart"
                    compact: true
                    enabled: root.ready
                    onClicked: root.call(root.backend.restart())
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            Item {
                id: webHost
                anchors.fill: parent
            }

            LogosScrollView {
                id: scroll
                anchors.fill: parent
                visible: !root.webView || !root.webView.visible
                contentWidth: availableWidth

                ColumnLayout {
                    width: scroll.availableWidth
                    spacing: Theme.spacing.large

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: Theme.spacing.small
                        spacing: Theme.spacing.medium
                        visible: root.stackState !== "running" && root.stackState !== "error"
                        LogosSpinner {
                            running: visible
                            visible: root.stackState !== "stopped"
                            Layout.preferredWidth: 32
                            Layout.preferredHeight: 32
                        }
                        LogosText {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            text: root.statusText
                        }
                        LogosButton {
                            visible: root.stackState === "stopped"
                            text: "Start"
                            onClicked: root.call(root.backend.restart())
                        }
                    }

                    LogosNotice {
                        Layout.fillWidth: true
                        visible: root.stackState === "error"
                        severity: LogosNotice.Error
                        title: "Metrics stack failed"
                        message: root.statusText
                        actions: [
                            LogosButton {
                                text: "Retry"
                                compact: true
                                onClicked: root.call(root.backend.restart())
                            }
                        ]
                    }

                    LogosNotice {
                        Layout.fillWidth: true
                        visible: root.dashboardUrl !== ""
                        severity: LogosNotice.Success
                        title: "Grafana dashboards are ready"
                        message: "Anonymous read access; sign in as admin / admin to edit."
                        actions: [
                            LogosButton {
                                text: "Open Grafana"
                                variant: LogosButton.Variant.Primary
                                compact: true
                                onClicked: root.openGrafana()
                            }
                        ]
                    }

                    LogosCopyableText {
                        Layout.fillWidth: true
                        visible: root.dashboardUrl !== ""
                        text: root.dashboardUrl
                        textColor: Theme.palette.info
                    }

                    LogosText {
                        visible: root.stackState === "running"
                        text: root.delivery && root.delivery.version
                            ? "Logos Delivery  ·  " + root.delivery.version
                            : "Logos Delivery"
                        font.pixelSize: Theme.typography.panelTitleText
                        font.weight: Theme.typography.weightBold
                    }

                    LogosText {
                        visible: root.stackState === "running" && !root.delivery
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: "No Delivery node is reporting yet. Start one (e.g. in the Delivery Demo) and its metrics appear here within a few seconds."
                        color: Theme.palette.textSecondary
                    }

                    GridLayout {
                        visible: root.stackState === "running" && root.delivery !== null
                        Layout.fillWidth: true
                        columns: Math.max(2, Math.min(5, Math.floor(scroll.availableWidth
                            / (150 + Theme.spacing.medium))))
                        columnSpacing: Theme.spacing.medium
                        rowSpacing: Theme.spacing.medium

                        Repeater {
                            model: [
                                { label: "Connected peers", key: "peers" },
                                { label: "Relay peers", key: "relayPeers" },
                                { label: "Messages / min", key: "messagesPerMin" },
                                { label: "Relay in", key: "relayInBps", unit: "bps" },
                                { label: "Relay out", key: "relayOutBps", unit: "bps" },
                                { label: "Peer store", key: "peerStore" },
                                { label: "Kademlia peers", key: "kadPeers" },
                                { label: "Mix pool", key: "mixPool" },
                                { label: "Uptime", key: "uptime", unit: "s" }
                            ]
                            LogosStatCard {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                label: modelData.label
                                value: root.fmt(root.delivery ? root.delivery[modelData.key] : NaN, modelData.unit)
                            }
                        }
                    }

                    LogosText {
                        visible: root.stackState === "running"
                        text: "Modules reporting"
                        font.pixelSize: Theme.typography.panelTitleText
                        font.weight: Theme.typography.weightBold
                    }

                    Repeater {
                        model: root.stackState === "running" ? (root.summary.modules || []) : []
                        RowLayout {
                            Layout.fillWidth: true
                            LogosText { text: modelData.name; Layout.fillWidth: true }
                            LogosText { text: modelData.series + " series"; color: Theme.palette.textSecondary }
                        }
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.spacing.small
            Layout.rightMargin: Theme.spacing.small
            spacing: Theme.spacing.large

            LogosText {
                text: root.ready && root.backend ? root.backend.versions : ""
                color: Theme.palette.textSecondary
                font.pixelSize: Theme.typography.secondaryText
            }
            LogosText {
                text: root.ready && root.backend && root.backend.prometheusUrl !== ""
                    ? "Prometheus " + root.backend.prometheusUrl : ""
                color: Theme.palette.textSecondary
                font.pixelSize: Theme.typography.secondaryText
            }
            LogosText {
                text: root.ready && root.backend && root.backend.metricsUrl !== ""
                    ? "OpenMetrics " + root.backend.metricsUrl : ""
                color: Theme.palette.textSecondary
                font.pixelSize: Theme.typography.secondaryText
            }
            Item { Layout.fillWidth: true }
            LogosText {
                text: root.ready && root.backend ? root.backend.dataDir : ""
                color: Theme.palette.textSecondary
                font.pixelSize: Theme.typography.secondaryText
                elide: Text.ElideMiddle
                Layout.maximumWidth: 360
            }
        }
    }
}
