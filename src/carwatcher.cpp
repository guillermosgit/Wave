// SPDX-License-Identifier: GPL-3.0-or-later

#include "carwatcher.h"
#include "appservice.h"
#include "carresume.h"

#include <QDBusConnection>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDebug>
#include <QTimer>

namespace {

const char *const BluezService = "org.bluez";
const char *const DeviceInterface = "org.bluez.Device1";
const char *const PropertiesInterface = "org.freedesktop.DBus.Properties";

// The car opens its music channel a moment after it connects. Music started
// before that would come out of the phone's own speaker.
const int AudioSettleMs = 4000;
const int ReconnectMs = 60000;

} // namespace

CarWatcher::CarWatcher(QObject *parent)
    : QObject(parent)
{
    const bool listening = QDBusConnection::systemBus().connect(
                QLatin1String(BluezService), QString(), QLatin1String(PropertiesInterface),
                QStringLiteral("PropertiesChanged"), this,
                SLOT(onPropertiesChanged(QString,QVariantMap,QStringList,QDBusMessage)));
    qInfo() << "Watching for the car's Bluetooth:" << listening;
}

void CarWatcher::onPropertiesChanged(const QString &interface, const QVariantMap &changed,
                                     const QStringList &, const QDBusMessage &message)
{
    if (interface == QLatin1String(DeviceInterface)
            && changed.value(QStringLiteral("Connected")).toBool()) {
        deviceConnected(message.path());
    }
}

void CarWatcher::deviceConnected(const QString &path)
{
    // Read afresh every time: the settings belong to Wave, another process.
    if (!CarResume::storedEnabled())
        return;

    QDBusMessage call = QDBusMessage::createMethodCall(QLatin1String(BluezService), path,
                                                       QLatin1String(PropertiesInterface),
                                                       QStringLiteral("GetAll"));
    call << QLatin1String(DeviceInterface);
    QDBusPendingCallWatcher *reply = new QDBusPendingCallWatcher(
                QDBusConnection::systemBus().asyncCall(call, 5000), this);
    connect(reply, &QDBusPendingCallWatcher::finished, this, [this, reply, path]() {
        reply->deleteLater();
        const QDBusPendingReply<QVariantMap> properties = *reply;
        if (properties.isError()) {
            qWarning() << "Could not ask Bluetooth what connected:" << properties.error().message();
            return;
        }
        // The alias is the name shown in Settings, which the user may have changed.
        const QVariantMap device = properties.value();
        if (!CarResume::isCar(device.value(QStringLiteral("Alias")).toString())
                && !CarResume::isCar(device.value(QStringLiteral("Name")).toString())) {
            return;
        }
        if (m_started.contains(path) && m_started.value(path).elapsed() < ReconnectMs)
            return;
        m_started[path].start();
        qInfo() << "The car connected, resuming the music";
        QTimer::singleShot(AudioSettleMs, this, &AppService::askToResume);
    });
}
