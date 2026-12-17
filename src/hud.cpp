#include "hud.h"

#include <QGuiApplication>
#include <QJsonDocument>
#include <QProcess>

#include "backend.h"

Hud::Hud(Backend *backend, const QStringList &shell, QObject *parent)
    : QObject(parent), m_backend(backend),
      m_shell(shell.isEmpty() ? QStringList{"omarchy-shell", "-q", "voice"} : shell) {
    connect(backend, &Backend::stateChanged, this, &Hud::update);
    connect(backend->conversation(), &Conversation::countChanged, this, [this] {
        const auto &entries = m_backend->conversation()->entries();
        if (!entries.isEmpty() && entries.constLast().kind == Conversation::Reply)
            m_reply = entries.constLast().text;
    });
}

QJsonObject Hud::payload() const {
    QString phase;
    QString user, assistant;
    switch (m_backend->state()) {
    case Backend::Hearing:
        phase = "listening";
        break;
    case Backend::Transcribing:
        phase = "thinking";
        break;
    case Backend::Speaking:
        phase = "speaking";
        user = m_backend->lastHeard();
        assistant = m_reply;
        break;
    default:
        return {};
    }
    return {
        {"active", true},
        {"phase", phase},
        {"user_text", user},
        {"assistant_text", assistant},
        {"right_to_left", QGuiApplication::layoutDirection() == Qt::RightToLeft},
    };
}

void Hud::update() {
    const QJsonObject next = payload();
    const QByteArray encoded = next.isEmpty() ? QByteArray() : QJsonDocument(next).toJson(QJsonDocument::Compact);
    if (encoded == m_sent && !m_process)
        return;
    m_pending = encoded;
    // One call at a time; a state that changes meanwhile is sent after, and
    // only the latest, so the HUD never shows an old phase last.
    if (!m_process)
        send();
}

void Hud::send() {
    const QByteArray payload = m_pending;
    m_sent = payload;
    m_process = new QProcess(this);
    connect(m_process, &QProcess::finished, this, [this] {
        m_process->deleteLater();
        m_process = nullptr;
        if (m_pending != m_sent)
            send();
    });
    // Without a shell, there is no HUD to show; hark works the same.
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        m_process->deleteLater();
        m_process = nullptr;
    });
    QStringList args = m_shell.mid(1);
    if (payload.isEmpty())
        args << "close";
    else
        args << "update" << QString::fromUtf8(payload);
    m_process->start(m_shell.constFirst(), args);
}
