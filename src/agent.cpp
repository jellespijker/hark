#include "agent.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTimer>

#include <utility>

ClaudeAgent::ClaudeAgent(QSettings *settings, QObject *parent) : Agent(parent), m_settings(settings) {}

ClaudeAgent::~ClaudeAgent() {
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->waitForFinished(2000);
    }
}

QString ClaudeAgent::instructions() {
    return QStringLiteral(
        "You are Hark, the voice of this Omarchy desktop. The person talking to you finds a mouse and "
        "keyboard hard to use, so they say what they want and you do it for them on their own screen. "
        "Their words come from speech recognition and may be misheard: go by what they mean, and when "
        "two readings would do different things, ask.\n\n"
        "Work on the windows they can see. Use the omarchy-computer skill, passing --foreground to every "
        "`omarchy agent computer` command that takes it, so what you do happens in front of them, in their "
        "own apps. To find something out on the web for them, without showing it, the omarchy-browser "
        "skill works out of sight. For a setting of the desktop itself, use the omarchy skill.\n\n"
        "Before anything that cannot be taken back (deleting, sending a message or an email, buying, "
        "submitting a form, closing work that isn't saved), say what you are about to do and ask first.\n\n"
        "Your final reply is read aloud. Make it one or two short spoken sentences, in the language they "
        "spoke: plain words, no markdown, lists, code, file paths or links. Say what you did, or what "
        "stopped you. When you need them to choose or confirm, end with one clear question; they will "
        "answer by voice.");
}

QStringList ClaudeAgent::arguments(const QString &session) {
    QStringList args{"-p",
                     "--output-format", "stream-json",
                     "--verbose",
                     // Auto mode's check stands between a misheard request and
                     // a harmful command, where no one can answer a prompt.
                     "--permission-mode", "auto",
                     "--append-system-prompt", instructions(),
                     "--allowedTools",
                     "Bash(omarchy agent computer:*)",
                     "Bash(omarchy agent browser:*)",
                     "Skill"};
    if (!session.isEmpty())
        args << "--resume" << session;
    return args;
}

QString ClaudeAgent::describe(const QJsonObject &toolUse) {
    const QString name = toolUse.value("name").toString();
    const QJsonObject input = toolUse.value("input").toObject();
    auto clip = [](QString text, int length) {
        text = text.simplified();
        return text.size() > length ? text.left(length - 1) + QChar(0x2026) : text;
    };
    if (name == "Bash") {
        // Claude Code says what each command is for; that reads better than
        // the command.
        const QString description = input.value("description").toString().trimmed();
        if (!description.isEmpty())
            return clip(description, 120);
        return clip(input.value("command").toString().section('\n', 0, 0), 120);
    }
    if (name == "Skill")
        return name + ": " + input.value("skill").toString();
    if (name == "Read" || name == "Write" || name == "Edit")
        return name + ": " + input.value("file_path").toString().section('/', -1);

    // An MCP tool, mcp__<server>__<tool>: "Solidcraft: batch".
    QString label = name;
    if (name.startsWith("mcp__")) {
        const QStringList parts = name.mid(5).split("__");
        QString server = parts.value(0).section('_', -1);
        if (!server.isEmpty())
            server[0] = server[0].toUpper();
        label = server + ": " + parts.mid(1).join("__");
    }
    // A batch of commands is summed up by them: "parameters.add ×4, solid.box".
    for (const char *list : {"commands", "steps"}) {
        const QJsonArray items = input.value(list).toArray();
        if (items.isEmpty())
            continue;
        QStringList order;
        QHash<QString, int> counts;
        for (const QJsonValue &item : items) {
            const QJsonObject object = item.toObject();
            const QString command = object.value("command").toString(object.value("id").toString(object.value("tool").toString()));
            if (command.isEmpty())
                continue;
            if (!counts.contains(command))
                order << command;
            ++counts[command];
        }
        QStringList summary;
        for (const QString &command : order)
            summary << (counts[command] > 1 ? command + QStringLiteral(" ×") + QString::number(counts[command]) : command);
        if (!summary.isEmpty())
            return clip(label + " " + summary.join(", "), 120);
    }
    for (const char *key : {"description", "query", "skill", "id", "name", "url", "pattern", "file_path"}) {
        const QString value = input.value(key).toString();
        if (!value.isEmpty())
            return clip(label + " " + value, 120);
    }
    return label;
}

