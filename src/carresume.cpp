// SPDX-License-Identifier: GPL-3.0-or-later

#include "carresume.h"
#include "librespotcontroller.h"
#include "settings.h"
#include "spotifyplayer.h"

#include <QDebug>
#include <QSettings>

namespace {

// In a garage the phone may have no network yet, and then the receiver stops.
const int RestartMs = 10000;
const int MaxRestarts = 12;
const int GiveUpMs = 3 * 60 * 1000;

const char *const EnabledKey = "car/resume";
const char *const NameKey = "car/bluetoothName";

QVariant stored(const char *key)
{
    return QSettings(settingsFile(), QSettings::IniFormat).value(QLatin1String(key));
}

void store(const char *key, const QVariant &value)
{
    QSettings(settingsFile(), QSettings::IniFormat).setValue(QLatin1String(key), value);
}

} // namespace

CarResume::CarResume(LibrespotController *librespot, SpotifyPlayer *player, QObject *parent)
    : QObject(parent)
    , m_librespot(librespot)
    , m_player(player)
    , m_enabled(storedEnabled())
    , m_carName(stored(NameKey).toString())
    , m_pending(false)
    , m_restartsLeft(0)
{
    m_giveUp.setSingleShot(true);
    m_giveUp.setInterval(GiveUpMs);
    connect(&m_giveUp, &QTimer::timeout, this, [this]() { setPending(false); });
    connect(m_librespot, &LibrespotController::stateChanged, this, &CarResume::onReceiverStateChanged);
}

void CarResume::setEnabled(bool enabled)
{
    if (enabled == m_enabled)
        return;
    m_enabled = enabled;
    store(EnabledKey, enabled);
    emit enabledChanged();
}

void CarResume::setCarName(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed == m_carName)
        return;
    m_carName = trimmed;
    store(NameKey, trimmed);
    emit carNameChanged();
}

bool CarResume::storedEnabled()
{
    return stored(EnabledKey).toBool();
}

bool CarResume::isCar(const QString &bluetoothName)
{
    const QString name = stored(NameKey).toString();
    return !name.isEmpty() && bluetoothName.contains(name, Qt::CaseInsensitive);
}

void CarResume::start()
{
    if (!m_librespot->available())
        return;

    if (m_librespot->state() == LibrespotController::Running) {
        m_player->resumeLast(m_librespot->deviceName());
        return;
    }
    m_restartsLeft = MaxRestarts;
    setPending(true);
    if (m_librespot->enabled())
        m_librespot->restart();
    else
        m_librespot->setEnabled(true);
}

bool CarResume::receiverReady()
{
    if (!m_pending)
        return false;
    setPending(false);
    m_player->resumeLast(m_librespot->deviceName());
    return true;
}

void CarResume::onReceiverStateChanged()
{
    if (!m_pending)
        return;
    if (m_librespot->state() == LibrespotController::Running) {
        // The receiver may announce itself right after this (see main.cpp).
        // When it does not, because this phone is not the default, go on here.
        QTimer::singleShot(0, this, [this]() { receiverReady(); });
    } else if (m_librespot->state() == LibrespotController::Stopped) {
        if (m_restartsLeft-- <= 0) {
            setPending(false);
            return;
        }
        QTimer::singleShot(RestartMs, this, [this]() {
            if (m_pending)
                m_librespot->restart();
        });
    }
}

void CarResume::setPending(bool pending)
{
    if (pending)
        m_giveUp.start();
    else
        m_giveUp.stop();
    if (pending == m_pending)
        return;
    m_pending = pending;
    emit pendingChanged();
}
