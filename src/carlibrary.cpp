// SPDX-License-Identifier: GPL-3.0-or-later

#include "carlibrary.h"
#include "librespotcontroller.h"
#include "spotifyapi.h"
#include "spotifyauth.h"
#include "spotifybrowser.h"
#include "spotifyplayer.h"

#include <QDBusConnection>
#include <QJsonDocument>
#include <QSharedPointer>
#include <QUrl>
#include <QUrlQuery>

namespace {

const int PageSize = 50;
// Spotify caps searches and an artist's albums at 10 per request.
const int SmallPageSize = 10;
const int MaxSongPages = 6;
const int MaxArtistPages = 3;

// The caller waits longer than this for its answer.
const int LookTimeoutMs = 18000;
const int PlayTimeoutMs = 45000;
const int CacheMs = 5 * 60 * 1000;
const int ReceiverRetryMs = 2000;

const char *const Liked = "liked";
// The context of loose songs, which have none on Spotify.
const char *const Queue = "queue";

QString idOf(const QString &uri)
{
    return uri.section(QLatin1Char(':'), -1);
}

bool isKind(const QString &uri, const char *kind)
{
    return uri.startsWith(QStringLiteral("spotify:%1:").arg(QLatin1String(kind)));
}

bool isLikedContext(const QString &uri)
{
    // What Spotify's own apps play Liked songs from.
    return uri == QLatin1String(Liked) || uri.endsWith(QLatin1String(":collection"));
}

QJsonObject parse(const QByteArray &data)
{
    return QJsonDocument::fromJson(data).object();
}

QJsonObject failure(const QString &message)
{
    return QJsonObject { { "error", message } };
}

QString statusMessage(int status)
{
    if (status == 0)
        return QObject::tr("Could not reach Spotify");
    if (status == 403 || status == 404)
        return QObject::tr("Spotify does not let apps read this list");
    return QObject::tr("Spotify could not be read (error %1)").arg(status);
}

// The smallest picture that still looks right in a list. Spotify lists them
// largest first, and leaves the sizes out for some playlists.
QString smallImage(const QJsonObject &object)
{
    const QJsonArray images = object.value("images").toArray();
    for (int i = images.size() - 1; i > 0; --i) {
        const QJsonObject image = images.at(i).toObject();
        if (image.value("width").toInt() >= 64)
            return image.value("url").toString();
    }
    return images.isEmpty() ? QString() : images.at(0).toObject().value("url").toString();
}

QString artistNames(const QJsonObject &object)
{
    QStringList names;
    for (const QJsonValue &artist : object.value("artists").toArray())
        names << artist.toObject().value("name").toString();
    return names.join(QStringLiteral(", "));
}

QJsonObject makeItem(const char *kind, const QString &uri, const QString &name,
                     const QString &subtitle = QString(), const QString &image = QString())
{
    return QJsonObject { { "kind", QLatin1String(kind) }, { "uri", uri }, { "name", name },
                         { "subtitle", subtitle }, { "image", image } };
}

QJsonObject playlistItem(const QJsonObject &playlist)
{
    // The "tracks" field was renamed to "items" in February 2026.
    const QJsonObject songs = playlist.value(playlist.contains("items") ? "items" : "tracks").toObject();
    const QJsonObject owner = playlist.value("owner").toObject();
    QJsonObject item = makeItem("playlist", playlist.value("uri").toString(),
                                playlist.value("name").toString(),
                                songs.contains("total") ? QObject::tr("%1 songs").arg(songs.value("total").toInt())
                                                        : owner.value("display_name").toString(),
                                smallImage(playlist));
    // Spotify keeps the songs of the playlists it makes itself to its own apps.
    if (owner.value("id").toString() == QLatin1String("spotify"))
        item.insert("open", false);
    return item;
}

QJsonObject albumItem(const QJsonObject &album)
{
    return makeItem("album", album.value("uri").toString(), album.value("name").toString(),
                    artistNames(album), smallImage(album));
}

QJsonObject trackItem(const QJsonObject &track, const QString &image = QString())
{
    QString by = artistNames(track);
    if (by.isEmpty())
        by = track.value("show").toObject().value("name").toString();
    QString picture = image;
    if (picture.isEmpty())
        picture = smallImage(track.value("album").toObject());
    if (picture.isEmpty())
        picture = smallImage(track); // Podcast episodes have their own.
    return makeItem("track", track.value("uri").toString(), track.value("name").toString(), by, picture);
}

// Local files and songs that are gone have no Spotify URI and cannot be played.
bool playable(const QJsonObject &track)
{
    const QString uri = track.value("uri").toString();
    return isKind(uri, "track") || isKind(uri, "episode");
}

// Entries of playlists and Liked songs hold the song in "item" or "track".
QJsonArray songsFrom(const QJsonArray &entries, bool nested, const QString &image = QString())
{
    QJsonArray songs;
    for (const QJsonValue &value : entries) {
        QJsonObject song = value.toObject();
        if (nested)
            song = song.value(song.value("item").isObject() ? "item" : "track").toObject();
        if (playable(song))
            songs.append(trackItem(song, image));
    }
    return songs;
}

void appendSection(QJsonArray *items, const QString &title, const QJsonArray &section)
{
    if (section.isEmpty())
        return;
    items->append(makeItem("header", QString(), title));
    for (const QJsonValue &item : section)
        items->append(item);
}

QStringList trackUris(const QJsonObject &answer)
{
    QStringList uris;
    for (const QJsonValue &value : answer.value("items").toArray()) {
        const QJsonObject item = value.toObject();
        if (item.value("kind").toString() == QLatin1String("track"))
            uris << item.value("uri").toString();
    }
    return uris;
}

QJsonObject looseBody(const QStringList &tracks, const QString &track)
{
    QJsonObject body { { "uris", QJsonArray::fromStringList(tracks) } };
    if (!track.isEmpty())
        body.insert("offset", QJsonObject { { "uri", track } });
    return body;
}

} // namespace

