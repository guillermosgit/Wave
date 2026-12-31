// SPDX-License-Identifier: GPL-3.0-or-later

#include "spotifyplayer.h"
#include "spotifyapi.h"
#include "settings.h"
#include "spotifyauth.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QVariantMap>

namespace {

// Spotify reports the new playback state a moment after a command succeeds.
const int CommandSettleMs = 700;
// A receiver that was just switched on takes longer.
const int StartCheckMs = 2000;
const int StartChecks = 6;
// How often the position in the song is written down while it plays.
const int RememberMs = 30000;
// Resuming in the car waits for the network and for the receiver to show up.
const int ResumeRetryMs = 6000;
const int ResumeTries = 20;

// Since February 2026 the library endpoints take Spotify URIs rather than ids,
// and one /me/library replaces the per-type paths such as /me/tracks.
QString libraryQuery(const QString &trackId)
{
    return QStringLiteral("?uris=spotify%3Atrack%3A") + trackId;
}

} // namespace

SpotifyPlayer::SpotifyPlayer(SpotifyApi *api, SpotifyAuth *auth, QObject *parent)
    : QObject(parent)
    , m_api(api)
    , m_auth(auth)
    , m_active(false)
    , m_playing(false)
    , m_durationMs(0)
    , m_progressMs(0)
    , m_seekable(false)
    , m_shuffle(false)
    , m_saved(false)
    , m_lastPlaying(false)
    , m_resumeTriesLeft(0)
    , m_resumeTry(0)
{
    m_looseTracks = QSettings(settingsFile(), QSettings::IniFormat)
            .value(QStringLiteral("last/tracks")).toStringList();
    m_resumeTimer.setSingleShot(true);
    m_resumeTimer.setInterval(ResumeRetryMs);
    connect(&m_resumeTimer, &QTimer::timeout, this, &SpotifyPlayer::tryResume);

    // A login made before Wave asked for user-library-modify cannot tell
    // whether a song is liked, so ask again once the permission arrives.
    connect(m_auth, &SpotifyAuth::libraryWriteChanged, this, &SpotifyPlayer::checkSaved);

    m_pollTimer.setInterval(5000);
    connect(&m_pollTimer, &QTimer::timeout, this, &SpotifyPlayer::refresh);

    connect(m_auth, &SpotifyAuth::loggedInChanged, this, [this]() {
        if (m_auth->loggedIn()) {
            refresh();
        } else {
            applyState(QJsonObject());
            m_devices.clear();
            emit devicesChanged();
            finishResume();
            m_looseTracks.clear();
            m_lastContext.clear();
            m_lastTrack.clear();
            QSettings(settingsFile(), QSettings::IniFormat).remove(QStringLiteral("last"));
        }
    });
}

void SpotifyPlayer::setPolling(bool polling)
{
    if (polling == m_pollTimer.isActive())
        return;
    if (polling) {
        m_pollTimer.start();
        refresh();
    } else {
        m_pollTimer.stop();
    }
    emit pollingChanged();
}

void SpotifyPlayer::setPollInterval(int ms)
{
    if (ms == m_pollTimer.interval())
        return;
    m_pollTimer.setInterval(ms);
    emit pollIntervalChanged();
}

void SpotifyPlayer::refresh()
{
    if (!m_auth->loggedIn())
        return;
    m_api->get(QStringLiteral("/me/player?additional_types=track,episode"),
               [this](int status, const QByteArray &data) {
        // 204 means there is no active playback session.
        if (status == 204)
            applyState(QJsonObject());
        else if (status == 200)
            applyState(QJsonDocument::fromJson(data).object());
    });
}

void SpotifyPlayer::refreshDevices()
{
    m_api->get(QStringLiteral("/me/player/devices"), [this](int status, const QByteArray &data) {
        if (status == 200)
            applyDevices(data);
    });
}

void SpotifyPlayer::play()
{
    command("PUT", QStringLiteral("/me/player/play"));
    // Count from here, so the song carries on from where it was left.
    setProgress(m_progressMs);
    m_playing = true;
    emit playbackChanged();
}

