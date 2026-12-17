#include "hud.h"

#include <QGuiApplication>
#include <QJsonDocument>
#include <QProcess>

#include "backend.h"

namespace {

// Lines the HUD's box shows: the latest few, each on one line.
constexpr int Shown = 5;

QString clipped(const QString &text, int length) {
    const QString line = text.simplified();
    return line.size() > length ? line.left(length - 1) + QChar(0x2026) : line;
}

} // namespace

Hud::Hud(Backend *backend, const QStringList &shell, QObject *parent)
    : QObject(parent), m_backend(backend),
      m_shell(shell.isEmpty() ? QStringList{"omarchy-shell", "-q", "voice"} : shell) {
    connect(backend, &Backend::stateChanged, this, &Hud::update);
    connect(backend, &Backend::requestStarted, this, [this](const QString &request) {
        m_request = request;
        m_recent.clear();
        m_steps = 0;
        update();
    });
    connect(backend->conversation(), &Conversation::countChanged, this, [this] {
        const auto &entries = m_backend->conversation()->entries();
        if (entries.isEmpty())
            return;
        const auto &last = entries.constLast();
        if (last.kind == Conversation::Reply) {
            m_reply = last.text;
        } else if (last.kind == Conversation::Step || last.kind == Conversation::Narration) {
            if (last.kind == Conversation::Step)
                ++m_steps;
            // A subagent's steps sit under the call that started it.
            const QString prefix = last.kind != Conversation::Step   ? QString()
                                   : last.text.startsWith(QChar(0x21b3)) ? QStringLiteral("    ")
                                                                         : QStringLiteral("›  ");
            m_recent << prefix + clipped(last.text, 110);
            while (m_recent.size() > Shown)
                m_recent.removeFirst();
            update();
        }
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
    case Backend::Working: {
        // The request, how far along, and the latest steps, in the HUD's box.
        QStringList lines{clipped(m_request, 110)};
        if (m_steps > 0)
            lines << tr("%n steps", "", m_steps);
        lines << m_recent;
        return {
            {"active", true},
            {"phase", "thinking"},
            {"user_text", m_request},
            {"assistant_text", lines.join('\n')},
            {"text_reply", true},
            {"bg_tasks", m_backend->queued()},
            {"right_to_left", QGuiApplication::layoutDirection() == Qt::RightToLeft},
        };
    }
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