CarLibrary::CarLibrary(QObject *parent)
    : QObject(parent)
    , m_api(nullptr)
    , m_auth(nullptr)
    , m_player(nullptr)
    , m_browser(nullptr)
    , m_librespot(nullptr)
{
}

void CarLibrary::setUp(SpotifyApi *api, SpotifyAuth *auth, SpotifyPlayer *player,
                       SpotifyBrowser *browser, LibrespotController *librespot)
{
    m_api = api;
    m_auth = auth;
    m_player = player;
    m_browser = browser;
    m_librespot = librespot;

    m_playTimeout.setSingleShot(true);
    m_playTimeout.setInterval(PlayTimeoutMs);
    connect(&m_playTimeout, &QTimer::timeout, this, [this]() {
        finishPlay(m_librespot->state() == LibrespotController::NeedsLogin
                   ? tr("Open Devices in Wave on the phone and log in once more")
                   : tr("The phone's player did not start"));
    });
    connect(m_librespot, &LibrespotController::stateChanged, this, [this]() {
        // Goes on here if the receiver does not announce itself (see main.cpp).
        if (m_librespot->state() == LibrespotController::Running)
            QTimer::singleShot(0, this, [this]() { receiverReady(); });
        else if (m_librespot->state() == LibrespotController::Stopped && m_playing.waiting)
            finishPlay(tr("The phone's player stopped: %1").arg(m_librespot->lastError()));
    });
    // Another account has other lists.
    connect(m_auth, &SpotifyAuth::loggedInChanged, this, [this]() {
        m_cache.clear();
        m_userId.clear();
    });
}

bool CarLibrary::registerObject()
{
    return QDBusConnection::sessionBus().registerObject(QStringLiteral("/harbour_wave/library"), this,
                                                        QDBusConnection::ExportScriptableSlots);
}

