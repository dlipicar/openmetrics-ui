import QtQuick

import Logos.Theme

// Read-only, mouse-selectable plain text carrying LogosText typography defaults.
// Uses a plain TextEdit (no Qt 6.12.1 TextEditingContextMenu popup) so URLs and
// endpoints remain directly selectable even under Form A clipboard isolation.
TextEdit {
    id: root

    readOnly: true
    selectByMouse: true
    textFormat: TextEdit.PlainText
    wrapMode: TextEdit.Wrap
    font.family: Theme.typography.publicSans
    font.pixelSize: Theme.typography.primaryText
    font.weight: Theme.typography.weightRegular
    color: Theme.palette.text
}
