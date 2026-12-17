#include "transcriber.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtEndian>

DictationTranscriber::DictationTranscriber(QObject *parent) : Transcriber(parent) {
    m_poll.setInterval(150);
    m_poll.setSingleShot(true);
    connect(&m_poll, &QTimer::timeout, this, [this] { readSuperwhisper(m_session); });
}

DictationTranscriber::~DictationTranscriber() {
    cancel();
}

QByteArray DictationTranscriber::wav(const QByteArray &pcm) {
    QByteArray header;
    auto u32 = [&](quint32 v) { v = qToLittleEndian(v); header.append(reinterpret_cast<const char *>(&v), 4); };
    auto u16 = [&](quint16 v) { v = qToLittleEndian(v); header.append(reinterpret_cast<const char *>(&v), 2); };
    header.append("RIFF");
    u32(quint32(36 + pcm.size()));
    header.append("WAVEfmt ");
    u32(16);
    u16(1);         // PCM
    u16(1);         // mono
    u32(16000);     // sample rate
    u32(16000 * 2); // bytes per second
    u16(2);         // bytes per frame
    u16(16);        // bits per sample
    header.append("data");
    u32(quint32(pcm.size()));
    return header + pcm;
}

QProcess *DictationTranscriber::run(
    const QString &program, const QStringList &arguments,
    const std::function<void(int, const QByteArray &, const QByteArray &)> &done) {
    auto *process = new QProcess(this);
    m_process = process;
    const int generation = m_generation;
    connect(process, &QProcess::finished, this, [this, process, done, generation](int exitCode) {
        process->deleteLater();
        if (generation == m_generation)
            done(exitCode, process->readAllStandardOutput(), process->readAllStandardError());
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, program, generation](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        process->deleteLater();
        if (generation == m_generation) {
            finish();
            emit failed(Failed, program + ": " + process->errorString());
        }
    });
    process->start(program, arguments);
    return process;
}

void DictationTranscriber::transcribe(const QByteArray &pcm) {
    cancel();
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QDir().mkpath(folder);
    m_file = QDir(folder).filePath("request.wav");
    QSaveFile file(m_file);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(wav(pcm)) < 0 || !file.commit()) {
        emit failed(Failed, file.errorString());
        return;
    }
    run("omarchy-default-dictation", {}, [this](int exitCode, const QByteArray &out, const QByteArray &err) {
        if (exitCode != 0) {
            finish();
            emit failed(Failed, QString::fromUtf8(err).trimmed());
            return;
        }
        withBackend(QString::fromUtf8(out).trimmed());
    });
}

void DictationTranscriber::withBackend(const QString &backend) {
    if (backend == "superwhisper") {
        run("superwhisper", {"transcribe", m_file}, [this](int exitCode, const QByteArray &out, const QByteArray &err) {
            const QJsonObject reply = QJsonDocument::fromJson(out).object();
            if (exitCode != 0 || !reply.value("ok").toBool()) {
                finish();
                emit failed(Failed, QString::fromUtf8(err + out).trimmed());
                return;
            }
            m_session = reply.value("session_id").toInt(-1);
            m_polls = 0;
            readSuperwhisper(m_session);
        });
    } else if (backend == "voxtype") {
        run("voxtype", {"transcribe", m_file}, [this](int exitCode, const QByteArray &out, const QByteArray &err) {
            finish();
            if (exitCode != 0) {
                emit failed(Failed, QString::fromUtf8(err).trimmed());
                return;
            }
            // Voxtype prints what it loaded before the text itself.
            QStringList text;
            for (const QString &line : QString::fromUtf8(out).split('\n')) {
                if (!line.startsWith("Loading audio file") && !line.startsWith("Audio format")
                    && !line.startsWith("Processing "))
                    text << line.trimmed();
            }
            emit transcribed(text.join(' ').simplified(), QString());
        });
    } else {
        finish();
        emit failed(Unsupported, backend);
    }
}

// Superwhisper's command line answers `transcribe` at once with a session,
// and offers no way to wait for it, so this asks `read` until that session's
// text is there: a short, bounded wait for one request, not a standing poll.
void DictationTranscriber::readSuperwhisper(int session) {
    run("superwhisper", {"read"}, [this, session](int, const QByteArray &out, const QByteArray &) {
        const QJsonObject result = QJsonDocument::fromJson(out).object();
        if (result.value("session_id").toInt(-1) == session && result.contains("text")) {
            finish();
            emit transcribed(result.value("text").toString().simplified(), result.value("language").toString());
        } else if (++m_polls > 400) {
            finish();
            emit failed(Failed, QStringLiteral("superwhisper read: no result"));
        } else {
            m_poll.start();
        }
    });
}

void DictationTranscriber::cancel() {
    ++m_generation;
    m_poll.stop();
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->deleteLater();
    }
    finish();
}

void DictationTranscriber::finish() {
    // The recording is the person's voice: keep it no longer than needed.
    if (!m_file.isEmpty())
        QFile::remove(m_file);
    m_file.clear();
}