CarLibrary::Reply CarLibrary::delayReply(int timeoutMs)
{
    emit used();
    if (!calledFromDBus())
        return [](const QJsonObject &) { };

    setDelayedReply(true);
    const QDBusMessage call = message();
    const QDBusConnection bus = connection();
    const QSharedPointer<bool> answered(new bool(false));
    const Reply reply = [call, bus, answered](const QJsonObject &answer) {
        if (*answered)
            return;
        *answered = true;
        bus.send(call.createReply(QString::fromUtf8(QJsonDocument(answer).toJson(QJsonDocument::Compact))));
    };
    // Requests are dropped without an answer while Spotify is limiting Wave.
    QTimer::singleShot(timeoutMs, this, [reply]() { reply(failure(tr("Spotify did not answer in time"))); });
    return reply;
}

bool CarLibrary::canAsk(const Reply &reply) const
{
    if (!m_auth->loggedIn()) {
        reply(failure(tr("Log in to Spotify in Wave on the phone first")));
        return false;
    }
    if (m_api->rateLimited()) {
        reply(failure(tr("Spotify asked Wave to slow down. Try again in a moment.")));
        return false;
    }
    return true;
}

QJsonObject CarLibrary::makeAnswer(const QString &title, const QString &context, const QJsonArray &items) const
{
    return QJsonObject { { "title", title }, { "context", context },
                         { "track", m_player->trackUri() }, { "items", items } };
}

void CarLibrary::remember(const QString &uri, const QJsonObject &answer)
{
    Cached cached;
    cached.answer = answer;
    cached.age.start();
    m_cache.insert(uri, cached);
}

void CarLibrary::fetchPages(const QString &path, int pageSize, int maxPages, const PagesCallback &done,
                            const QJsonArray &sofar)
{
    const QString separator = path.contains(QLatin1Char('?')) ? QStringLiteral("&") : QStringLiteral("?");
    const int offset = sofar.size();
    m_api->get(path + separator + QStringLiteral("limit=%1&offset=%2").arg(pageSize).arg(offset),
               [this, path, pageSize, maxPages, done, sofar](int status, const QByteArray &data) {
        if (status != 200) {
            // Half a list is better than none.
            done(sofar.isEmpty() ? status : 200, sofar);
            return;
        }
        const QJsonObject page = parse(data);
        const QJsonArray entries = page.value("items").toArray();
        QJsonArray all = sofar;
        for (const QJsonValue &entry : entries)
            all.append(entry);
        if (entries.size() < pageSize || maxPages <= 1 || all.size() >= page.value("total").toInt())
            done(200, all);
        else
            fetchPages(path, pageSize, maxPages - 1, done, all);
    });
}

QString CarLibrary::current()
{
    const Reply reply = delayReply(LookTimeoutMs);
    if (!canAsk(reply))
        return QString();

    m_api->get(QStringLiteral("/me/player?additional_types=track,episode"),
               [this, reply](int status, const QByteArray &data) {
        if (status != 200 && status != 204) {
            reply(failure(statusMessage(status)));
            return;
        }
        const QJsonObject state = parse(data);
        const bool playing = state.value("item").isObject();
        // With nothing going on, show what played last.
        const QString context = playing ? state.value("context").toObject().value("uri").toString()
                                        : m_player->lastContext();
        const QString track = playing ? state.value("item").toObject().value("uri").toString() : QString();
        const Reply withTrack = [reply, track](const QJsonObject &answer) {
            QJsonObject fresh = answer;
            if (!fresh.contains("error"))
                fresh.insert("track", track);
            reply(fresh);
        };

        if (context.isEmpty()) {
            if (playing)
                loadQueue(withTrack);
            else
                reply(makeAnswer(tr("Nothing is playing"), QString(), QJsonArray()));
            return;
        }
        load(context, [this, withTrack, playing](const QJsonObject &answer) {
            // Discover Weekly and the like cannot be read, but what comes next can.
            if (answer.contains("error") && playing)
                loadQueue(withTrack);
            else
                withTrack(answer);
        });
    });
    return QString();
}

