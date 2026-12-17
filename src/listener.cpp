#include "listener.h"

#include <QtMath>

namespace {

// The loudness of a stretch of audio, as the root mean square of its samples
// around their mean. Some microphones (laptop digital ones among them) add a
// constant offset of thousands to every sample, which is no sound at all but
// would otherwise drown out the difference speech makes.
double rms(const qint16 *samples, int count) {
    if (!count)
        return 0.0;
    double mean = 0;
    for (int i = 0; i < count; ++i)
        mean += samples[i];
    mean /= count;
    double sum = 0;
    for (int i = 0; i < count; ++i)
        sum += (samples[i] - mean) * (samples[i] - mean);
    return std::sqrt(sum / count);
}

} // namespace

Listener::Listener(const QStringList &recorder, QObject *parent)
    : QObject(parent),
      m_recorderCommand(recorder.isEmpty() ? QStringList{"pw-record", "--raw", "--rate", "16000", "--channels", "1",
                                                         "--format", "s16", "-"}
                                           : recorder) {}

Listener::~Listener() {
    stopRecorder();
}

void Listener::loadWakeWord(const QString &folder, const QString &model) {
    QString problem;
    const bool ok = m_wake.load(folder, model, &problem);
    emit wakeWordLoaded(ok, problem);
}

void Listener::setMode(int mode, int startTimeoutMs) {
    m_mode = Mode(mode);
    m_capture.clear();
    m_captureMs = m_speechMs = m_silenceMs = 0;
    m_startTimeoutMs = startTimeoutMs;
    if (m_mode == Off) {
        stopRecorder();
        emit level(0);
    } else {
        startRecorder();
    }
}

void Listener::startRecorder() {
    if (m_recorder)
        return;
    m_recorder = new QProcess(this);
    m_leftover.clear();
    m_errors.clear();
    m_stopping = false;
    connect(m_recorder, &QProcess::readyReadStandardOutput, this, [this] {
        QByteArray bytes = m_leftover + m_recorder->readAllStandardOutput();
        const qsizetype whole = bytes.size() / 2 * 2;
        m_leftover = bytes.mid(whole);
        process(reinterpret_cast<const qint16 *>(bytes.constData()), int(whole / 2));
    });
    connect(m_recorder, &QProcess::readyReadStandardError, this,
            [this] { m_errors = (m_errors + m_recorder->readAllStandardError()).right(2000); });
    // A recorder that ends while hark still listens has lost the microphone:
    // say so rather than listen to nothing.
    auto ended = [this](const QString &detail) {
        if (m_stopping || !m_recorder)
            return;
        m_recorder->deleteLater();
        m_recorder = nullptr;
        m_mode = Off;
        emit level(0);
        emit microphoneFailed(detail);
    };
    connect(m_recorder, &QProcess::errorOccurred, this, [this, ended](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            ended(m_recorderCommand.constFirst() + ": " + m_recorder->errorString());
    });
    connect(m_recorder, &QProcess::finished, this,
            [this, ended] { ended(QString::fromUtf8(m_errors).trimmed()); });
    m_recorder->start(m_recorderCommand.constFirst(), m_recorderCommand.mid(1));
}

void Listener::stopRecorder() {
    if (!m_recorder)
        return;
    m_stopping = true;
    m_recorder->disconnect(this);
    m_recorder->kill();
    m_recorder->waitForFinished(1000);
    delete m_recorder;
    m_recorder = nullptr;
}

void Listener::process(const qint16 *samples, int count) {
    // Loudness and pauses are judged in the wake word's own 80 ms steps.
    for (int i = 0; i < count; ++i) {
        m_chunk.append(samples[i]);
        if (m_chunk.size() == WakeWord::ChunkSamples) {
            chunk(m_chunk.constData(), int(m_chunk.size()));
            m_chunk.clear();
        }
    }
}

void Listener::chunk(const qint16 *samples, int count) {
    const double loudness = rms(samples, count);
    // Map -60 dBFS to 0 and full scale to 1, for the window's meter.
    const double db = 20 * std::log10(std::max(loudness, 1.0) / 32768.0);
    emit level(std::clamp((db + 60) / 60, 0.0, 1.0));

    const int ms = count * 1000 / SampleRate;
    if (m_mode == Wake) {
        // The room's quiet level, learned while waiting, so speech is told
        // from a fan or a fridge rather than from a fixed threshold: the
        // quietest fifth of the last few seconds, which neither speech nor
        // the click of the microphone opening can pull up.
        m_recent.push_back(loudness);
        while (m_recent.size() > 40)
            m_recent.pop_front();
        std::vector<double> sorted(m_recent.begin(), m_recent.end());
        std::nth_element(sorted.begin(), sorted.begin() + qsizetype(sorted.size() / 5), sorted.end());
        m_noiseFloor = sorted[sorted.size() / 5];

        m_preroll.emplace_back(QByteArray(reinterpret_cast<const char *>(samples), count * 2), loudness);
        while (m_preroll.size() > size_t(PrerollSteps))
            m_preroll.pop_front();

        m_msSinceWake = std::min(m_msSinceWake + ms, 1 << 20);
        const float score = m_wake.process(samples, count);
        if (score > WakeThreshold && m_msSinceWake > 1500) {
            m_msSinceWake = 0;
            m_wake.reset();
            // Capture starts here, not when the window answers, so a person
            // who says the request in the same breath loses none of it.
            const auto preroll = std::move(m_preroll);
            m_preroll.clear();
            setMode(Capture);
            const size_t after = preroll.size() > size_t(AfterPhraseSteps) ? preroll.size() - AfterPhraseSteps : 0;
            for (size_t i = 0; i < preroll.size(); ++i) {
                m_capture.append(preroll[i].first);
                if (i >= after)
                    judge(preroll[i].second, ms);
            }
            emit woke();
        }
        return;
    }
    if (m_mode != Capture)
        return;

    m_capture.append(reinterpret_cast<const char *>(samples), count * 2);
    m_captureMs += ms;
    judge(loudness, ms);

    const bool heard = m_speechMs >= 240;
    if (!heard && m_captureMs >= m_startTimeoutMs) {
        // Anything that rose above the room at all is worth transcribing:
        // a request dropped here is lost, one sent in vain costs a moment.
        if (m_speechMs > 0) {
            finishCapture();
            return;
        }
        setMode(Wake);
        emit nothingHeard();
    } else if ((heard && m_silenceMs >= EndSilenceMs) || m_captureMs >= MaxCaptureMs) {
        finishCapture();
    }
}

void Listener::judge(double loudness, int ms) {
    // Soft speech is often only a few times louder than a quiet room, so the
    // bar is low; Superwhisper's own detection judges what was said.
    if (loudness > std::max(m_noiseFloor * 2.5, 120.0)) {
        m_speechMs += ms;
        m_silenceMs = 0;
    } else {
        m_silenceMs += ms;
    }
}

void Listener::finishCapture() {
    const QByteArray pcm = m_capture;
    setMode(Wake);
    m_wake.reset();
    emit captured(pcm);
}
