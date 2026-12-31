// SPDX-License-Identifier: GPL-3.0-or-later

#include "appservice.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDebug>

namespace {

// Sailjail only lets Wave own a bus name built from OrganizationName and
// ApplicationName in harbour-wave.desktop -- both "harbour-wave" now.
// (D-Bus object/interface names can't contain "-", hence the underscore.)
const char *const ServiceName = "harbour-wave.harbour-wave";
const char *const ObjectPath = "/harbour_wave";
const char *const InterfaceName = "harbour_wave.Wave";

} // namespace

AppService::AppService(QObject *parent)
    : QObject(parent)
{
}

bool AppService::registerInstance()
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    // Without a session bus (e.g. started over SSH) there is nothing to coordinate with.
    if (!bus.isConnected())
        return true;
    // The object goes first: a call that made D-Bus start Wave is delivered the
    // moment the name is there.
    bus.registerObject(QLatin1String(ObjectPath), this, QDBusConnection::ExportScriptableSlots);
    return bus.registerService(QLatin1String(ServiceName));
}

bool AppService::activateRunningInstance()
{
    const QDBusMessage call = QDBusMessage::createMethodCall(QLatin1String(ServiceName),
                                                             QLatin1String(ObjectPath),
                                                             QLatin1String(InterfaceName),
                                                             QStringLiteral("activate"));
    const QDBusMessage reply = QDBusConnection::sessionBus().call(call, QDBus::Block, 3000);
    if (reply.type() != QDBusMessage::ReplyMessage) {
        qWarning() << "Could not activate the running Wave instance:" << reply.errorMessage();
        return false;
    }
    qDebug() << "Handed the launch over to the running Wave instance";
    return true;
}

void AppService::askToResume()
{
    const QDBusMessage call = QDBusMessage::createMethodCall(QLatin1String(ServiceName),
                                                             QLatin1String(ObjectPath),
                                                             QLatin1String(InterfaceName),
                                                             QStringLiteral("resume"));
    // Long enough for D-Bus to start Wave first.
    QDBusPendingCallWatcher *watcher = new QDBusPendingCallWatcher(
                QDBusConnection::sessionBus().asyncCall(call, 60000));
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, watcher, [watcher]() {
        if (watcher->isError())
            qWarning() << "Could not ask Wave to resume:" << watcher->error().message();
        watcher->deleteLater();
    });
}

void AppService::activate()
{
    qDebug() << "Activation requested by a new launch";
    emit activateRequested();
}

void AppService::resume()
{
    qDebug() << "Asked to carry on with the last music";
    emit resumeRequested();
}