void SpotifyPlayer::pause()
{
    command("PUT", QStringLiteral("/me/player/pause"));
    // Freeze the counting at wherever the song had got to.
    setProgress(livePositionMs());
    m_playing = false;
    emit playbackChanged();
}

void SpotifyPlayer::togglePlay()
{
    if (m_playing)
        pause();
    else
        play();
}

void SpotifyPlayer::next()
{
    command("POST", QStringLiteral("/me/player/next"));
    setProgress(0); // Another song is starting; the next poll says which.
}

void SpotifyPlayer::previous()
{
    command("POST", QStringLiteral("/me/player/previous"));
    setProgress(0);
}

void SpotifyPlayer::seek(int positionMs)
{
    command("PUT", QStringLiteral("/me/player/seek?position_ms=%1").arg(positionMs));
    setProgress(positionMs);
    emit playbackChanged();
    emit seeked(positionMs);
}

void SpotifyPlayer::seekBy(int deltaMs)
{
    if (!m_seekable)
        return;
    const int wanted = livePositionMs() + deltaMs;
    seek(qBound(0, wanted, m_durationMs > 0 ? m_durationMs : wanted));
}

int SpotifyPlayer::livePositionMs() const
{
    if (!m_active)
        return 0;
    if (!m_playing || !m_sinceProgress.isValid())
        return m_progressMs;
    const qint64 live = qint64(m_progressMs) + m_sinceProgress.elapsed();
    // Never past the end: by then the next song has started anyway.
    return int(m_durationMs > 0 ? qMin<qint64>(live, m_durationMs) : live);
}

void SpotifyPlayer::setProgress(int positionMs)
{
    m_progressMs = positionMs;
    m_sinceProgress.restart();
}

void SpotifyPlayer::setShuffle(bool enabled)
{
    command("PUT", QStringLiteral("/me/player/shuffle?state=%1").arg(enabled ? "true" : "false"));
    m_shuffle = enabled;
    emit playbackChanged();
}

void SpotifyPlayer::transferTo(const QString &deviceId)
{
    const QJsonObject body {
        { "device_ids", QJsonArray { deviceId } },
        { "play", true }
    };
    m_api->send("PUT", QStringLiteral("/me/player"), QJsonDocument(body).toJson(QJsonDocument::Compact),
                [this](int, const QByteArray &) {
        QTimer::singleShot(CommandSettleMs, this, &SpotifyPlayer::refresh);
        QTimer::singleShot(CommandSettleMs, this, &SpotifyPlayer::refreshDevices);
    });
}

void SpotifyPlayer::transferToDeviceNamed(const QString &name, int attempts, bool onlyIfIdle)
{
    m_api->get(QStringLiteral("/me/player/devices"), [this, name, attempts, onlyIfIdle](int status, const QByteArray &data) {
        if (status != 200)
            return;
        applyDevices(data);

        const QVariantList devices = m_devices;
        for (const QVariant &value : devices) {
            const QVariantMap device = value.toMap();
            if (onlyIfIdle && device.value("active").toBool()
                    && device.value("name").toString() != name) {
                return;
            }
        }
        for (const QVariant &value : devices) {
            const QVariantMap device = value.toMap();
            if (device.value("name").toString() == name && !device.value("restricted").toBool()) {
                transferTo(device.value("id").toString());
                return;
            }
        }

        // A receiver that has just logged in takes a few seconds to show up.
        if (attempts > 1) {
            QTimer::singleShot(2000, this, [this, name, attempts, onlyIfIdle]() {
                transferToDeviceNamed(name, attempts - 1, onlyIfIdle);
            });
        } else {
            emit errorOccurred(tr("\"%1\" did not show up in your Spotify devices.").arg(name));
        }
    });
}

