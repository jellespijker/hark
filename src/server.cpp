#include "server.h"

#include "agent.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QMetaEnum>
#include <QStandardPaths>

#include "backend.h"

namespace {

// An enum value's name as the widget reads it: "Waiting" as "waiting".
template <typename E>
QString key(E value) {
    QString name = QString::fromLatin1(QMetaEnum::fromType<E>().valueToKey(int(value)));
    if (!name.isEmpty())
        name[0] = name[0].toLower();
    return name;
}

// The conversation the widget shows: the latest entries are enough.
constexpr int Shown = 20;

} // namespace

Server::Server(Backend *backend, QObject *parent) : QObject(parent), m_backend(backend) {
    // Several changes in one go (a reply that also starts speech) reach the
    // widget as one line.
    m_coalesce.setSingleShot(true);
    m_coalesce.setInterval(0);
    connect(&m_coalesce, &QTimer::timeout, this, &Server::publish);
    auto changed = [this] { m_coalesce.start(); };
    connect(backend, &Backend::stateChanged, this, changed);
    connect(backend, &Backend::problemChanged, this, changed);
    connect(backend, &Backend::speakChanged, this, changed);
    connect(backend, &Backend::wakeWordChanged, this, changed);
    connect(backend->conversation(), &Conversation::countChanged, this, changed);

    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket *client = m_server.nextPendingConnection()) {
            connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
            connect(client, &QLocalSocket::readyRead, this, [this, client] {
                while (client->canReadLine()) {
                    const QString line = QString::fromUtf8(client->readLine()).trimmed();
                    if (line == "subscribe") {
                        m_subscribers << client;
                        client->write(QJsonDocument(state()).toJson(QJsonDocument::Compact) + '\n');
                    } else {
                        client->write(command(line).toUtf8() + '\n');
                    }
                }
            });
        }
    });
}

Server::~Server() {
    const QString path = m_server.fullServerName();
    m_server.close();
    if (!path.isEmpty())
        QFile::remove(path);
}

QString Server::defaultPath() {
    QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty())
        runtime = QDir::tempPath();
    return QDir(runtime).filePath("hark/hark.sock");
}

bool Server::listen(const QString &path, QString *error) {
    QLocalSocket probe;
    probe.connectToServer(path);
    if (probe.waitForConnected(500)) {
        *error = QStringLiteral("Hark is already running.");
        return false;
    }
    // The folder holds a socket that can drive the desktop: this user's only.
    const QString folder = QFileInfo(path).absolutePath();
    QDir().mkpath(folder);
    QFile::setPermissions(folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    QLocalServer::removeServer(path);
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_server.listen(path)) {
        *error = m_server.errorString();
        return false;
    }
    return true;
}

QJsonObject Server::state() const {
    QJsonArray entries;
    const auto &all = m_backend->conversation()->entries();
    for (qsizetype i = std::max<qsizetype>(0, all.size() - Shown); i < all.size(); ++i) {
        const auto &entry = all.at(i);
        QJsonObject item{{"kind", key(entry.kind)}, {"text", entry.text}};
        if (entry.note >= 0)
            item["note"] = key(Conversation::NoteCode(entry.note));
        entries.append(item);
    }
    return {
        {"state", key(m_backend->state())},
        {"problem", m_backend->problem() == Backend::None ? QString() : key(m_backend->problem())},
        {"problemDetail", m_backend->problemDetail()},
        {"wakePhrase", m_backend->wakePhrase()},
        {"muted", m_backend->muted()},
        {"speak", m_backend->speak()},
        {"model", m_backend->model()},
        {"working", m_backend->working()},
        {"queued", m_backend->queued()},
        {"entries", entries},
    };
}

QString Server::command(const QString &line) {
    if (line == "talk")
        m_backend->talk();
    else if (line == "stop")
        m_backend->stop();
    else if (line == "mute")
        m_backend->toggleMute();
    else if (line == "speak")
        m_backend->toggleSpeak();
    else if (line == "new")
        m_backend->newConversation();
    else if (line == "wake-word")
        m_backend->nextWakeWord();
    else if (line == "download")
        m_backend->downloadModels();
    else if (line == "retry")
        m_backend->start();
    else if (line == "lock")
        m_backend->setLocked(true);
    else if (line == "unlock")
        m_backend->setLocked(false);
    else if (line.startsWith("model ")) {
        if (!m_backend->setModel(line.mid(6)))
            return "error: unknown model: " + line.mid(6).left(40) + " (" + Agent::models().join(", ") + ")";
    } else if (line == "state")
        return QString::fromUtf8(QJsonDocument(state()).toJson(QJsonDocument::Compact));
    else if (line == "quit")
        emit quitRequested();
    else
        return "error: unknown command: " + line.left(40);
    return QStringLiteral("ok");
}

void Server::publish() {
    const QByteArray line = QJsonDocument(state()).toJson(QJsonDocument::Compact) + '\n';
    m_subscribers.removeIf([](const QPointer<QLocalSocket> &s) { return !s; });
    for (const auto &subscriber : std::as_const(m_subscribers))
        subscriber->write(line);
}
