// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.0
import Sailfish.Silica 1.0

Page {
    id: page

    // Other pages find the library by this name to come back to it.
    objectName: "libraryPage"

    property string query: ""

    // What the list shows: the library, or what the search found.
    readonly property var entries: query === "" ? spotifyBrowser.home : spotifyBrowser.searchResults
    onEntriesChanged: updateRows()

    // The list keeps one model whose rows are replaced, rather than getting a
    // new model each time. With a new model a list always makes its first row
    // the current one, which takes the focus from the search field and closes
    // the keyboard while the user is typing.
    function updateRows() {
        rows.clear()
        for (var i = 0; i < entries.length; i++)
            rows.append({ "position": i })
    }

    function open(item) {
        switch (item.kind) {
        case "liked":
            spotifyBrowser.loadLikedSongs()
            pageStack.push(Qt.resolvedUrl("TrackListPage.qml"))
            break
        case "playlist":
            // Spotify rarely lets apps read playlists made by someone else, so
            // tapping one plays it. Press and hold to try the song list anyway.
            if (item.followed === true)
                page.play(item)
            else
                page.showSongs(item)
            break
        case "album":
            spotifyBrowser.loadAlbum(item.id, item.name)
            pageStack.push(Qt.resolvedUrl("TrackListPage.qml"))
            break
        case "track":
            spotifyPlayer.playTracks([item.uri], item.uri)
            pageStack.push(Qt.resolvedUrl("PlayerPage.qml"))
            break
        }
    }

    function showSongs(item) {
        spotifyBrowser.loadPlaylist(item.id, item.name)
        pageStack.push(Qt.resolvedUrl("TrackListPage.qml"))
    }

    function play(item) {
        spotifyPlayer.playContext(item.uri, "")
        pageStack.push(Qt.resolvedUrl("PlayerPage.qml"))
    }

    Component.onCompleted: {
        updateRows()
        if (spotifyBrowser.home.length === 0)
            spotifyBrowser.refreshHome()
    }

    Timer {
        id: searchTimer
        interval: 700
        onTriggered: spotifyBrowser.search(page.query)
    }

    ListModel {
        id: rows
    }

    SilicaListView {
        id: listView
        anchors.fill: parent
        model: rows
        // No current row, or new rows would take the focus from the search field.
        currentIndex: -1

        header: Column {
            width: listView.width

            PageHeader {
                title: qsTr("Library")
            }

            SearchField {
                width: parent.width
                placeholderText: qsTr("Search Spotify")
                inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                EnterKey.iconSource: "image://theme/icon-m-enter-close"
                EnterKey.onClicked: focus = false
                onTextChanged: {
                    page.query = text.trim()
                    if (page.query !== "")
                        searchTimer.restart()
                    else
                        searchTimer.stop()
                }
            }
        }

        PullDownMenu {
            MenuItem {
                text: qsTr("About")
                onClicked: pageStack.push(Qt.resolvedUrl("AboutPage.qml"))
            }
            MenuItem {
                text: qsTr("Account")
                onClicked: pageStack.push(Qt.resolvedUrl("AccountPage.qml"))
            }
            MenuItem {
                text: qsTr("Devices")
                visible: spotifyAuth.loggedIn
                onClicked: pageStack.push(Qt.resolvedUrl("DevicesPage.qml"))
            }
            MenuItem {
                text: qsTr("Now playing")
                visible: spotifyAuth.loggedIn
                onClicked: pageStack.push(Qt.resolvedUrl("PlayerPage.qml"))
            }
            MenuItem {
                // Discover Weekly and the other "Made for you" playlists are
                // not in the Spotify API, so they are kept by their link on a
                // page of their own.
                text: qsTr("Made for you")
                visible: spotifyAuth.loggedIn
                onClicked: pageStack.push(Qt.resolvedUrl("MadeForYouPage.qml"))
            }
            MenuItem {
                text: qsTr("Refresh")
                onClicked: page.query === "" ? spotifyBrowser.refreshHome() : spotifyBrowser.search(page.query)
            }
        }

        ViewPlaceholder {
            // Logins made before Wave asked for library access can only control playback.
            enabled: spotifyAuth.loggedIn && !spotifyAuth.libraryAccess
            text: qsTr("Log in to Spotify again")
            hintText: qsTr("Wave needs new permission to read your playlists and saved music. Pull down, open Account, log out and log in again.")
        }

        ViewPlaceholder {
            enabled: spotifyAuth.libraryAccess && listView.count === 0 && !spotifyBrowser.busy
            text: page.query === "" ? qsTr("Nothing here yet") : qsTr("Nothing found")
            hintText: page.query === ""
                      ? qsTr("Your playlists and saved albums show up here. Pull down to add "
                             + "a playlist by its link.")
                      : qsTr("Spotify returns at most 10 results of each kind")
        }

        delegate: ListItem {
            id: row

            // Empty for a moment while the rows are being replaced.
            readonly property var entry: page.entries[model.position] || ({})
            property bool isHeader: entry.kind === "header"

            width: listView.width
            contentHeight: isHeader ? Theme.itemSizeExtraSmall : Theme.itemSizeMedium
            enabled: !isHeader
            onClicked: page.open(row.entry)
            menu: row.entry.followed === true ? followedMenu : null

            Component {
                id: followedMenu
                ContextMenu {
                    MenuItem {
                        text: qsTr("Play")
                        onClicked: page.play(row.entry)
                    }
                    MenuItem {
                        text: qsTr("Show songs")
                        onClicked: page.showSongs(row.entry)
                    }
                    MenuItem {
                        text: qsTr("Remove")
                        visible: row.entry.added === true
                        onClicked: spotifyBrowser.removeAddedPlaylist(row.entry.id)
                    }
                }
            }

            SectionHeader {
                visible: row.isHeader
                text: row.entry.name || ""
            }

            Row {
                visible: !row.isHeader
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                height: parent.height
                spacing: Theme.paddingMedium

                Image {
                    id: cover
                    anchors.verticalCenter: parent.verticalCenter
                    width: visible ? height : 0
                    height: Theme.itemSizeSmall
                    source: row.entry.image || ""
                    visible: !!row.entry.image
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                }

                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width - (cover.visible ? cover.width + parent.spacing : 0)

                    Label {
                        width: parent.width
                        text: row.entry.name || ""
                        color: row.highlighted ? Theme.highlightColor : Theme.primaryColor
                        truncationMode: TruncationMode.Fade
                    }

                    Label {
                        width: parent.width
                        text: row.entry.subtitle || ""
                        font.pixelSize: Theme.fontSizeExtraSmall
                        color: row.highlighted ? Theme.secondaryHighlightColor : Theme.secondaryColor
                        truncationMode: TruncationMode.Fade
                    }
                }
            }
        }

        VerticalScrollDecorator { }
    }

    BusyIndicator {
        anchors.centerIn: parent
        size: BusyIndicatorSize.Large
        running: spotifyBrowser.busy && listView.count === 0
    }

    Connections {
        target: spotifyPlayer
        onErrorOccurred: errorLabel.show(message)
    }

    Connections {
        // Wave opens here, so the library may still be waiting for the login.
        target: spotifyAuth
        onLibraryAccessChanged: {
            if (spotifyAuth.libraryAccess && spotifyBrowser.home.length === 0)
                spotifyBrowser.refreshHome()
        }
    }

    Label {
        id: errorLabel

        function show(message) {
            text = message
            hideTimer.restart()
        }

        anchors {
            left: parent.left
            right: parent.right
            bottom: parent.bottom
            margins: Theme.horizontalPageMargin
        }
        visible: text !== ""
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        font.pixelSize: Theme.fontSizeSmall
        color: Theme.highlightColor

        Timer {
            id: hideTimer
            interval: 6000
            onTriggered: errorLabel.text = ""
        }
    }
}
