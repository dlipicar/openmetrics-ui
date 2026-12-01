import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls
import Logos.Layouts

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

    readonly property bool running: stackState === "running"
    readonly property bool failed: stackState === "error"
    readonly property bool halted: failed || stackState === "stopped"

    readonly property var dashboards: [
        { title: "Logos Delivery", uid: "logos-delivery" },
        { title: "Logos Modules", uid: "logos-modules" }
    ]
    property string dashboard: dashboards[0].uid
    readonly property string dashboardUrl: grafanaUrl === "" ? ""
        : grafanaUrl + "/d/" + dashboard + "?orgId=1&refresh=10s"

    // Basecamp crashes when QtWebView is initialised after its QApplication.
    readonly property bool canEmbed: Qt.application.name === "LogosStandalone"
    property var webView: null

    component SectionTitle: LogosText {
        Layout.fillWidth: true
        font.pixelSize: Theme.typography.subtitleText
        font.weight: Theme.typography.weightBold
        wrapMode: Text.Wrap
    }

    component Footnote: LogosText {
        visible: text !== ""
        color: Theme.palette.textSecondary
        font.pixelSize: Theme.typography.secondaryText
    }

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

    function openGrafana(uid) {
        call(backend.openDashboard(uid))
    }

    function restart() {
        call(backend.restart())
    }

    function updateWebView() {
        if (!canEmbed)
            return
        const show = running && dashboardUrl !== ""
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

    function seriesOf(name) {
        const module = (summary.modules || []).find(function (m) { return m.name === name })
        return module ? module.series + " series" : ""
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

    LogosMenu {
        id: barMenu
        Repeater {
            model: root.dashboards
            LogosMenuItem {
                text: "Open " + modelData.title + " in browser"
                enabled: root.grafanaUrl !== ""
                onTriggered: root.openGrafana(modelData.uid)
            }
        }
        LogosMenuItem {
            text: "Restart"
            enabled: root.ready
            onTriggered: root.restart()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        LogosPageBar {
            id: bar
            Layout.fillWidth: true
            title: "Metrics"
            menu: barActions.folded ? barMenu : null
            actions: [
                RowLayout {
                    id: barActions
                    readonly property bool folded: bar.availableWidth < bar.titleItem.implicitWidth
                        + stateBadge.implicitWidth + picker.implicitWidth
                        + openButton.implicitWidth + restartButton.implicitWidth
                        + 4 * spacing
                    spacing: Theme.spacing.small

                    LogosBadge {
                        id: stateBadge
                        text: root.stackState
                        color: root.stateColor(root.stackState)
                    }
                    LogosComboBox {
                        id: picker
                        visible: !barActions.folded
                        implicitWidth: 180
                        textRole: "title"
                        valueRole: "uid"
                        model: root.dashboards
                        onActivated: root.dashboard = currentValue
                    }
                    LogosButton {
                        id: openButton
                        visible: !barActions.folded
                        text: "Open in browser"
                        compact: true
                        enabled: root.dashboardUrl !== ""
                        onClicked: root.openGrafana(root.dashboard)
                    }
                    LogosButton {
                        id: restartButton
                        visible: !barActions.folded
                        text: "Restart"
                        compact: true
                        enabled: root.ready
                        onClicked: root.restart()
                    }
                }
            ]
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            Item {
                id: webHost
                anchors.fill: parent
            }

            LogosStateView {
                anchors.fill: parent
                visible: !root.running && !root.halted
                kind: LogosStateView.Loading
                title: root.statusText
            }

            LogosStateView {
                anchors.fill: parent
                visible: root.halted
                kind: root.failed ? LogosStateView.Error : LogosStateView.Empty
                title: root.failed ? "Metrics stack failed" : "Metrics stack stopped"
                message: root.failed ? root.statusText : "Prometheus and Grafana are not running."
                rightActions: [
                    LogosButton {
                        text: root.failed ? "Try again" : "Start"
                        variant: LogosButton.Variant.Primary
                        onClicked: root.restart()
                    }
                ]
            }

            LogosScrollView {
                id: scroll
                anchors.fill: parent
                anchors.margins: Theme.pageMargin(root.width)
                visible: root.running && !(root.webView && root.webView.visible)
                contentWidth: availableWidth

                ColumnLayout {
                    width: scroll.availableWidth
                    spacing: Theme.spacing.xlarge

                    LogosNotice {
                        Layout.fillWidth: true
                        severity: LogosNotice.Success
                        title: "Grafana dashboards are ready"
                        message: "Anonymous read access; sign in as admin / admin to edit."
                        actions: [
                            LogosButton {
                                text: "Open Grafana"
                                variant: LogosButton.Variant.Primary
                                compact: true
                                onClicked: root.openGrafana(root.dashboard)
                            }
                        ]
                    }

                    LogosCopyableText {
                        Layout.fillWidth: true
                        text: root.dashboardUrl
                        textColor: Theme.palette.info
                    }

                    SectionTitle {
                        text: root.delivery && root.delivery.version
                            ? "Logos Delivery  ·  " + root.delivery.version
                            : "Logos Delivery"
                    }

                    LogosText {
                        visible: !root.delivery
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: "No Delivery node is reporting yet. Start one (e.g. in the Delivery Demo) and its metrics appear here within a few seconds."
                        color: Theme.palette.textSecondary
                    }

                    LogosCardGrid {
                        visible: root.delivery !== null
                        Layout.fillWidth: true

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
                                label: modelData.label
                                value: root.fmt(root.delivery ? root.delivery[modelData.key] : NaN, modelData.unit)
                            }
                        }
                    }

                    SectionTitle {
                        text: "Modules reporting"
                    }

                    LogosText {
                        visible: root.scraped.length === 0
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: "No modules are exporting metrics yet."
                        color: Theme.palette.textSecondary
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0

                        Repeater {
                            model: root.scraped
                            LogosListRow {
                                Layout.fillWidth: true
                                interactive: false
                                title: modelData.name
                                value: root.seriesOf(modelData.name)
                            }
                        }
                    }
                }
            }
        }

        Flow {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.pageMargin(root.width)
            Layout.rightMargin: Theme.pageMargin(root.width)
            Layout.topMargin: Theme.spacing.small
            Layout.bottomMargin: Theme.spacing.small
            spacing: Theme.spacing.large

            Footnote {
                text: root.ready && root.backend ? root.backend.versions : ""
            }
            Footnote {
                text: root.ready && root.backend && root.backend.prometheusUrl !== ""
                    ? "Prometheus " + root.backend.prometheusUrl : ""
            }
            Footnote {
                text: root.ready && root.backend && root.backend.metricsUrl !== ""
                    ? "OpenMetrics " + root.backend.metricsUrl : ""
            }
            Footnote {
                width: Math.min(implicitWidth, parent.width)
                text: root.ready && root.backend ? root.backend.dataDir : ""
                elide: Text.ElideMiddle
            }
        }
    }
}
