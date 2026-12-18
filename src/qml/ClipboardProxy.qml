import QtQuick

// Writes text to the system clipboard via a hidden TextEdit, the one QML-native
// path (no C++ GUI code, no legacy `logos.request("copyToClipboard")`).
// Note: under Linux Form A (`qt-host.presentation.1`, PRESENTATION-PROFILE.md §9),
// sandboxed views have no host clipboard; pair copy buttons with SelectableText.
Item {
    id: root

    visible: false

    function copy(text) {
        if (!text || text === "")
            return;
        proxy.text = text;
        proxy.selectAll();
        proxy.copy();
        proxy.text = "";
    }

    TextEdit {
        id: proxy
        visible: false
    }
}