void CarLibrary::loadQueue(const Reply &reply)
{
    m_api->get(QStringLiteral("/me/player/queue"), [this, reply](int status, const QByteArray &data) {
        if (status != 200) {
            reply(failure(statusMessage(status)));
            return;
        }
        const QJsonObject queue = parse(data);
        QJsonArray entries { queue.value("currently_playing") };
        for (const QJsonValue &entry : queue.value("queue").toArray())
            entries.append(entry);
        reply(makeAnswer(tr("Up next"), QLatin1String(Queue), songsFrom(entries, false)));
    });
}

QString CarLibrary::library()
{
    const Reply reply = delayReply(LookTimeoutMs);
    if (!canAsk(reply))
        return QString();

    const QString key = QStringLiteral("library");
    if (m_cache.contains(key) && m_cache.value(key).age.elapsed() < CacheMs) {
        QJsonObject answer = m_cache.value(key).answer;
        answer.insert("track", m_player->trackUri());
        reply(answer);
        return QString();
    }

    const auto fetchLists = [this, reply, key]() {
        fetchPages(QStringLiteral("/me/playlists"), PageSize, 3,
                   [this, reply, key](int status, const QJsonArray &playlists) {
            if (status != 200) {
                reply(failure(statusMessage(status)));
                return;
            }
            fetchPages(QStringLiteral("/me/albums"), PageSize, 2,
                       [this, reply, key, playlists](int status, const QJsonArray &savedAlbums) {
                QJsonArray own;
                QJsonArray followed;
                for (const QJsonValue &value : playlists) {
                    const QJsonObject playlist = value.toObject();
                    if (playlist.value("uri").toString().isEmpty())
                        continue;
                    const QString owner = playlist.value("owner").toObject().value("id").toString();
                    (owner == m_userId || m_userId.isEmpty() ? own : followed).append(playlistItem(playlist));
                }
                QJsonArray added;
                for (const QVariant &value : m_browser->addedItems()) {
                    const QVariantMap playlist = value.toMap();
                    QJsonObject item = makeItem("playlist", playlist.value("uri").toString(),
                                                playlist.value("name").toString());
                    item.insert("open", false);
                    added.append(item);
                }
                QJsonArray albums;
                for (const QJsonValue &value : savedAlbums)
                    albums.append(albumItem(value.toObject().value("album").toObject()));

                // The same order as the library page on the phone.
                QJsonArray items { makeItem("liked", QLatin1String(Liked), tr("Liked songs"),
                                            tr("Songs you saved on Spotify")) };
                appendSection(&items, tr("Playlists"), own);
                appendSection(&items, tr("Made for you"), added);
                appendSection(&items, tr("Followed lists"), followed);
                appendSection(&items, tr("Albums"), albums);
                const QJsonObject answer = makeAnswer(tr("Library"), QString(), items);
                if (status == 200)
                    remember(key, answer);
                reply(answer);
            });
        });
    };

    if (!m_userId.isEmpty()) {
        fetchLists();
        return QString();
    }
    // Needed to tell the user's own playlists from the ones they follow.
    m_api->get(QStringLiteral("/me"), [this, fetchLists](int status, const QByteArray &data) {
        if (status == 200)
            m_userId = parse(data).value("id").toString();
        fetchLists();
    });
    return QString();
}

QString CarLibrary::open(const QString &uri)
{
    const Reply reply = delayReply(LookTimeoutMs);
    if (canAsk(reply))
        load(uri, reply);
    return QString();
}

void CarLibrary::load(const QString &uri, const Reply &reply)
{
    const QString key = isLikedContext(uri) ? QLatin1String(Liked) : uri;
    if (m_cache.contains(key) && m_cache.value(key).age.elapsed() < CacheMs) {
        QJsonObject answer = m_cache.value(key).answer;
        answer.insert("track", m_player->trackUri());
        reply(answer);
        return;
    }
    const Reply keep = [this, key, reply](const QJsonObject &answer) {
        if (!answer.contains("error"))
            remember(key, answer);
        reply(answer);
    };

    if (key == QLatin1String(Liked))
        loadLiked(keep);
    else if (key == QLatin1String(Queue))
        loadQueue(reply); // Changes with every song, so never kept.
    else if (isKind(uri, "playlist"))
        loadPlaylist(uri, keep);
    else if (isKind(uri, "album"))
        loadAlbum(uri, keep);
    else if (isKind(uri, "artist"))
        loadArtist(uri, keep);
    else
        reply(failure(tr("Wave cannot open this")));
}

