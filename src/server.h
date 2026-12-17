#pragma once

#include <QJsonObject>
#include <QList>
#include <QLocalServer>
#include <QPointer>
#include <QTimer>

class Backend;
class QLocalSocket;

// hark's control socket, in $XDG_RUNTIME_DIR/hark/: the bar widget and the
// command line send it one command per line ("talk", "stop"), and a client
// that sends "subscribe" gets the state as a line of JSON now and on every
// change. Only this user can open it.
class Server : public QObject {
    Q_OBJECT

public:
    explicit Server(Backend *backend, QObject *parent = nullptr);
    ~Server() override;

    static QString defaultPath();
    // Fails, saying why, when another hark already answers on the path.
    bool listen(const QString &path, QString *error);

    // What the widget shows, as JSON.
    QJsonObject state() const;
    // Runs one command and returns the reply line.
    QString command(const QString &line);

signals:
    void quitRequested();

private:
    void publish();

    Backend *m_backend;
    QLocalServer m_server;
    QList<QPointer<QLocalSocket>> m_subscribers;
    QTimer m_coalesce;
};
