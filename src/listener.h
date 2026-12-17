#pragma once

#include <QByteArray>
#include <QObject>
#include <QProcess>
#include <QStringList>

#include "wakeword.h"

#include <deque>

// The microphone, always open while listening: it waits for the wake word,
// then captures what the person says until they pause. It runs on a thread of
// its own, so the models never hold up the window.
class Listener : public QObject {
    Q_OBJECT

public:
    enum Mode { Off, Wake, Capture };
    Q_ENUM(Mode)

    static constexpr int SampleRate = 16000;
    // How long a pause ends a request. Generous, so a person who speaks
    // slowly isn't cut off mid-sentence.
    static constexpr int EndSilenceMs = 1400;
    static constexpr int MaxCaptureMs = 30000;
    static constexpr float WakeThreshold = 0.5f;
    // The wake word is confirmed about 0.6 s after the phrase ends. A capture
    // starts with the audio of the second before, so "Hey Jarvis, stop" in
    // one breath keeps its "stop"; and the steps of that last stretch count
    // towards hearing speech.
    static constexpr int PrerollSteps = 13;
    static constexpr int AfterPhraseSteps = 6;

    // Tests pass a recorder of their own; the default is PipeWire's.
    explicit Listener(const QStringList &recorder = {}, QObject *parent = nullptr);
    ~Listener() override;

    Mode mode() const { return m_mode; }

    // Feeds audio as the microphone would. Public so tests can drive it.
    void process(const qint16 *samples, int count);

public slots:
    void loadWakeWord(const QString &folder, const QString &model);
    // Capture waits up to startTimeoutMs for speech to begin.
    void setMode(int mode, int startTimeoutMs = 5000);

signals:
    void wakeWordLoaded(bool ok, const QString &problem);
    void woke();
    void level(double level);
    void captured(const QByteArray &pcm);
    void nothingHeard();
    void microphoneFailed(const QString &detail);

private:
    void startRecorder();
    void stopRecorder();
    void chunk(const qint16 *samples, int count);
    void finishCapture();
    void judge(double loudness, int ms);

    QStringList m_recorderCommand;
    QProcess *m_recorder = nullptr;
    QByteArray m_leftover;
    QByteArray m_errors;
    bool m_stopping = false;

    WakeWord m_wake;
    Mode m_mode = Off;
    // Measured in audio, not on the clock, so it holds however fast samples
    // arrive.
    int m_msSinceWake = 1 << 20;

    QByteArray m_capture;
    // Before anything is learned, a quiet room's level.
    double m_noiseFloor = 60;
    std::deque<double> m_recent;
    // The last second of audio while waiting, with each step's loudness.
    std::deque<std::pair<QByteArray, double>> m_preroll;
    int m_captureMs = 0;
    int m_startTimeoutMs = 5000;
    int m_speechMs = 0;
    int m_silenceMs = 0;
    QVector<qint16> m_chunk;
};