void CarLibrary::loadPlaylist(const QString &uri, const Reply &reply)
{
    const QString path = QStringLiteral("/playlists/") + idOf(uri);
    fetchPages(path + QStringLiteral("/items?additional_types=track,episode"), PageSize, MaxSongPages,
               [this, uri, path, reply](int status, const QJsonArray &entries) {
        if (status != 200) {
            reply(failure(statusMessage(status)));
            return;
        }
        const QJsonArray songs = songsFrom(entries, true);
        m_api->get(path + QStringLiteral("?fields=name"),
                   [this, uri, songs, reply](int, const QByteArray &data) {
            const QString name = parse(data).value("name").toString();
            reply(makeAnswer(name.isEmpty() ? tr("Playlist") : name, uri, songs));
        });
    });
}

void CarLibrary::loadAlbum(const QString &uri, const Reply &reply)
{
    const QString path = QStringLiteral("/albums/") + idOf(uri);
    m_api->get(path, [this, uri, path, reply](int status, const QByteArray &data) {
        if (status != 200) {
            reply(failure(statusMessage(status)));
            return;
        }
        const QJsonObject album = parse(data);
        const QString name = album.value("name").toString();
        const QString image = smallImage(album);
        fetchPages(path + QStringLiteral("/tracks"), PageSize, MaxSongPages,
                   [this, uri, name, image, reply](int status, const QJsonArray &tracks) {
            if (status != 200)
                reply(failure(statusMessage(status)));
            else
                reply(makeAnswer(name, uri, songsFrom(tracks, false, image)));
        });
    });
}

void CarLibrary::loadArtist(const QString &uri, const Reply &reply)
{
    const QString path = QStringLiteral("/artists/") + idOf(uri);
    m_api->get(path, [this, uri, path, reply](int status, const QByteArray &data) {
        if (status != 200) {
            reply(failure(statusMessage(status)));
            return;
        }
        const QString name = parse(data).value("name").toString();
        fetchPages(path + QStringLiteral("/albums?include_groups=album,single"), SmallPageSize, MaxArtistPages,
                   [this, uri, name, reply](int albumStatus, const QJsonArray &entries) {
            QJsonArray albums;
            for (const QJsonValue &value : entries)
                albums.append(albumItem(value.toObject()));

            // Spotify no longer lists an artist's top songs, but still finds them.
            QUrlQuery query;
            QString quoted = name;
            quoted.remove(QLatin1Char('"'));
            query.addQueryItem(QStringLiteral("q"), QStringLiteral("artist:\"%1\"")
                               .arg(QString::fromUtf8(QUrl::toPercentEncoding(quoted))));
            query.addQueryItem(QStringLiteral("type"), QStringLiteral("track"));
            query.addQueryItem(QStringLiteral("limit"), QString::number(SmallPageSize));
            m_api->get(QStringLiteral("/search?") + query.toString(QUrl::FullyEncoded),
                       [this, uri, name, albums, albumStatus, reply](int status, const QByteArray &data) {
                QJsonArray songs;
                for (const QJsonValue &value : parse(data).value("tracks").toObject().value("items").toArray()) {
                    // Leaves out others with a similar name.
                    const QJsonObject track = value.toObject();
                    for (const QJsonValue &artist : track.value("artists").toArray()) {
                        if (artist.toObject().value("uri").toString() == uri) {
                            songs.append(trackItem(track));
                            break;
                        }
                    }
                }
                if (albums.isEmpty() && songs.isEmpty() && (albumStatus != 200 || status != 200)) {
                    reply(failure(statusMessage(albumStatus != 200 ? albumStatus : status)));
                    return;
                }
                QJsonArray items;
                appendSection(&items, tr("Songs"), songs);
                appendSection(&items, tr("Albums"), albums);
                reply(makeAnswer(name, uri, items));
            });
        });
    });
}

