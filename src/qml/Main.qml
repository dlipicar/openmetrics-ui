import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls
import Logos.Layouts

Rectangle {
    id: root
    objectName: "openmetricsUi"
    color: Theme.palette.background

    readonly property var backend: logos.module("openmetrics_ui")
    property bool ready: false

    readonly property string stackState: ready && backend ? backend.state : "connecting"
    readonly property string statusText: ready && backend ? backend.statusText : "Connecting to backend…"
    readonly property string metricsUrl: ready && backend ? backend.metricsUrl : ""
    readonly property string prometheusUrl: ready && backend ? backend.prometheusUrl : ""
    readonly property string grafanaUrl: ready && backend ? backend.grafanaUrl : ""
    readonly property var scraped: parse(ready && backend ? backend.scrapedModules : "", [])
    readonly property var summary: parse(ready && backend ? backend.summary : "", {})
    readonly property var delivery: summary.delivery || null

    readonly property bool running: stackState === "running"
    readonly property bool failed: stackState === "error"
    readonly property bool halted: failed || stackState === "stopped"
    readonly property int stage: stackState === "stopped" || stackState === "connecting" ? -1
        : metricsUrl === "" ? 0 : prometheusUrl === "" ? 1 : grafanaUrl === "" ? 2 : 3

    readonly property var dashboards: [
        { title: "Logos Delivery", uid: "logos-delivery" },
        { title: "Logos Modules", uid: "logos-modules" }
    ]
    property string dashboard: dashboards[0].uid

    readonly property real margin: Theme.pageMargin(width)

    component SectionTitle: LogosText {
        Layout.fillWidth: true
        font.pixelSize: Theme.typography.subtitleText
        font.weight: Theme.typography.weightBold
        elide: Text.ElideRight
    }

    component Footnote: LogosText {
        visible: text !== ""
        color: Theme.palette.textSecondary
        font.pixelSize: Theme.typography.secondaryText
    }

    component Card: LogosFrame {
        Layout.fillWidth: true
        padding: 0
        backgroundColor: Theme.palette.backgroundSecondary
        borderColor: Theme.palette.borderSubtle
        radius: Theme.spacing.radiusLarge
    }

    component ServiceRow: LogosListRow {
        id: service
        property string url: ""
        Layout.fillWidth: true
        interactive: false
        subtitle: url !== "" ? url : "Not running"
        accessory: LogosCopyButton {
            visible: service.url !== ""
            value: service.url
        }
    }

    Connections {
        target: logos
        function onViewModuleReadyChanged(moduleName, isReady) {
            if (moduleName === "openmetrics_ui")
                root.ready = isReady && root.backend !== null
        }
    }
    Component.onCompleted: root.ready = root.backend !== null && logos.isViewModuleReady("openmetrics_ui")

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

    function stateColor(s) {
        return s === "running" ? Theme.palette.success
             : s === "error" ? Theme.palette.error
             : s === "stopped" ? Theme.palette.textSecondary
             : Theme.palette.info
    }

    function seriesOf(name) {
        const module = (summary.modules || []).find(function (m) { return m.name === name })
        return module ? fmt(module.series) + " series" : "No series yet"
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
        return Number(v).toLocaleString(Qt.locale(), "f", Number.isInteger(v) ? 0 : 1)
    }

    LogosMenu {
        id: barMenu
        objectName: "barMenu"
        // As a dropdown, as wide as its longest item, which would be cut at the
        // menu's default width. As a sheet it spans the window.
        onAboutToShow: {
            if (sheet)
                return
            let widest = 0
            for (let i = 0; i < count; ++i)
                widest = Math.max(widest, itemAt(i).implicitWidth)
            width = Math.max(implicitWidth, widest + leftPadding + rightPadding)
        }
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
            menu: barActions.folded ? barMenu : null
            leading: RowLayout {
                id: barTitle
                Layout.fillWidth: true
                spacing: Theme.spacing.medium

                LogosText {
                    text: "Metrics"
                    font.pixelSize: bar.titleItem.font.pixelSize
                    font.weight: bar.titleItem.font.weight
                }
                LogosBadge {
                    text: root.stackState
                    color: root.stateColor(root.stackState)
                }
                Item {
                    Layout.fillWidth: true
                }
            }
            actions: [
                RowLayout {
                    id: barActions
                    readonly property bool folded: bar.availableWidth < barTitle.implicitWidth
                        + picker.implicitWidth + openButton.implicitWidth + restartButton.implicitWidth
                        + 3 * spacing
                    spacing: Theme.spacing.small

                    LogosComboBox {
                        id: picker
                        objectName: "dashboardPicker"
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
                        variant: LogosButton.Variant.Primary
                        compact: true
                        enabled: root.grafanaUrl !== ""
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

            LogosScrollView {
                id: scroll
                anchors.fill: parent
                contentWidth: availableWidth

                Item {
                    width: scroll.availableWidth
                    implicitHeight: page.implicitHeight + 2 * root.margin

                    ColumnLayout {
                        id: page
                        y: root.margin
                        x: root.margin
                        width: parent.width - 2 * root.margin
                        spacing: Theme.spacing.xlarge

                        LogosStageLane {
                            Layout.fillWidth: true
                            currentIndex: root.stage
                            busy: !root.running && !root.halted
                            failed: root.failed
                            stages: [
                                LogosStage { label: "Exporter" },
                                LogosStage { label: "Prometheus" },
                                LogosStage { label: "Grafana" }
                            ]
                        }

                        LogosStateView {
                            Layout.fillWidth: true
                            Layout.topMargin: Theme.spacing.xxlarge
                            Layout.bottomMargin: Theme.spacing.xxlarge
                            visible: !root.running && !root.halted
                            kind: LogosStateView.Loading
                            title: "Starting the metrics stack"
                            message: root.statusText
                        }

                        LogosStateView {
                            Layout.fillWidth: true
                            Layout.topMargin: Theme.spacing.xxlarge
                            Layout.bottomMargin: Theme.spacing.xxlarge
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

                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: root.running && root.delivery !== null
                            spacing: Theme.spacing.medium

                            // The version is the node's own and can be long: it
                            // moves under the title rather than past the edge.
                            LogosItemLayout {
                                Layout.fillWidth: true

                                SectionTitle {
                                    text: "Logos Delivery"
                                }
                                meta: [
                                    LogosText {
                                        objectName: "deliveryVersion"
                                        Layout.fillWidth: true
                                        wrapMode: Text.Wrap
                                        color: Theme.palette.textSecondary
                                        text: root.delivery
                                            ? [root.delivery.version, "up " + root.fmt(root.delivery.uptime, "s")]
                                                .filter(function (part) { return part }).join("  ·  ")
                                            : ""
                                    }
                                ]
                            }

                            LogosCardGrid {
                                Layout.fillWidth: true
                                maximumColumns: 6
                                maximumWidth: width

                                Repeater {
                                    model: [
                                        { label: "Connected peers", key: "peers", sub: "relayPeers", note: "on relay" },
                                        { label: "Messages / min", key: "messagesPerMin" },
                                        { label: "Relay in", key: "relayInBps", unit: "bps" },
                                        { label: "Relay out", key: "relayOutBps", unit: "bps" },
                                        { label: "Peer store", key: "peerStore", sub: "kadPeers", note: "via Kademlia" },
                                        { label: "Mix pool", key: "mixPool" }
                                    ]
                                    LogosStatCard {
                                        label: modelData.label
                                        value: root.fmt(root.delivery ? root.delivery[modelData.key] : NaN, modelData.unit)
                                        caption: modelData.sub && root.delivery
                                            ? root.fmt(root.delivery[modelData.sub]) + " " + modelData.note : ""
                                    }
                                }
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: root.running
                            spacing: Theme.spacing.medium

                            SectionTitle {
                                text: "Modules reporting"
                            }

                            LogosText {
                                visible: root.scraped.length === 0
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                text: "No modules are exporting metrics yet. Start one, such as a Delivery node in the Delivery Demo, and it appears here within a few seconds."
                                color: Theme.palette.textSecondary
                            }

                            Card {
                                visible: root.scraped.length > 0

                                ColumnLayout {
                                    anchors.fill: parent
                                    spacing: 0

                                    Repeater {
                                        model: root.scraped
                                        LogosListRow {
                                            Layout.fillWidth: true
                                            interactive: false
                                            showSeparator: index < root.scraped.length - 1
                                            title: modelData.name
                                            value: root.seriesOf(modelData.name)
                                        }
                                    }
                                }
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: root.metricsUrl !== ""
                            spacing: Theme.spacing.medium

                            SectionTitle {
                                text: "Services"
                            }

                            Card {
                                ColumnLayout {
                                    anchors.fill: parent
                                    spacing: 0

                                    ServiceRow {
                                        title: "OpenMetrics exporter"
                                        url: root.metricsUrl
                                    }
                                    ServiceRow {
                                        title: "Prometheus"
                                        url: root.prometheusUrl
                                    }
                                    ServiceRow {
                                        title: "Grafana"
                                        url: root.grafanaUrl
                                        showSeparator: false
                                    }
                                }
                            }

                            // Under the card, where it wraps: a row's caption is cut.
                            Footnote {
                                objectName: "grafanaSignIn"
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                text: root.grafanaUrl !== ""
                                    ? "Grafana allows anonymous read access; sign in as admin / admin to edit." : ""
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.size.borderWidth
            color: Theme.palette.borderSubtle
        }

        Flow {
            Layout.fillWidth: true
            Layout.leftMargin: root.margin
            Layout.rightMargin: root.margin
            Layout.topMargin: Theme.spacing.small
            Layout.bottomMargin: Theme.spacing.small
            spacing: Theme.spacing.large

            Footnote {
                text: root.ready && root.backend ? root.backend.versions : ""
            }
            Footnote {
                objectName: "dataDir"
                width: Math.min(implicitWidth, parent.width)
                text: root.ready && root.backend && root.backend.dataDir !== ""
                    ? "Data in " + root.backend.dataDir : ""
                wrapMode: Text.Wrap
            }
        }
    }
}
