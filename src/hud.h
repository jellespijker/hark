#pragma once

#include <QJsonObject>
#include <QObject>
#include <QStringList>

class Backend;
class QProcess;

// Shows hark in Omarchy's Voice HUD, the overlay Omarchy's own voice mode
// uses: listening while it hears, thinking while it writes the request down,
// speaking with the reply. It steps aside while the agent works, so the
// overlay is never over a window the agent looks at or clicks.
class Hud : public QObject {
    Q_OBJECT

public:
    // Tests pass a stand-in for omarchy-shell.
    explicit Hud(Backend *backend, const QStringList &shell = {}, QObject *parent = nullptr);

    // The HUD payload for hark's state, or an empty object to close it.
    QJsonObject payload() const;

private:
    void update();
    void send();

    Backend *m_backend;
    QStringList m_shell;
    QString m_reply;
    QByteArray m_sent;
    QByteArray m_pending;
    QProcess *m_process = nullptr;
};
