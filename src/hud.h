#pragma once

#include <QJsonObject>
#include <QObject>
#include <QStringList>

class Backend;
class QProcess;

// Shows hark in Omarchy's Voice HUD, the overlay Omarchy's own voice mode
// uses: listening while it hears, thinking while it writes the request down
// and while the agent works, with the request, how many steps the agent has
// taken, and its latest steps in the HUD's box at the bottom of the screen;
// and speaking with the reply.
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
    QString m_request;
    QStringList m_recent; // the latest steps and narration, as shown
    int m_steps = 0;
    QByteArray m_sent;
    QByteArray m_pending;
    QProcess *m_process = nullptr;
};
