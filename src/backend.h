#pragma once

#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QSettings>
#include <QStringList>

#include "agent.h"
#include "conversation.h"
#include "speaker.h"
#include "transcriber.h"

// hark's state: it waits for the wake word, hears a request, has the
// dictation backend write it down, gives it to the agent, and reads the
// reply aloud. The Listener runs on its own thread and is reached through
// signals, so tests drive this with the slots alone.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(Problem problem READ problem NOTIFY problemChanged)
    Q_PROPERTY(QString problemDetail READ problemDetail NOTIFY problemChanged)
    Q_PROPERTY(bool working READ working NOTIFY stateChanged)
    Q_PROPERTY(bool muted READ muted NOTIFY stateChanged)
    Q_PROPERTY(bool speak READ speak NOTIFY speakChanged)
    Q_PROPERTY(double level READ level NOTIFY levelChanged)
    Q_PROPERTY(int queued READ queued NOTIFY stateChanged)
    Q_PROPERTY(QString wakePhrase READ wakePhrase NOTIFY wakeWordChanged)
    Q_PROPERTY(QString lastHeard READ lastHeard NOTIFY lastHeardChanged)
    Q_PROPERTY(QString model READ model WRITE setModel NOTIFY modelChanged)
    Q_PROPERTY(Conversation *conversation READ conversation CONSTANT)

public:
    enum State { NoWakeWord, Downloading, Waiting, Muted, Hearing, Transcribing, Working, Speaking };
    Q_ENUM(State)
    enum Problem { None, ModelsMissing, DownloadFailed, MicrophoneFailed, DictationUnsupported, AgentUnsupported, AgentMissing };
    Q_ENUM(Problem)

    struct WakeWordModel {
        QString id, file, phrase;
    };
    static const QList<WakeWordModel> &wakeWords();

    // How long a follow-up answer may take to begin, after a question.
    static constexpr int FollowUpMs = 8000;
    static constexpr int TalkMs = 6000;

    Backend(QSettings *settings, Transcriber *transcriber, Agent *agent, Speaker *speaker, const QString &models,
            QObject *parent = nullptr);

    State state() const;
    Problem problem() const { return m_problem; }
    QString problemDetail() const { return m_problemDetail; }
    bool working() const { return m_working; }
    bool muted() const { return m_muted; }
    bool speak() const { return m_speak; }
    double level() const { return m_level; }
    int queued() const { return int(m_queue.size()); }
    QString wakePhrase() const { return wakeWord().phrase; }
    QString lastHeard() const { return m_lastHeard; }
    QString model() const;
    // Picks the agent's model ("haiku", "sonnet", "opus", "fable"); false for
    // one it doesn't know.
    bool setModel(const QString &model);
    // The model a spoken request asks to switch to ("use opus", "gebruik
    // haiku"), or empty when it asks something else.
    static QString modelAskedFor(const QString &request);
    Conversation *conversation() { return &m_conversation; }

    // The language replies are spoken in.
    void setLanguage(const QString &language) { m_language = language; }

    // The request as the agent should get it: without the wake phrase it may
    // start with, or empty when nothing is left.
    QString request(const QString &heard) const;

    // Loads the wake word, or reports that its models aren't downloaded.
    Q_INVOKABLE void start();
    // Listens for a request now, without the wake word.
    Q_INVOKABLE void talk();
    // Stops whatever is happening: listening, the agent, and speech.
    Q_INVOKABLE void stop();
    Q_INVOKABLE void toggleMute();
    Q_INVOKABLE void toggleSpeak();
    Q_INVOKABLE void newConversation();
    Q_INVOKABLE void nextWakeWord();
    Q_INVOKABLE void downloadModels();
    // While the screen is locked the microphone stays closed, so speech in
    // the room can't drive a desktop no one is at.
    void setLocked(bool locked);
    bool locked() const { return m_locked; }

public slots:
    void onWakeWordLoaded(bool ok, const QString &problem);
    void onWoke();
    void onLevel(double level);
    void onCaptured(const QByteArray &pcm);
    void onNothingHeard();
    void onMicrophoneFailed(const QString &detail);

signals:
    void stateChanged();
    void problemChanged();
    void speakChanged();
    void levelChanged();
    void wakeWordChanged();
    void lastHeardChanged();
    void modelChanged();
    // The agent starts on a request.
    void requestStarted(const QString &request);
    // To the Listener, across its thread.
    void listenerModeRequested(int mode, int startTimeoutMs);
    void wakeWordRequested(const QString &folder, const QString &model);

private:
    const WakeWordModel &wakeWord() const;
    QStringList missingModels() const;
    void heard(const QString &text, const QString &language);
    void sendNext();
    void replied(const QString &text);
    void listen(int mode, int startTimeoutMs = 0);
    void setProblem(Problem problem, const QString &detail = {});
    void update();
    void downloadNext(QStringList files);

    QSettings *m_settings;
    Transcriber *m_transcriber;
    Agent *m_agent;
    Speaker *m_speaker;
    QString m_models;
    QString m_language = QStringLiteral("en");
    QString m_spokenLanguage;
    Conversation m_conversation;

    Problem m_problem = None;
    QString m_problemDetail;
    bool m_wakeReady = false;
    bool m_downloading = false;
    bool m_muted = false;
    bool m_hearing = false;
    bool m_transcribing = false;
    bool m_working = false;
    bool m_speaking = false;
    bool m_followUp = false;
    // The capture began with the wake word, and hasn't been listened past yet.
    bool m_fromWake = false;
    bool m_speak = true;
    bool m_locked = false;
    double m_level = 0;
    QStringList m_queue;
    QString m_lastHeard;
    State m_state = NoWakeWord;
    QPointer<QProcess> m_download;
};
