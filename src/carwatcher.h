// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef CARWATCHER_H
#define CARWATCHER_H

#include <QDBusMessage>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>

// Runs as a small service of its own ("harbour-wave --watch-car"), because Wave
// is usually closed when the user gets into the car. When the car's Bluetooth
// connects, it asks Wave to carry on with the music. D-Bus starts Wave for
// that, inside its sandbox, if it is not running (ExecDBus in the desktop file).
class CarWatcher : public QObject
{
    Q_OBJECT

public:
    explicit CarWatcher(QObject *parent = nullptr);

private slots:
    void onPropertiesChanged(const QString &interface, const QVariantMap &changed,
                             const QStringList &invalidated, const QDBusMessage &message);

private:
    void deviceConnected(const QString &path);

    // When each device last started the music, so that a connection that drops
    // and comes straight back does not start it twice.
    QHash<QString, QElapsedTimer> m_started;
};

#endif // CARWATCHER_H