void CarLibrary::loadLiked(const Reply &reply)
{
    fetchPages(QStringLiteral("/me/tracks"), PageSize, MaxSongPages,
               [this, reply](int status, const QJsonArray &entries) {
        if (status != 200)
            reply(failure(statusMessage(status)));
        else
            reply(makeAnswer(tr("Liked songs"), QLatin1String(Liked), songsFrom(entries, true)));
    });
}

QString CarLibrary::search(const QString &text)
{
    const Reply reply = delayReply(LookTimeoutMs);
    if (!canAsk(reply))
        return QString();
    const QString wanted = text.trimmed();
    if (wanted.isEmpty()) {
        reply(makeAnswer(tr("Search"), QString(), QJsonArray()));
        return QString();
    }

    // Encoded by hand: QUrlQuery leaves "+" alone, which Spotify reads as a space.
    m_api->get(QStringLiteral("/search?q=%1&type=track,artist,album,playlist&limit=%2")
               .arg(QString::fromLatin1(QUrl::toPercentEncoding(wanted))).arg(SmallPageSize),
               [this, reply, wanted](int status, const QByteArray &data) {
        if (status != 200) {
            reply(failure(statusMessage(status)));
            return;
        }
        const QJsonObject results = parse(data);
        const auto found = [&results](const char *kind) {
            return results.value(QLatin1String(kind)).toObject().value("items").toArray();
        };
        QJsonArray artists;
        for (const QJsonValue &value : found("artists")) {
            const QJsonObject artist = value.toObject();
            artists.append(makeItem("artist", artist.value("uri").toString(), artist.value("name").toString(),
                                    tr("Artist"), smallImage(artist)));
        }
        QJsonArray albums;
        for (const QJsonValue &value : found("albums"))
            albums.append(albumItem(value.toObject()));
        QJsonArray playlists;
        for (const QJsonValue &value : found("playlists")) {
            // Spotify leaves holes where it hides a playlist.
            if (!value.toObject().value("uri").toString().isEmpty())
                playlists.append(playlistItem(value.toObject()));
        }
        QJsonArray items;
        appendSection(&items, tr("Songs"), songsFrom(found("tracks"), false));
        appendSection(&items, tr("Artists"), artists);
        appendSection(&items, tr("Albums"), albums);
        appendSection(&items, tr("Playlists"), playlists);
        reply(makeAnswer(wanted, QString(), items));
    });
    return QString();
}

QString CarLibrary::play(const QString &context, const QString &track)
{
    const Reply reply = delayReply(PlayTimeoutMs + 5000);
    if (!canAsk(reply))
        return QString();

    const auto playLoose = [this, track, reply](const QStringList &tracks) {
        QList<QJsonObject> bodies { looseBody(tracks, track) };
        // In case Spotify finds the list too long: the part from the song on.
        if (tracks.size() > PageSize)
            bodies << looseBody(tracks.mid(qMax(0, tracks.indexOf(track)), PageSize), track);
        startPlaying(bodies, tracks, reply);
    };

    if (isLikedContext(context) || (isKind(context, "artist") && !track.isEmpty())) {
        // These have no order Spotify could start in the middle of.
        load(context, [track, reply, playLoose](const QJsonObject &answer) {
            QStringList tracks = trackUris(answer);
            if (!track.isEmpty() && !tracks.contains(track))
                tracks = QStringList { track };
            if (tracks.isEmpty())
                reply(answer.contains("error") ? answer : failure(tr("There is nothing to play here")));
            else
                playLoose(tracks);
        });
    } else if (context.isEmpty() || context == QLatin1String(Queue)) {
        if (track.isEmpty()) {
            reply(failure(tr("There is nothing to play here")));
            return QString();
        }
        const QStringList loose = m_player->looseTracks();
        playLoose(context == QLatin1String(Queue) && loose.contains(track) ? loose : QStringList { track });
    } else {
        QJsonObject body { { "context_uri", context } };
        QList<QJsonObject> bodies;
        if (!track.isEmpty()) {
            body.insert("offset", QJsonObject { { "uri", track } });
            bodies << body << looseBody(QStringList { track }, QString());
        } else {
            bodies << body;
        }
        startPlaying(bodies, QStringList(), reply);
    }
    return QString();
}

