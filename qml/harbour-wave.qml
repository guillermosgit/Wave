// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.0
import Sailfish.Silica 1.0
import Amber.Mpris 1.0
import Wave 1.0
import "pages"

ApplicationWindow {
    initialPage: Component { LibraryPage { } }
    cover: Qt.resolvedUrl("cover/CoverPage.qml")
    allowedOrientations: defaultAllowedOrientations
    _defaultPageOrientations: defaultAllowedOrientations

    // Poll often while Wave is on screen and slowly while it is only a cover,
    // to stay well inside Spotify's development mode quota.
    Binding {
        target: spotifyPlayer
        property: "polling"
        value: spotifyAuth.loggedIn
    }
    Binding {
        target: spotifyPlayer
        property: "pollInterval"
        value: Qt.application.state === Qt.ApplicationActive ? 5000 : 30000
    }

    // Lock screen, headset and Bluetooth controls. They go through the Web API,
    // so they work both for this phone and for other Spotify Connect devices.
    MprisPlayer {
        id: mprisPlayer

        // After a long pause Spotify forgets what was playing, and then there
        // is nothing to resume. Playback can still be moved to this phone,
        // which picks the music up again, so keep Play working from the car.
        readonly property bool canResumeHere: spotifyAuth.loggedIn && !spotifyPlayer.active
                                              && librespot.state === Librespot.Running

        function resumeHere() {
            spotifyPlayer.transferToDeviceNamed(librespot.deviceName)
        }

        serviceName: "harbour-wave"
        identity: "Wave"
        desktopEntry: "harbour-wave"

        // MPRIS clients read CanControl once and don't expect it to change, so keep
        // it true and enable the individual actions instead.
        canControl: true
        canPlay: canPause || canResumeHere
        canPause: spotifyAuth.loggedIn && spotifyPlayer.active
        canGoNext: canPause
        canGoPrevious: canPause
        canSeek: canPause && spotifyPlayer.seekable
        canRaise: true

        playbackStatus: !spotifyPlayer.active ? Mpris.Stopped
                                              : spotifyPlayer.playing ? Mpris.Playing : Mpris.Paused

        metaData {
            title: spotifyPlayer.trackName
            contributingArtist: spotifyPlayer.artists
            albumTitle: spotifyPlayer.albumName
            artUrl: spotifyPlayer.coverUrl
            duration: spotifyPlayer.durationMs
        }

        // A car stereo draws a progress bar of its own and asks for the
        // position every time it redraws it. Spotify is only polled every few
        // seconds, so the answer comes from Wave's own clock instead.
        onPositionRequested: position = spotifyPlayer.livePositionMs()
        onSeekRequested: spotifyPlayer.seekBy(offset)
        // Here "position" is the one being asked for, not the property above.
        onSetPositionRequested: spotifyPlayer.seek(position)

        onPlayRequested: canResumeHere ? resumeHere() : spotifyPlayer.play()
        onPauseRequested: spotifyPlayer.pause()
        onPlayPauseRequested: canResumeHere ? resumeHere() : spotifyPlayer.togglePlay()
        onNextRequested: spotifyPlayer.next()
        onPreviousRequested: spotifyPlayer.previous()
        onRaiseRequested: appService.activate()
    }

    Connections {
        target: spotifyPlayer
        // Move the car's progress bar the moment the song jumps, rather than
        // leaving it wrong until the stereo next asks where the song is.
        onSeeked: mprisPlayer.seeked(positionMs)
    }
}
