#pragma once

#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QSettings>

// The agent that carries requests out. Abstract, so tests can stand in for it.
class Agent : public QObject {
    Q_OBJECT

public:
    enum Failure { Unsupported, Missing, Failed };
    Q_ENUM(Failure)

    using QObject::QObject;
    virtual void send(const QString &request) = 0;
    virtual void cancel() = 0;
    // Starts a new conversation with the next request.
    virtual void reset() = 0;
    // The model the agent works with, kept across restarts; the next request
    // uses a change, and the conversation carries on.
    virtual QString model() const = 0;
    virtual void setModel(const QString &model) = 0;

    // The models a person can pick, quickest first, and the default: quick
    // enough to answer by voice, able enough to drive apps.
    static QStringList models() { return {"haiku", "sonnet", "opus", "fable"}; }
    static QString defaultModel() { return QStringLiteral("sonnet"); }

signals:
    // Something the agent is doing, such as a command it runs.
    void step(const QString &text);
    // What the agent says between steps ("Now the fillets"), not its reply.
    void narration(const QString &text);
    void replied(const QString &text);
    // Unsupported carries the default agent's name, Missing the program, and
    // Failed what went wrong.
    void failed(int failure, const QString &detail);
};

// Omarchy's default agent, when it is Claude Code, run headless in one
// continuing session so a follow-up ("now the second one") has its context.
class ClaudeAgent : public Agent {
    Q_OBJECT

public:
    explicit ClaudeAgent(QSettings *settings, QObject *parent = nullptr);
    ~ClaudeAgent() override;

    void send(const QString &request) override;
    void cancel() override;
    void reset() override;
    QString model() const override;
    void setModel(const QString &model) override;

    // What the agent is told about working for a person by voice.
    static QString instructions();
    // The arguments one request runs Claude Code with.
    static QStringList arguments(const QString &session, const QString &model = {});
    // A short line for a tool call in Claude Code's stream-json output.
    static QString describe(const QJsonObject &toolUse);

private:
    void start(const QString &request);
    void line(const QByteArray &json);

    QSettings *m_settings;
    QPointer<QProcess> m_process;
    QByteArray m_buffer;
    QByteArray m_errors;
    QString m_result;
    // The agent's latest words: narration once a step follows them, and
    // otherwise its reply, which arrives again as the result.
    QString m_pendingText;
    bool m_resultSeen = false;
    bool m_resultError = false;
};
