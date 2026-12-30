// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef CARRESUME_H
#define CARRESUME_H

#include <QObject>
#include <QString>
#include <QTimer>

class LibrespotController;
class SpotifyPlayer;

// Carries on with the last music on this phone when the car connects, and holds
// the settings for it. CarWatcher, in its own process, notices the car.
class CarResume : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(QString carName READ carName WRITE setCarName NOTIFY carNameChanged)

public:
    CarResume(LibrespotController *librespot, SpotifyPlayer *player, QObject *parent = nullptr);

    bool enabled() const { return m_enabled; }
    void setEnabled(bool enabled);
    QString carName() const { return m_carName; }
    void setCarName(const QString &name);

    // True while the music still has to start, so Wave must not quit yet.
    bool pending() const { return m_pending; }

    // Starts the receiver on this phone if needed, then the music.
    void start();
    // Called when the receiver is ready. Returns true if the car was waiting
    // for it, in which case the caller should leave playback alone.
    bool receiverReady();

    // For CarWatcher, straight from the settings file.
    static bool storedEnabled();
    // Whether a Bluetooth device's name contains the name the user gave.
    static bool isCar(const QString &bluetoothName);

signals:
    void enabledChanged();
    void carNameChanged();
    void pendingChanged();

private:
    void setPending(bool pending);
    void onReceiverStateChanged();

    LibrespotController *m_librespot;
    SpotifyPlayer *m_player;
    bool m_enabled;
    QString m_carName;
    bool m_pending;
    int m_restartsLeft;
    QTimer m_giveUp;
};

#endif // CARRESUME_H