void SpotifyPlayer::playContext(const QString &contextUri, const QString &trackUri)
{
    QJsonObject body { { "context_uri", contextUri } };
    if (!trackUri.isEmpty())
        body.insert("offset", QJsonObject { { "uri", trackUri } });
    command("PUT", QStringLiteral("/me/player/play"), QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_playing = true;
    emit playbackChanged();
}

void SpotifyPlayer::playSong(const QString &trackUri)
{
    findAlbum(trackUri, [this, trackUri](const QString &album) {
        if (album.isEmpty())
            playTracks(QStringList { trackUri }, trackUri);
        else
            playContext(album, trackUri);
    });
}

void SpotifyPlayer::findAlbum(const QString &trackUri, const std::function<void(const QString &)> &done)
{
    const bool episode = trackUri.startsWith(QLatin1String("spotify:episode:"));
    m_api->get((episode ? QStringLiteral("/episodes/") : QStringLiteral("/tracks/"))
               + trackUri.section(QLatin1Char(':'), -1),
               [episode, done](int status, const QByteArray &data) {
        const QJsonObject item = status == 200 ? QJsonDocument::fromJson(data).object() : QJsonObject();
        done(item.value(episode ? "show" : "album").toObject().value("uri").toString());
    });
}

QString SpotifyPlayer::likedContext(const QString &userId)
{
    return QStringLiteral("spotify:user:%1:collection").arg(userId);
}

void SpotifyPlayer::playTracks(const QStringList &trackUris, const QString &startUri)
{
    if (trackUris.isEmpty())
        return;
    m_looseTracks = trackUris;

    QJsonArray uris;
    for (const QString &uri : trackUris)
        uris.append(uri);

    QJsonObject body { { "uris", uris } };
    if (!startUri.isEmpty())
        body.insert("offset", QJsonObject { { "uri", startUri } });
    command("PUT", QStringLiteral("/me/player/play"), QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_playing = true;
    emit playbackChanged();
}

void SpotifyPlayer::command(const QByteArray &verb, const QString &path, const QByteArray &body)
{
    m_api->send(verb, path, body, [this](int, const QByteArray &) {
        QTimer::singleShot(CommandSettleMs, this, &SpotifyPlayer::refresh);
    });
}

void SpotifyPlayer::applyState(const QJsonObject &state)
{
    const QJsonObject item = state.value("item").toObject();
    const QJsonObject album = item.value("album").toObject();

    QStringList artists;
    const QJsonArray artistArray = item.value("artists").toArray();
    for (const QJsonValue &artist : artistArray)
        artists << artist.toObject().value("name").toString();
    // Podcast episodes have a show instead of artists.
    const QString showName = item.value("show").toObject().value("name").toString();
    if (artists.isEmpty() && !showName.isEmpty())
        artists << showName;

    QJsonArray images = album.value("images").toArray();
    if (images.isEmpty())
        images = item.value("images").toArray();

    m_active = !state.isEmpty();
    m_playing = state.value("is_playing").toBool();
    m_trackName = item.value("name").toString();
    m_artists = artists.join(QStringLiteral(", "));
    m_albumName = album.value("name").toString();
    // Spotify lists images largest first.
    m_coverUrl = images.isEmpty() ? QString() : images.at(0).toObject().value("url").toString();
    m_durationMs = item.value("duration_ms").toInt();
    setProgress(state.value("progress_ms").toInt());
    // Spotify says what cannot be done rather than what can.
    const QJsonObject disallows = state.value("actions").toObject().value("disallows").toObject();
    m_seekable = m_active && !disallows.value("seeking").toBool();
    m_shuffle = state.value("shuffle_state").toBool();
    m_deviceName = state.value("device").toObject().value("name").toString();
    emit playbackChanged();

    m_trackUri = item.value("uri").toString();
    remember(state.value("context").toObject().value("uri").toString(),
             item.value("uri").toString(),
             (album.isEmpty() ? item.value("show").toObject() : album).value("uri").toString());

    // Podcast episodes cannot be liked, so they keep an empty track id.
    const QString trackId = item.value("type").toString() == QLatin1String("episode")
            ? QString() : item.value("id").toString();
    if (trackId != m_trackId) {
        m_trackId = trackId;
        m_saved = false;
        emit savedChanged();
        checkSaved();
    }
}

void SpotifyPlayer::toggleSaved()
{
    if (m_trackId.isEmpty())
        return;

    const bool wanted = !m_saved;
    const QString id = m_trackId;
    // Show the new state at once; Spotify is told in the background.
    setSaved(wanted);
    m_api->send(wanted ? "PUT" : "DELETE",
                QStringLiteral("/me/library") + libraryQuery(id), QByteArray(),
                [this, id, wanted](int status, const QByteArray &) {
        if (status == 200 || status == 204)
            return;
        if (id == m_trackId)
            setSaved(!wanted); // Put the heart back the way it was.
    });
}

void SpotifyPlayer::checkSaved()
{
    if (m_trackId.isEmpty())
        return;

    const QString id = m_trackId;
    m_api->get(QStringLiteral("/me/library/contains") + libraryQuery(id),
               [this, id](int status, const QByteArray &data) {
        if (status != 200 || id != m_trackId)
            return;
        const QJsonArray answer = QJsonDocument::fromJson(data).array();
        setSaved(!answer.isEmpty() && answer.at(0).toBool());
    });
}

void SpotifyPlayer::setSaved(bool saved)
{
    if (m_saved == saved)
        return;
    m_saved = saved;
    emit savedChanged();
}

void SpotifyPlayer::applyDevices(const QByteArray &data)
{
    m_devices.clear();
    const QJsonArray devices = QJsonDocument::fromJson(data).object().value("devices").toArray();
    for (const QJsonValue &value : devices) {
        const QJsonObject device = value.toObject();
        QVariantMap map;
        map.insert("id", device.value("id").toString());
        map.insert("name", device.value("name").toString());
        map.insert("type", device.value("type").toString());
        map.insert("active", device.value("is_active").toBool());
        map.insert("restricted", device.value("is_restricted").toBool());
        m_devices.append(map);
    }
    emit devicesChanged();
}

void SpotifyPlayer::remember(const QString &contextUri, const QString &trackUri, const QString &albumUri)
{
    if (trackUri.isEmpty())
        return;
    if (contextUri == m_lastContext && trackUri == m_lastTrack && m_playing == m_lastPlaying
            && m_sinceRemembered.isValid() && m_sinceRemembered.elapsed() < RememberMs) {
        return;
    }
    m_lastContext = contextUri;
    m_lastTrack = trackUri;
    m_lastPlaying = m_playing;
    m_sinceRemembered.start();

    // Without a playlist or album, only songs Wave started itself are known.
    QStringList tracks;
    if (contextUri.isEmpty() && m_looseTracks.contains(trackUri))
        tracks = m_looseTracks;

    QSettings settings(settingsFile(), QSettings::IniFormat);
    settings.setValue(QStringLiteral("last/context"), contextUri);
    settings.setValue(QStringLiteral("last/track"), trackUri);
    settings.setValue(QStringLiteral("last/album"), albumUri);
    settings.setValue(QStringLiteral("last/positionMs"), m_progressMs);
    settings.setValue(QStringLiteral("last/tracks"), tracks);
}

QString SpotifyPlayer::lastContext() const
{
    return QSettings(settingsFile(), QSettings::IniFormat).value(QStringLiteral("last/context")).toString();
}

void SpotifyPlayer::playbackStarted(const QString &trackUri)
{
    QTimer::singleShot(CommandSettleMs, this, &SpotifyPlayer::refresh);
    refreshUntilPlaying(trackUri, StartChecks);
}

void SpotifyPlayer::refreshUntilPlaying(const QString &trackUri, int attempts)
{
    QTimer::singleShot(StartCheckMs, this, [this, trackUri, attempts]() {
        if (m_active && m_playing && !m_trackUri.isEmpty() && (trackUri.isEmpty() || m_trackUri == trackUri))
            return;
        refresh();
        if (attempts > 1)
            refreshUntilPlaying(trackUri, attempts - 1);
    });
}

void SpotifyPlayer::resumeLast(const QString &deviceName)
{
    m_resumeDevice = deviceName;
    m_resumeTriesLeft = ResumeTries;
    tryResume();
}

void SpotifyPlayer::finishResume()
{
    m_resumeDevice.clear();
    m_resumeTimer.stop();
    ++m_resumeTry;
}

void SpotifyPlayer::tryResume()
{
    if (m_resumeDevice.isEmpty())
        return;
    if (m_resumeTriesLeft-- <= 0) {
        emit errorOccurred(tr("Could not carry on with the music in the car."));
        finishResume();
        return;
    }

    // The next try comes unless this one gets all the way, whatever stops it.
    m_resumeTimer.start();
    const int attempt = ++m_resumeTry;
    m_api->get(QStringLiteral("/me/player?additional_types=track,episode"),
               [this, attempt](int status, const QByteArray &data) {
        if (attempt != m_resumeTry || (status != 200 && status != 204))
            return;
        const QJsonObject state = status == 200 ? QJsonDocument::fromJson(data).object() : QJsonObject();
        if (state.value("is_playing").toBool()) {
            applyState(state);
            finishResume();
            return;
        }
        const bool sessionAlive = state.value("item").isObject();
        m_api->get(QStringLiteral("/me/player/devices"),
                   [this, attempt, sessionAlive](int status, const QByteArray &data) {
            if (attempt != m_resumeTry || status != 200)
                return;
            applyDevices(data);
            for (const QVariant &value : m_devices) {
                const QVariantMap device = value.toMap();
                if (device.value("name").toString() == m_resumeDevice
                        && !device.value("restricted").toBool()) {
                    resumeOnDevice(device.value("id").toString(), sessionAlive);
                    return;
                }
            }
        });
    });
}

void SpotifyPlayer::resumeOnDevice(const QString &deviceId, bool sessionAlive)
{
    QList<QByteArray> bodies;
    const QSettings settings(settingsFile(), QSettings::IniFormat);
    const QString context = settings.value(QStringLiteral("last/context")).toString();
    const QString track = settings.value(QStringLiteral("last/track")).toString();
    const int position = settings.value(QStringLiteral("last/positionMs")).toInt();

    if (!sessionAlive && !track.isEmpty()) {
        const QJsonObject offset { { "uri", track } };
        if (!context.isEmpty()) {
            bodies << QJsonDocument(QJsonObject { { "context_uri", context }, { "offset", offset },
                                                  { "position_ms", position } })
                      .toJson(QJsonDocument::Compact);
            // A daily mix may have dropped the song since.
            bodies << QJsonDocument(QJsonObject { { "context_uri", context } })
                      .toJson(QJsonDocument::Compact);
        }
        // The receiver on the phone cannot play songs without a list.
        const QString album = settings.value(QStringLiteral("last/album")).toString();
        if (!album.isEmpty() && album != context) {
            bodies << QJsonDocument(QJsonObject { { "context_uri", album }, { "offset", offset },
                                                  { "position_ms", position } })
                      .toJson(QJsonDocument::Compact);
        }
        QStringList tracks = settings.value(QStringLiteral("last/tracks")).toStringList();
        if (!tracks.contains(track))
            tracks = QStringList { track };
        bodies << QJsonDocument(QJsonObject { { "uris", QJsonArray::fromStringList(tracks) },
                                              { "offset", offset }, { "position_ms", position } })
                  .toJson(QJsonDocument::Compact);
    }
    sendResume(deviceId, bodies);
}

void SpotifyPlayer::sendResume(const QString &deviceId, const QList<QByteArray> &bodies)
{
    const int attempt = m_resumeTry;
    const auto answered = [this, attempt, deviceId, bodies](int status, const QByteArray &) {
        if (attempt != m_resumeTry)
            return;
        if (status >= 200 && status < 300) {
            finishResume();
            QTimer::singleShot(CommandSettleMs, this, &SpotifyPlayer::refresh);
        } else if (!bodies.isEmpty() && (status == 400 || status == 403 || status == 404)) {
            sendResume(deviceId, bodies.mid(1));
        }
    };

    if (bodies.isEmpty()) {
        // Spotify still has the session, or there is nothing better to go by.
        const QJsonObject body { { "device_ids", QJsonArray { deviceId } }, { "play", true } };
        m_api->send("PUT", QStringLiteral("/me/player"),
                    QJsonDocument(body).toJson(QJsonDocument::Compact), answered);
    } else {
        m_api->send("PUT", QStringLiteral("/me/player/play?device_id=") + deviceId,
                    bodies.first(), answered);
    }
}
