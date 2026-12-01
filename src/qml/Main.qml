import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: root
    color: "#0d1117"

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

    palette.button: "#21262d"
    palette.buttonText: "#e6edf3"
    palette.window: "#161b22"
    palette.windowText: "#e6edf3"
    palette.base: "#0d1117"
    palette.text: "#e6edf3"
    palette.highlight: "#1f6feb"
    palette.highlightedText: "#ffffff"
    palette.mid: "#30363d"
    palette.light: "#30363d"
    palette.dark: "#30363d"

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

    component Pill: Rectangle {
        property alias text: label.text
        property color tone: "#30363d"
        radius: height / 2
        color: Qt.rgba(tone.r, tone.g, tone.b, 0.18)
        border.color: tone
        implicitHeight: 22
        implicitWidth: label.implicitWidth + 18
        Text {
            id: label
            anchors.centerIn: parent
            color: "#e6edf3"
            font.pixelSize: 11
        }
    }

    component Tile: Rectangle {
        property string label
        property string value
        Layout.fillWidth: true
        Layout.preferredHeight: 72
        radius: 6
        color: "#161b22"
        border.color: "#30363d"
        Column {
            anchors.fill: parent
            anchors.margins: 12
            spacing: 6
            Text { text: label; color: "#8b949e"; font.pixelSize: 12 }
            Text { text: value; color: "#e6edf3"; font.pixelSize: 22; font.bold: true }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 48
            color: "#161b22"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 8
                spacing: 10

                Text {
                    text: "Metrics"
                    color: "#e6edf3"
                    font.pixelSize: 16
                    font.bold: true
                }

                Pill {
                    text: root.stackState
                    tone: root.stackState === "running" ? "#3fb950"
                        : root.stackState === "error" ? "#f85149"
                        : root.stackState === "stopped" ? "#8b949e" : "#d29922"
                }

                Flow {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    spacing: 6
                    clip: true
                    Repeater {
                        model: root.scraped
                        Pill {
                            text: modelData.name
                            tone: "#388bfd"
                            ToolTip.visible: hover.hovered
                            ToolTip.text: modelData.format === "text" ? "collectOpenMetricsText()" : "collectMetrics()"
                            HoverHandler { id: hover }
                        }
                    }
                    Text {
                        visible: root.scraped.length === 0 && root.ready
                        text: "no modules exporting metrics yet"
                        color: "#8b949e"
                        font.pixelSize: 11
                    }
                }

                ComboBox {
                    Layout.preferredWidth: 170
                    textRole: "title"
                    valueRole: "uid"
                    model: [
                        { title: "Logos Delivery", uid: "logos-delivery" },
                        { title: "Logos Modules", uid: "logos-modules" }
                    ]
                    onActivated: root.dashboard = currentValue
                }

                Button {
                    text: "Open in browser"
                    enabled: root.dashboardUrl !== ""
                    onClicked: Qt.openUrlExternally(root.dashboardUrl)
                }
                Button {
                    text: "Restart"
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

            ScrollView {
                anchors.fill: parent
                visible: !root.webView || !root.webView.visible
                contentWidth: availableWidth

                ColumnLayout {
                    width: parent.width
                    spacing: 16

                    Item { Layout.preferredHeight: 8 }

                    ColumnLayout {
                        Layout.alignment: Qt.AlignHCenter
                        Layout.preferredWidth: Math.min(root.width - 48, 900)
                        spacing: 16

                        RowLayout {
                            spacing: 12
                            visible: root.stackState !== "running"
                            BusyIndicator {
                                running: visible
                                visible: root.stackState === "starting" || root.stackState === "downloading"
                                    || root.stackState === "connecting"
                                Layout.preferredWidth: 32
                                Layout.preferredHeight: 32
                            }
                            Text {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: root.stackState === "error" ? "#f85149" : "#e6edf3"
                                font.pixelSize: 14
                                text: root.statusText
                            }
                            Button {
                                visible: root.stackState === "error" || root.stackState === "stopped"
                                text: root.stackState === "stopped" ? "Start" : "Retry"
                                onClicked: root.call(root.backend.restart())
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 64
                            visible: root.dashboardUrl !== ""
                            radius: 6
                            color: "#161b22"
                            border.color: "#1f6feb"
                            RowLayout {
                                anchors.fill: parent
                                anchors.margins: 14
                                spacing: 12
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 2
                                    Text {
                                        text: "Grafana dashboards are ready"
                                        color: "#e6edf3"
                                        font.pixelSize: 14
                                        font.bold: true
                                    }
                                    TextEdit {
                                        Layout.fillWidth: true
                                        readOnly: true
                                        selectByMouse: true
                                        color: "#58a6ff"
                                        font.pixelSize: 12
                                        text: root.dashboardUrl
                                    }
                                }
                                Button {
                                    text: "Open Grafana"
                                    highlighted: true
                                    onClicked: Qt.openUrlExternally(root.dashboardUrl)
                                }
                            }
                        }

                        Text {
                            visible: root.stackState === "running"
                            text: root.delivery
                                ? "Logos Delivery  ·  " + (root.delivery.version || "")
                                : "Logos Delivery"
                            color: "#e6edf3"
                            font.pixelSize: 16
                            font.bold: true
                        }

                        Text {
                            visible: root.stackState === "running" && !root.delivery
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            text: "No Delivery node is reporting yet. Start one (e.g. in the Delivery Demo) and its metrics appear here within a few seconds."
                            color: "#8b949e"
                            font.pixelSize: 13
                        }

                        GridLayout {
                            visible: root.delivery !== null
                            Layout.fillWidth: true
                            columns: Math.max(2, Math.min(5, Math.floor((root.width - 48) / 170)))
                            columnSpacing: 10
                            rowSpacing: 10

                            Tile { label: "Connected peers"; value: root.fmt(root.delivery ? root.delivery.peers : NaN) }
                            Tile { label: "Relay peers"; value: root.fmt(root.delivery ? root.delivery.relayPeers : NaN) }
                            Tile { label: "Messages / min"; value: root.fmt(root.delivery ? root.delivery.messagesPerMin : NaN) }
                            Tile { label: "Relay in"; value: root.fmt(root.delivery ? root.delivery.relayInBps : NaN, "bps") }
                            Tile { label: "Relay out"; value: root.fmt(root.delivery ? root.delivery.relayOutBps : NaN, "bps") }
                            Tile { label: "Peer store"; value: root.fmt(root.delivery ? root.delivery.peerStore : NaN) }
                            Tile { label: "Kademlia peers"; value: root.fmt(root.delivery ? root.delivery.kadPeers : NaN) }
                            Tile { label: "Mix pool"; value: root.fmt(root.delivery ? root.delivery.mixPool : NaN) }
                            Tile { label: "Uptime"; value: root.fmt(root.delivery ? root.delivery.uptime : NaN, "s") }
                        }

                        Text {
                            visible: root.stackState === "running"
                            text: "Modules reporting"
                            color: "#e6edf3"
                            font.pixelSize: 16
                            font.bold: true
                        }

                        Repeater {
                            model: root.stackState === "running" ? (root.summary.modules || []) : []
                            RowLayout {
                                Layout.fillWidth: true
                                Text { text: modelData.name; color: "#e6edf3"; font.pixelSize: 13; Layout.fillWidth: true }
                                Text { text: modelData.series + " series"; color: "#8b949e"; font.pixelSize: 13 }
                            }
                        }
                    }

                    Item { Layout.preferredHeight: 8 }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 26
            color: "#161b22"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 18

                Text {
                    text: root.ready && root.backend ? root.backend.versions : ""
                    color: "#8b949e"
                    font.pixelSize: 11
                }
                Text {
                    text: root.ready && root.backend && root.backend.prometheusUrl !== ""
                        ? "Prometheus " + root.backend.prometheusUrl : ""
                    color: "#8b949e"
                    font.pixelSize: 11
                }
                Text {
                    text: root.ready && root.backend && root.backend.metricsUrl !== ""
                        ? "OpenMetrics " + root.backend.metricsUrl : ""
                    color: "#8b949e"
                    font.pixelSize: 11
                }
                Item { Layout.fillWidth: true }
                Text {
                    text: root.ready && root.backend ? root.backend.dataDir : ""
                    color: "#8b949e"
                    font.pixelSize: 11
                    elide: Text.ElideMiddle
                    Layout.maximumWidth: 360
                }
            }
        }
    }
}