void ClaudeAgent::send(const QString &request) {
    // The default agent is asked each time, so a change in Omarchy's menu
    // takes effect on the next request.
    auto *which = new QProcess(this);
    m_process = which;
    connect(which, &QProcess::errorOccurred, this, [this, which](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        which->deleteLater();
        emit failed(Missing, QStringLiteral("omarchy-default-agent"));
    });
    connect(which, &QProcess::finished, this, [this, which, request](int exitCode) {
        which->deleteLater();
        const QString agent = QString::fromUtf8(which->readAllStandardOutput()).trimmed();
        if (exitCode == 0 && agent != "claude") {
            emit failed(Unsupported, agent);
            return;
        }
        start(request);
    });
    which->start("omarchy-default-agent", {});
}

void ClaudeAgent::start(const QString &request) {
    m_buffer.clear();
    m_errors.clear();
    m_result.clear();
    m_pendingText.clear();
    m_resultSeen = m_resultError = false;

    // Omarchy's dispatcher runs Claude Code as the subscription account picked
    // in the agents panel; without it, the claude on PATH.
    QString program = QStandardPaths::findExecutable("omarchy-agent-account-exec");
    QStringList args = arguments(m_settings->value("session").toString());
    if (!program.isEmpty()) {
        args.prepend("claude");
    } else {
        program = QStandardPaths::findExecutable("claude");
        if (program.isEmpty()) {
            emit failed(Missing, QStringLiteral("claude"));
            return;
        }
    }

    auto *process = new QProcess(this);
    m_process = process;
    // Agents work in ~/Work when it exists, as Omarchy's launcher starts them.
    const QString work = QDir::home().filePath("Work");
    process->setWorkingDirectory(QDir(work).exists() ? work : QDir::homePath());
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] {
        m_buffer += process->readAllStandardOutput();
        qsizetype end;
        while ((end = m_buffer.indexOf('\n')) >= 0) {
            line(m_buffer.left(end));
            m_buffer.remove(0, end + 1);
        }
    });
    connect(process, &QProcess::readyReadStandardError, this,
            [this, process] { m_errors = (m_errors + process->readAllStandardError()).right(4000); });
    connect(process, &QProcess::errorOccurred, this, [this, process, program](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        process->deleteLater();
        emit failed(Missing, program);
    });
    connect(process, &QProcess::finished, this, [this, process, request](int exitCode) {
        process->deleteLater();
        if (!m_buffer.isEmpty())
            line(m_buffer);
        const QString errors = QString::fromUtf8(m_errors).trimmed();
        // A session Claude Code no longer has (cleaned up, or from another
        // account) starts over rather than failing every request after it.
        if (!m_resultSeen && errors.contains("No conversation found") && !m_settings->value("session").isNull()) {
            reset();
            start(request);
        } else if (m_resultSeen && !m_resultError) {
            emit replied(m_result);
        } else {
            emit failed(Failed, m_resultError ? m_result : errors.isEmpty() ? QString::number(exitCode) : errors);
        }
    });
    process->start(program, args);
    process->write(request.toUtf8());
    process->closeWriteChannel();
}

void ClaudeAgent::line(const QByteArray &json) {
    const QJsonObject event = QJsonDocument::fromJson(json).object();
    const QString type = event.value("type").toString();
    // The session is known from the first event, so a request stopped part
    // way still continues the same conversation.
    if (event.contains("session_id") && (type == "system" || type == "result"))
        m_settings->setValue("session", event.value("session_id").toString());

    if (type == "assistant") {
        for (const QJsonValue &block : event.value("message").toObject().value("content").toArray()) {
            const QJsonObject item = block.toObject();
            if (item.value("type") == "text") {
                m_pendingText = item.value("text").toString().simplified();
            } else if (item.value("type") == "tool_use") {
                if (!m_pendingText.isEmpty())
                    emit narration(std::exchange(m_pendingText, QString()));
                emit step(describe(item));
            }
        }
    } else if (type == "result") {
        m_resultSeen = true;
        m_resultError = event.value("is_error").toBool() || event.value("subtype").toString() != "success";
        m_result = event.value("result").toString().trimmed();
        if (m_resultError && m_result.isEmpty())
            m_result = event.value("subtype").toString();
    }
}

void ClaudeAgent::cancel() {
    if (!m_process)
        return;
    QProcess *process = m_process;
    process->disconnect(this);
    process->terminate();
    // Claude Code saves its session on SIGTERM; one that hangs is killed.
    QTimer::singleShot(3000, process, [process] { process->kill(); });
    connect(process, &QProcess::finished, process, &QObject::deleteLater);
    m_process = nullptr;
}

void ClaudeAgent::reset() {
    m_settings->remove("session");
}