void CarLibrary::startPlaying(const QList<QJsonObject> &bodies, const QStringList &looseTracks,
                              const Reply &reply)
{
    if (!m_librespot->available()) {
        reply(failure(tr("This Wave cannot play on the phone")));
        return;
    }
    // The latest choice wins over one that is still starting.
    if (m_playing.reply)
        finishPlay(tr("Another song was chosen"));

    m_playing.waiting = true;
    m_playing.bodies = bodies;
    m_playing.looseTracks = looseTracks;
    m_playing.reply = reply;
    m_playTimeout.start();
    // A resume for the car that is still under way must not take over later.
    m_player->cancelResume();

    if (m_librespot->state() == LibrespotController::Running)
        receiverReady();
    else if (m_librespot->enabled())
        m_librespot->restart();
    else
        m_librespot->setEnabled(true);
}

bool CarLibrary::receiverReady()
{
    if (!m_playing.waiting)
        return false;
    m_playing.waiting = false;
    findReceiver(m_playing.id, 10);
    return true;
}

void CarLibrary::findReceiver(int id, int attempts)
{
    if (id != m_playing.id)
        return;
    m_api->get(QStringLiteral("/me/player/devices"), [this, id, attempts](int status, const QByteArray &data) {
        if (id != m_playing.id)
            return;
        if (status == 200) {
            for (const QJsonValue &value : parse(data).value("devices").toArray()) {
                const QJsonObject device = value.toObject();
                if (device.value("name").toString() == m_librespot->deviceName()
                        && !device.value("is_restricted").toBool()) {
                    sendPlay(id, device.value("id").toString());
                    return;
                }
            }
        }
        // A receiver that has just logged in takes a few seconds to show up.
        if (attempts > 1)
            QTimer::singleShot(ReceiverRetryMs, this, [this, id, attempts]() { findReceiver(id, attempts - 1); });
        else
            finishPlay(status == 200 ? tr("The phone's player did not show up on Spotify") : statusMessage(status));
    });
}

void CarLibrary::sendPlay(int id, const QString &deviceId)
{
    if (id != m_playing.id || m_playing.bodies.isEmpty())
        return;
    const QByteArray body = QJsonDocument(m_playing.bodies.takeFirst()).toJson(QJsonDocument::Compact);
    m_api->send("PUT", QStringLiteral("/me/player/play?device_id=") + deviceId, body,
                [this, id, deviceId](int status, const QByteArray &) {
        if (id != m_playing.id)
            return;
        if (status >= 200 && status < 300) {
            m_player->playbackStarted(m_playing.looseTracks);
            emit started();
            finishPlay(QString());
        } else if (status >= 400 && status < 500 && status != 401 && status != 429
                   && !m_playing.bodies.isEmpty()) {
            sendPlay(id, deviceId);
        } else {
            finishPlay(status == 0 ? tr("Could not reach Spotify") : tr("Spotify would not play this"));
        }
    });
}

void CarLibrary::finishPlay(const QString &error)
{
    const Reply reply = m_playing.reply;
    m_playTimeout.stop();
    m_playing.waiting = false;
    m_playing.reply = Reply();
    m_playing.bodies.clear();
    ++m_playing.id; // Answers still on their way are for nobody.
    if (reply)
        reply(error.isEmpty() ? QJsonObject() : failure(error));
}
