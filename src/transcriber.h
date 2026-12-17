#pragma once

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QTimer>

#include <functional>

// Turns a captured request into text. Abstract, so tests can stand in for the
// dictation backend.
class Transcriber : public QObject {
    Q_OBJECT

public:
    enum Failure { Unsupported, Failed };
    Q_ENUM(Failure)

    using QObject::QObject;
    // 16 kHz mono 16-bit samples.
    virtual void transcribe(const QByteArray &pcm) = 0;
    virtual void cancel() = 0;

signals:
    // The language is the one the backend heard, when it says, or empty.
    void transcribed(const QString &text, const QString &language);
    // Unsupported carries the backend's name, Failed what went wrong.
    void failed(int failure, const QString &detail);
};

// Transcribes with the dictation backend picked in Omarchy, so a request is
// heard with the same model, language and vocabulary as dictation.
// Superwhisper and Voxtype can transcribe a file and hand the text back.
class DictationTranscriber : public Transcriber {
    Q_OBJECT

public:
    explicit DictationTranscriber(QObject *parent = nullptr);
    ~DictationTranscriber() override;

    void transcribe(const QByteArray &pcm) override;
    void cancel() override;

    // Writes 16 kHz mono samples as a WAV file.
    static QByteArray wav(const QByteArray &pcm);

private:
    QProcess *run(const QString &program, const QStringList &arguments,
                  const std::function<void(int exitCode, const QByteArray &out, const QByteArray &err)> &done);
    void withBackend(const QString &backend);
    void readSuperwhisper(int session);
    void finish();

    QString m_file;
    QPointer<QProcess> m_process;
    QTimer m_poll;
    int m_session = -1;
    int m_polls = 0;
    int m_generation = 0;
};
