// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.0
import Sailfish.Silica 1.0

Page {
    id: page

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: column.height + Theme.paddingLarge

        Column {
            id: column
            width: parent.width

            PageHeader {
                title: qsTr("Car")
            }

            TextSwitch {
                text: qsTr("Play when the car connects")
                description: qsTr("Carries on with the last music, on this phone, when the "
                                  + "car's Bluetooth connects. Wave does not have to be open. "
                                  + "Music already playing on another device is left alone")
                checked: carResume.enabled
                automaticCheck: false
                onClicked: carResume.enabled = !carResume.enabled
            }

            TextField {
                width: parent.width
                label: qsTr("Bluetooth name of the car")
                placeholderText: label
                text: carResume.carName
                inputMethodHints: Qt.ImhNoPredictiveText
                EnterKey.iconSource: "image://theme/icon-m-enter-close"
                EnterKey.onClicked: focus = false
                onTextChanged: carResume.carName = text
            }

            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                font.pixelSize: Theme.fontSizeExtraSmall
                color: Theme.secondaryHighlightColor
                text: carResume.enabled && carResume.carName === ""
                      ? qsTr("Fill in the name, or nothing will start")
                      : qsTr("As it is listed in Settings, under Bluetooth. Part of the name is enough")
            }
        }
    }
}
