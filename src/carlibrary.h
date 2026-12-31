// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef CARLIBRARY_H
#define CARLIBRARY_H

#include <QDBusContext>
#include <QDBusMessage>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QStringList>
#include <QTimer>

#include <functional>

class LibrespotController;
class SpotifyApi;
class SpotifyAuth;
class SpotifyBrowser;
class SpotifyPlayer;

// Lets a car screen, drawn by another app, browse and search Spotify and pick
// what to play, over D-Bus. Every method answers with one JSON object:
//
//   { "title", "context", "track": URI playing now,
//     "items": [ { "kind": "header|liked|playlist|album|artist|track", "uri",
//                  "name", "subtitle", "image",
//                  "open": false when it can only be played as a whole } ] }
//
// or { "error": "a sentence to show" }. "context" goes back into Play() along
// with the URI of the song that was picked. It keeps its own lists, so what the
// car looks at never changes the pages on the phone.
class CarLibrary : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "harbour_wave.Library")

public:
    explicit CarLibrary(QObject *parent = nullptr);

    // Has to be called before Wave claims its bus name: when D-Bus starts Wave
    // for a call, that call is delivered the moment the name is there.
    bool registerObject();
    // The rest of Wave, before the event loop starts and calls are handled.
    void setUp(SpotifyApi *api, SpotifyAuth *auth, SpotifyPlayer *player, SpotifyBrowser *browser,
               LibrespotController *librespot);
    // Called when the receiver is ready. Returns true if a song picked in the
    // car was waiting for it, so that nothing else is started instead.
    bool receiverReady();
    // True while a picked song still has to start, so Wave must not quit yet.
    bool pending() const { return m_playing.waiting; }

public slots:
    // The playlist or album that is playing.
    Q_SCRIPTABLE QString current();
    // The user's playlists, albums and liked songs.
    Q_SCRIPTABLE QString library();
    // The songs of a playlist, an album or "liked", or an artist's songs and albums.
    Q_SCRIPTABLE QString open(const QString &uri);
    Q_SCRIPTABLE QString search(const QString &text);
    // Plays on this phone. Without a context just the song, without a track
    // the whole list from its start.
    Q_SCRIPTABLE QString play(const QString &context, const QString &track);

signals:
    // Something was asked, so somebody is looking.
    void used();
    // A picked song started playing here.
    void started();

private:
    typedef std::function<void(const QJsonObject &answer)> Reply;
    typedef std::function<void(int status, const QJsonArray &items)> PagesCallback;

    struct Cached {
        QJsonObject answer;
        QElapsedTimer age;
    };
    struct Play {
        bool waiting = false;
        int id = 0;
        QString context;
        QString track;
        Reply reply;
    };

    // Takes over answering the current D-Bus call. The reply can be called more
    // than once; only the first counts. Answers by itself after a while.
    Reply delayReply(int timeoutMs);
    bool canAsk(const Reply &reply) const;
    void load(const QString &uri, const Reply &reply);
    void loadPlaylist(const QString &uri, const Reply &reply);
    void loadAlbum(const QString &uri, const Reply &reply);
    void loadArtist(const QString &uri, const Reply &reply);
    void loadLiked(const Reply &reply);
    void loadQueue(const Reply &reply);
    void fetchPages(const QString &path, int pageSize, int maxPages, const PagesCallback &done,
                    const QJsonArray &sofar = QJsonArray());
    QJsonObject makeAnswer(const QString &title, const QString &context, const QJsonArray &items) const;
    void remember(const QString &uri, const QJsonObject &answer);

    // Fills in m_userId, which stays empty if Spotify does not say.
    void findUser(const std::function<void()> &done);
    void startPlaying(const QString &context, const QString &track, const Reply &reply);
    void findReceiver(int id, int attempts);
    void sendPlay(int id, const QString &deviceId);
    // Plays the picked song without the list it was picked from.
    void sendSong(int id, const QString &deviceId);
    void sendBody(int id, const QString &deviceId, const QJsonObject &body,
                  const std::function<void()> &refused);
    void finishPlay(const QString &error);

    SpotifyApi *m_api;
    SpotifyAuth *m_auth;
    SpotifyPlayer *m_player;
    SpotifyBrowser *m_browser;
    LibrespotController *m_librespot;
    QString m_userId;
    QHash<QString, Cached> m_cache;
    Play m_playing;
    QTimer m_playTimeout;
};

#endif // CARLIBRARY_H
