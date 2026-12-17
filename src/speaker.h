#pragma once

#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QSettings>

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
    // With settings, the voices that crashed are remembered across runs.
    explicit PiperSpeaker(const QString &voices = QStringLiteral("/usr/share/piper-voices"), QSettings *settings = nullptr,
                          QObject *parent = nullptr);
    ~PiperSpeaker() override;

    void say(const QString &text, const QString &language) override;
    void stop() override;

    // The voices for an Omarchy language code ("en", "pt-BR"), best first,
    // leaving out any that has crashed; the first, or empty.
    QStringList voicesFor(const QString &language) const;
    QString voiceFor(const QString &language) const;
    // The reply as it should sound: markdown, links and code taken out.
    static QString spoken(const QString &text);
    // Which Piper is installed: its file, size and time.
    static QString piperStamp();

private:
    QString m_voices;
    QPointer<QProcess> m_piper;
    QPointer<QProcess> m_player;
    QByteArray m_errors;
    // Voices that aborted. Some of Piper's voices lack sounds their own
    // language uses and abort on them every time, and each abort is a crash
    // the desktop reports, so one is never tried again.
    QSet<QString> m_broken;
    QSettings *m_settings = nullptr;
};
