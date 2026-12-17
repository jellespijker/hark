#pragma once

#include <QObject>
#include <QPointer>
#include <QProcess>

// Reads a reply aloud. Abstract, so tests can stand in for it.
class Speaker : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;
    virtual void say(const QString &text, const QString &language) = 0;
    virtual void stop() = 0;

signals:
    void finished();
    void failed(const QString &detail);
};

// Speaks with Piper, the local neural voice, played through PipeWire.
class PiperSpeaker : public Speaker {
    Q_OBJECT

public:
    explicit PiperSpeaker(const QString &voices = QStringLiteral("/usr/share/piper-voices"), QObject *parent = nullptr);
    ~PiperSpeaker() override;

    void say(const QString &text, const QString &language) override;
    void stop() override;

    // A voice for an Omarchy language code ("en", "pt-BR"), or empty.
    QString voiceFor(const QString &language) const;
    // The reply as it should sound: markdown, links and code taken out.
    static QString spoken(const QString &text);

private:
    QString m_voices;
    QPointer<QProcess> m_piper;
    QPointer<QProcess> m_player;
    QByteArray m_errors;
};
