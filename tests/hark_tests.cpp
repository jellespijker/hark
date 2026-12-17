#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "language.h"
#include "hud.h"
#include "server.h"
#include <QJsonArray>
#include <QLocalSocket>
#include "translator.h"
#include "agent.h"
#include "conversation.h"
#include "listener.h"
#include "speaker.h"
#include "transcriber.h"
#include "wakeword.h"
#include <QSettings>
#include <QSignalSpy>

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

// The samples of a 16-bit mono WAV file in tests/data.
QVector<qint16> readWav(const QString &name) {
    QFile file(QFINDTESTDATA("data/" + name));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray bytes = file.readAll();
    const qsizetype data = bytes.indexOf("data");
    if (data < 0)
        return {};
    QVector<qint16> samples((bytes.size() - data - 8) / 2);
    memcpy(samples.data(), bytes.constData() + data + 8, samples.size() * 2);
    return samples;
}

// The highest score the wake word gives a recording, fed in the uneven pieces
// a microphone delivers.
float wakeScore(WakeWord &wake, const QVector<qint16> &samples) {
    float best = 0;
    for (qsizetype at = 0; at < samples.size(); at += 1000)
        best = std::max(best, wake.process(samples.constData() + at, int(std::min<qsizetype>(1000, samples.size() - at))));
    return best;
}

// Stand-ins for the dictation backend, the agent and the voice, recording
// what the Backend asks of them.
class FakeTranscriber : public Transcriber {
public:
    void transcribe(const QByteArray &pcm) override { requests << pcm; }
    void cancel() override { ++cancels; }
    QList<QByteArray> requests;
    int cancels = 0;
};

class FakeAgent : public Agent {
public:
    void send(const QString &request) override { sent << request; }
    void cancel() override { ++cancels; }
    void reset() override { ++resets; }
    QString model() const override { return m_model; }
    void setModel(const QString &model) override { m_model = model; }
    QString m_model = defaultModel();
    QStringList sent;
    int cancels = 0, resets = 0;
};

class FakeSpeaker : public Speaker {
public:
    void say(const QString &text, const QString &language) override { said << text; languages << language; }
    void stop() override { ++stops; }
    QStringList said, languages;
    int stops = 0;
};

// A Backend with fakes around it, settings in a temp folder, and the wake
// word loaded.
struct Harness {
    QTemporaryDir dir;
    QSettings settings{dir.filePath("hark.conf"), QSettings::IniFormat};
    FakeTranscriber transcriber;
    FakeAgent agent;
    FakeSpeaker speaker;
    Backend backend{&settings, &transcriber, &agent, &speaker, dir.filePath("models")};
    QSignalSpy modes{&backend, &Backend::listenerModeRequested};

    Harness() { backend.onWakeWordLoaded(true, {}); }

    // Says a request as if the Listener heard it and the backend wrote it down.
    void say(const QString &text, const QString &language = {}) {
        backend.onWoke();
        backend.onCaptured(QByteArray(3200, '\0'));
        emit transcriber.transcribed(text, language);
    }
    int lastMode() const { return modes.isEmpty() ? -1 : modes.constLast().at(0).toInt(); }
};

// An executable shell script in a folder.
void script(const QString &path, const QByteArray &body) {
    write(path, "#!/bin/sh\n" + body);
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
}

// Puts only `folder` on PATH while it lives, so the fakes there are the
// programs found, and nothing of the machine's.
struct OnlyPath {
    QByteArray saved = qgetenv("PATH");
    explicit OnlyPath(const QString &folder) { qputenv("PATH", folder.toUtf8()); }
    ~OnlyPath() { qputenv("PATH", saved); }
};

// Loud and quiet stretches of audio, for the Listener's pause detection.
QVector<qint16> tone(int ms, int amplitude = 6000) {
    QVector<qint16> samples(ms * 16);
    for (qsizetype i = 0; i < samples.size(); ++i)
        samples[i] = qint16(amplitude * std::sin(i * 0.2));
    return samples;
}

QVector<qint16> silence(int ms) {
    return QVector<qint16>(ms * 16, 0);
}

QString testModels() {
    return qEnvironmentVariable("HARK_TEST_MODELS");
}

} // namespace

class HarkTests : public QObject {
    Q_OBJECT

private slots:

    void requestLeavesOutTheWakePhrase() {
        Harness h;
        QCOMPARE(h.backend.request("Hey Jarvis, open my downloads."), QString("open my downloads."));
        QCOMPARE(h.backend.request("jarvis open my downloads"), QString("open my downloads"));
        QCOMPARE(h.backend.request("Hé Jarvis, open mijn downloads."), QString("open mijn downloads."));
        QCOMPARE(h.backend.request("Open the Jarvis notes"), QString("Open the Jarvis notes"));
        QCOMPARE(h.backend.request("Hey Jarvis."), QString());
    }

    void requestGoesToTheAgentAndTheReplyIsSpoken() {
        Harness h;
        QCOMPARE(h.backend.state(), Backend::Waiting);
        h.backend.onWoke();
        QCOMPARE(h.backend.state(), Backend::Hearing);
        h.backend.onCaptured(QByteArray(3200, '\0'));
        QCOMPARE(h.backend.state(), Backend::Transcribing);
        QCOMPARE(h.transcriber.requests.size(), 1);

        emit h.transcriber.transcribed("Hey Jarvis, open Firefox", "en");
        QCOMPARE(h.agent.sent, QStringList{"open Firefox"});
        QCOMPARE(h.backend.state(), Backend::Working);
        QVERIFY(h.backend.working());

        emit h.agent.step("omarchy agent computer launch --foreground firefox");
        emit h.agent.replied("Firefox is open.");
        QCOMPARE(h.speaker.said, QStringList{"Firefox is open."});
        QCOMPARE(h.backend.state(), Backend::Speaking);
        emit h.speaker.finished();
        QCOMPARE(h.backend.state(), Backend::Waiting);

        const auto &entries = h.backend.conversation()->entries();
        QCOMPARE(entries.size(), 3);
        QCOMPARE(entries[0].kind, Conversation::You);
        QCOMPARE(entries[1].kind, Conversation::Step);
        QCOMPARE(entries[2].kind, Conversation::Reply);
    }

    void aQuestionListensForTheAnswer() {
        Harness h;
        h.say("close the window");
        emit h.agent.replied("There are two windows open. Which one?");
        QVERIFY(h.lastMode() != Listener::Capture);
        emit h.speaker.finished();
        QCOMPARE(h.lastMode(), int(Listener::Capture));
        QCOMPARE(h.modes.constLast().at(1).toInt(), Backend::FollowUpMs);
        QCOMPARE(h.backend.state(), Backend::Hearing);
    }

    void silentRepliesStillWaitForAnAnswer() {
        Harness h;
        h.backend.toggleSpeak();
        QVERIFY(!h.backend.speak());
        QCOMPARE(h.settings.value("speak").toBool(), false);
        h.say("close the window");
        emit h.agent.replied("Which one?");
        QVERIFY(h.speaker.said.isEmpty());
        QCOMPARE(h.lastMode(), int(Listener::Capture));
    }

    void replyIsSpokenInTheLanguageOfTheRequest() {
        Harness h;
        h.backend.setLanguage("en");
        h.say("Open mijn downloads", "nl");
        emit h.agent.replied("Je downloads staan open.");
        QCOMPARE(h.speaker.languages, QStringList{"nl"});

        emit h.speaker.finished();
        h.say("Open my downloads");
        emit h.agent.replied("Done.");
        QCOMPARE(h.speaker.languages.constLast(), QString("en"));
    }

    void requestsWhileWorkingWaitTheirTurn() {
        Harness h;
        h.say("open Firefox");
        h.say("and then the calendar");
        QCOMPARE(h.agent.sent, QStringList{"open Firefox"});
        QCOMPARE(h.backend.queued(), 1);
        emit h.agent.replied("Firefox is open.");
        QCOMPARE(h.agent.sent, (QStringList{"open Firefox", "and then the calendar"}));
        QCOMPARE(h.backend.queued(), 0);
    }

    void stopByVoiceStopsEverything() {
        for (const QString word : {"Stop.", "Hey Jarvis, never mind", "Laat maar!", "Annuleer"}) {
            Harness h;
            h.say("open Firefox");
            h.say("and the calendar");
            h.say(word);
            QCOMPARE(h.agent.cancels, 1);
            QCOMPARE(h.agent.sent.size(), 1);
            QCOMPARE(h.backend.queued(), 0);
            QVERIFY(!h.backend.working());
            QCOMPARE(h.backend.conversation()->entries().constLast().note, int(Conversation::Stopped));
        }
    }

    void theWakeWordInterruptsSpeech() {
        Harness h;
        h.say("what time is it");
        emit h.agent.replied("It is ten past nine.");
        QCOMPARE(h.backend.state(), Backend::Speaking);
        h.backend.onWoke();
        QCOMPARE(h.speaker.stops, 1);
        QCOMPARE(h.backend.state(), Backend::Hearing);
    }

    void newConversationStartsOver() {
        Harness h;
        h.say("open Firefox");
        emit h.agent.replied("Done.");
        emit h.speaker.finished();
        h.say("Nieuw gesprek.");
        QCOMPARE(h.agent.resets, 1);
        QCOMPARE(h.agent.sent.size(), 1);
        QCOMPARE(h.backend.conversation()->count(), 1);
        QCOMPARE(h.backend.conversation()->entries().constFirst().note, int(Conversation::NewConversation));
    }

    void onlyTheWakeWordListensForTheRest() {
        Harness h;
        h.say("Hey Jarvis.");
        // A pause to think: hark listens again rather than give up.
        QCOMPARE(h.lastMode(), int(Listener::Capture));
        QCOMPARE(h.backend.state(), Backend::Hearing);
        h.backend.onCaptured(QByteArray(3200, '\0'));
        emit h.transcriber.transcribed("open Firefox", "en");
        QCOMPARE(h.agent.sent, QStringList{"open Firefox"});
    }

    void nothingHeardIsSaid() {
        Harness h;
        h.backend.talk();
        h.backend.onCaptured(QByteArray(3200, '\0'));
        emit h.transcriber.transcribed("Hey Jarvis.", "en");
        QVERIFY(h.agent.sent.isEmpty());
        QCOMPARE(h.backend.conversation()->entries().constLast().note, int(Conversation::NothingHeard));
        QCOMPARE(h.backend.state(), Backend::Waiting);
    }

    void muteClosesTheMicrophone() {
        Harness h;
        h.backend.toggleMute();
        QVERIFY(h.backend.muted());
        QCOMPARE(h.lastMode(), int(Listener::Off));
        QCOMPARE(h.backend.state(), Backend::Muted);
        // Talking opens it again: the person asked to be heard.
        h.backend.talk();
        QCOMPARE(h.lastMode(), int(Listener::Capture));
        QVERIFY(!h.backend.muted());
    }

    void problemsAreReported() {
        Harness h;
        emit h.transcriber.failed(Transcriber::Unsupported, "hex");
        QCOMPARE(h.backend.problem(), Backend::DictationUnsupported);
        QCOMPARE(h.backend.problemDetail(), QString("hex"));
        h.say("open Firefox");
        emit h.agent.failed(Agent::Unsupported, "codex");
        QCOMPARE(h.backend.problem(), Backend::AgentUnsupported);
        QVERIFY(!h.backend.working());
        h.backend.onMicrophoneFailed("no source");
        QCOMPARE(h.backend.problem(), Backend::MicrophoneFailed);
        h.backend.onWakeWordLoaded(true, {});
        QCOMPARE(h.backend.problem(), Backend::None);
    }

    void missingModelsAreDownloaded() {
        Harness h;
        QSignalSpy requested(&h.backend, &Backend::wakeWordRequested);
        h.backend.start();
        QCOMPARE(h.backend.problem(), Backend::ModelsMissing);
        QCOMPARE(h.backend.state(), Backend::NoWakeWord);
        QVERIFY(requested.isEmpty());

        qputenv("HARK_MODEL_URL", QUrl::fromLocalFile(testModels()).toString().toUtf8());
        h.backend.downloadModels();
        QCOMPARE(h.backend.state(), Backend::Downloading);
        QTRY_COMPARE_WITH_TIMEOUT(requested.size(), 1, 10000);
        qunsetenv("HARK_MODEL_URL");
        QCOMPARE(requested.constFirst().at(1).toString(), h.dir.filePath("models/hey_jarvis_v0.1.onnx"));
        QCOMPARE(QFileInfo(h.dir.filePath("models/embedding_model.onnx")).size(),
                 QFileInfo(testModels() + "/embedding_model.onnx").size());
        QVERIFY(!QFileInfo::exists(h.dir.filePath("models/embedding_model.onnx.part")));
    }

    void aFailedDownloadIsReported() {
        Harness h;
        qputenv("HARK_MODEL_URL", QUrl::fromLocalFile(h.dir.filePath("nowhere")).toString().toUtf8());
        h.backend.downloadModels();
        QTRY_COMPARE(h.backend.problem(), Backend::DownloadFailed);
        qunsetenv("HARK_MODEL_URL");
        QVERIFY(QDir(h.dir.filePath("models")).entryList(QDir::Files).isEmpty());
    }

    void listenerKeepsAWordSaidRightAfterTheWakeWord() {
        // "Hey Jarvis, stop." in one breath: the stop is over before the
        // wake word is confirmed, and must still be in the capture.
        Listener listener({"sleep", "60"});
        QSignalSpy woke(&listener, &Listener::woke);
        QSignalSpy captured(&listener, &Listener::captured);
        QSignalSpy nothing(&listener, &Listener::nothingHeard);
        listener.loadWakeWord(testModels(), testModels() + "/hey_jarvis_v0.1.onnx");
        listener.setMode(Listener::Wake);
        const QVector<qint16> room = tone(2000, 40);
        listener.process(room.constData(), int(room.size()));
        const QVector<qint16> clip = readWav("hey-jarvis-stop.wav");
        listener.process(clip.constData(), int(clip.size()));
        listener.process(room.constData(), int(room.size()));
        QCOMPARE(woke.size(), 1);
        QVERIFY(nothing.isEmpty());
        QCOMPARE(captured.size(), 1);
        // The second before the confirmation is in it.
        QVERIFY(captured.constFirst().at(0).toByteArray().size() >= Listener::PrerollSteps * WakeWord::ChunkSamples * 2);
    }

    void listenerCapturesUntilThePause() {
        Listener listener({"sleep", "60"});
        QSignalSpy captured(&listener, &Listener::captured);
        listener.setMode(Listener::Wake);
        listener.process(silence(1000).constData(), 16000);
        listener.setMode(Listener::Capture, 5000);
        const QVector<qint16> speech = tone(1200);
        listener.process(speech.constData(), int(speech.size()));
        // A short breath doesn't end it.
        listener.process(silence(600).constData(), 600 * 16);
        listener.process(speech.constData(), int(speech.size()));
        QVERIFY(captured.isEmpty());
        listener.process(silence(1600).constData(), 1600 * 16);
        QCOMPARE(captured.size(), 1);
        QVERIFY(captured.constFirst().at(0).toByteArray().size() >= (1200 * 2 + 600) * 32);
        QCOMPARE(listener.mode(), Listener::Wake);
    }

    void listenerHearsSpeechOverAnOffset() {
        // A digital microphone that adds 4000 to every sample, as some
        // laptops' do: the quiet room and the speech both ride on it.
        auto offset = [](QVector<qint16> samples) {
            for (qint16 &s : samples)
                s = qint16(s + 4000);
            return samples;
        };
        Listener listener({"sleep", "60"});
        QSignalSpy captured(&listener, &Listener::captured);
        QSignalSpy nothing(&listener, &Listener::nothingHeard);
        listener.setMode(Listener::Wake);
        const QVector<qint16> room = offset(tone(2000, 300));
        listener.process(room.constData(), int(room.size()));
        listener.setMode(Listener::Capture, 5000);
        const QVector<qint16> speech = offset(tone(1500, 3000));
        listener.process(speech.constData(), int(speech.size()));
        const QVector<qint16> pause = offset(silence(1600));
        listener.process(pause.constData(), int(pause.size()));
        QVERIFY(nothing.isEmpty());
        QCOMPARE(captured.size(), 1);
    }

    void listenerHearsASoftSpeaker() {
        // Levels as a real laptop microphone gave them: a spike as it opens,
        // a room at about 30, and a soft request at 600 to 1000 with quieter
        // stretches between the words.
        Listener listener({"sleep", "60"});
        QSignalSpy captured(&listener, &Listener::captured);
        QSignalSpy nothing(&listener, &Listener::nothingHeard);
        listener.setMode(Listener::Wake);
        const QVector<qint16> click = tone(80, 12000);
        listener.process(click.constData(), int(click.size()));
        const QVector<qint16> room = tone(3000, 40);
        listener.process(room.constData(), int(room.size()));
        listener.setMode(Listener::Capture, 5000);
        for (int amplitude : {1100, 1300, 300, 200, 1200, 1400, 900, 500}) {
            const QVector<qint16> part = tone(320, amplitude);
            listener.process(part.constData(), int(part.size()));
        }
        listener.process(room.constData(), int(room.size()));
        QVERIFY(nothing.isEmpty());
        QCOMPARE(captured.size(), 1);
    }

    void listenerSendsABriefSoundRatherThanDropIt() {
        Listener listener({"sleep", "60"});
        QSignalSpy captured(&listener, &Listener::captured);
        listener.setMode(Listener::Wake);
        const QVector<qint16> room = tone(3000, 40);
        listener.process(room.constData(), int(room.size()));
        listener.setMode(Listener::Capture, 2000);
        const QVector<qint16> word = tone(160, 1000);
        listener.process(word.constData(), int(word.size()));
        listener.process(room.constData(), int(room.size()));
        QCOMPARE(captured.size(), 1);
    }

    void listenerGivesUpWhenNothingIsSaid() {
        Listener listener({"sleep", "60"});
        QSignalSpy nothing(&listener, &Listener::nothingHeard);
        listener.setMode(Listener::Capture, 2000);
        listener.process(silence(2100).constData(), 2100 * 16);
        QCOMPARE(nothing.size(), 1);
        QCOMPARE(listener.mode(), Listener::Wake);
    }

    void listenerWakesAndHearsTheRequest() {
        Listener listener({"sleep", "60"});
        QSignalSpy loaded(&listener, &Listener::wakeWordLoaded);
        QSignalSpy woke(&listener, &Listener::woke);
        QSignalSpy captured(&listener, &Listener::captured);
        listener.loadWakeWord(testModels(), testModels() + "/hey_jarvis_v0.1.onnx");
        QVERIFY(loaded.constFirst().at(0).toBool());
        listener.setMode(Listener::Wake);
        for (const QString clip : {"not-the-wake-word.wav", "hey-jarvis-1.wav", "request.wav"}) {
            const QVector<qint16> audio = readWav(clip);
            listener.process(audio.constData(), int(audio.size()));
        }
        listener.process(silence(1600).constData(), 1600 * 16);
        QCOMPARE(woke.size(), 1);
        QCOMPARE(captured.size(), 1);
    }

    void listenerSaysWhenTheMicrophoneFails() {
        Listener listener({"hark-no-such-recorder"});
        QSignalSpy failed(&listener, &Listener::microphoneFailed);
        listener.setMode(Listener::Wake);
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(failed.constFirst().at(0).toString().startsWith("hark-no-such-recorder"));
        QCOMPARE(listener.mode(), Listener::Off);
    }

    void claudeRunsInOneContinuingSession() {
        QTemporaryDir bin;
        script(bin.filePath("omarchy-default-agent"), "echo claude\n");
        // Records its arguments and what it was asked, and answers as Claude
        // Code's stream-json does.
        script(bin.filePath("claude"),
               "printf '%s\\n' \"$@\" > '" + bin.filePath("args").toUtf8() + "'\n"
               "read -r request; echo \"$request\" > '" + bin.filePath("request").toUtf8() + "'\n"
               "echo '{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"s-1\"}'\n"
               "echo '{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"Opening it.\"},"
               "{\"type\":\"tool_use\",\"name\":\"Bash\",\"input\":{\"command\":\"omarchy agent computer launch --foreground firefox\"}}]}}'\n"
               "echo '{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"Firefox is open.\",\"session_id\":\"s-1\"}'\n");
        OnlyPath path(bin.path());
        QTemporaryDir dir;
        QSettings settings(dir.filePath("hark.conf"), QSettings::IniFormat);
        ClaudeAgent agent(&settings);
        QSignalSpy steps(&agent, &Agent::step);
        QSignalSpy narration(&agent, &Agent::narration);
        QSignalSpy replied(&agent, &Agent::replied);

        agent.send("open Firefox");
        QTRY_COMPARE(replied.size(), 1);
        QCOMPARE(replied.constFirst().at(0).toString(), QString("Firefox is open."));
        QCOMPARE(steps.size(), 1);
        QCOMPARE(steps.constFirst().at(0).toString(), QString("omarchy agent computer launch --foreground firefox"));
        // Words before a step are narration; the reply comes only as the reply.
        QCOMPARE(narration.size(), 1);
        QCOMPARE(narration.constFirst().at(0).toString(), QString("Opening it."));
        QCOMPARE(settings.value("session").toString(), QString("s-1"));
        QFile request(bin.filePath("request"));
        QVERIFY(request.open(QIODevice::ReadOnly));
        QCOMPARE(request.readAll().trimmed(), QByteArray("open Firefox"));

        agent.send("now the calendar");
        QTRY_COMPARE(replied.size(), 2);
        QFile args(bin.filePath("args"));
        QVERIFY(args.open(QIODevice::ReadOnly));
        const QStringList passed = QString::fromUtf8(args.readAll()).split('\n');
        QVERIFY(passed.contains("--resume"));
        QCOMPARE(passed.at(passed.indexOf("--resume") + 1), QString("s-1"));
        QVERIFY(passed.contains("Bash(omarchy agent computer:*)"));
        QCOMPARE(passed.at(passed.indexOf("--permission-mode") + 1), QString("auto"));
        // The quick default model, and subagents allowed.
        QCOMPARE(passed.at(passed.indexOf("--model") + 1), QString("sonnet"));
        QVERIFY(passed.contains("Agent"));

        agent.setModel("opus");
        agent.setModel("gpt"); // not one of Claude's: ignored
        QCOMPARE(agent.model(), QString("opus"));
        agent.send("and the mail");
        QTRY_COMPARE(replied.size(), 3);
        args.close();
        QVERIFY(args.open(QIODevice::ReadOnly));
        const QStringList again = QString::fromUtf8(args.readAll()).split('\n');
        QCOMPARE(again.at(again.indexOf("--model") + 1), QString("opus"));
        // The conversation carries on under the new model.
        QCOMPARE(again.at(again.indexOf("--resume") + 1), QString("s-1"));

        agent.reset();
        QVERIFY(!settings.contains("session"));
    }

    void claudeRepliesOnceASubagentReports() {
        QTemporaryDir bin;
        script(bin.filePath("omarchy-default-agent"), "echo claude\n");
        // A subagent in the background: its steps carry the call that started
        // it, and the run ends with three results, the last one empty.
        script(bin.filePath("claude"),
               "cat >/dev/null\n"
               "echo '{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"s-2\"}'\n"
               "echo '{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"tool_use\",\"id\":\"t1\",\"name\":\"Agent\","
               "\"input\":{\"description\":\"Model the bracket\",\"prompt\":\"...\"}}]}}'\n"
               "echo '{\"type\":\"assistant\",\"parent_tool_use_id\":\"t1\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"Starting.\"},"
               "{\"type\":\"tool_use\",\"name\":\"mcp__solidcraft__batch\",\"input\":{\"commands\":[{\"command\":\"solid.box\"}]}}]}}'\n"
               "echo '{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"It is working on it.\"}'\n"
               "echo '{\"type\":\"assistant\",\"parent_tool_use_id\":\"t1\",\"message\":{\"content\":[{\"type\":\"tool_use\",\"name\":\"SubagentHandback\",\"input\":{}}]}}'\n"
               "echo '{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"The bracket is done.\"}'\n"
               "echo '{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"\"}'\n");
        OnlyPath path(bin.path());
        QTemporaryDir dir;
        QSettings settings(dir.filePath("hark.conf"), QSettings::IniFormat);
        ClaudeAgent agent(&settings);
        QSignalSpy steps(&agent, &Agent::step);
        QSignalSpy narration(&agent, &Agent::narration);
        QSignalSpy replied(&agent, &Agent::replied);
        agent.send("model a bracket");
        QTRY_COMPARE(replied.size(), 1);
        QCOMPARE(replied.constFirst().at(0).toString(), QString("The bracket is done."));
        QCOMPARE(steps.size(), 2);
        QCOMPARE(steps.at(0).at(0).toString(), QString("Subagent: Model the bracket"));
        QCOMPARE(steps.at(1).at(0).toString(), QString::fromUtf8("\u21b3 Solidcraft: batch solid.box"));
        // What it said while the subagent worked; not the subagent's own words.
        QCOMPARE(narration.size(), 1);
        QCOMPARE(narration.constFirst().at(0).toString(), QString("It is working on it."));
    }

    void modelSwitchesByVoiceAndCommand() {
        QCOMPARE(Backend::modelAskedFor("use opus"), QString("opus"));
        QCOMPARE(Backend::modelAskedFor("switch to the haiku model"), QString("haiku"));
        QCOMPARE(Backend::modelAskedFor("gebruik sonnet"), QString("sonnet"));
        QCOMPARE(Backend::modelAskedFor("schakel over naar opus"), QString("opus"));
        QCOMPARE(Backend::modelAskedFor("use opus to model a bracket"), QString());
        QCOMPARE(Backend::modelAskedFor("open firefox"), QString());

        Harness h;
        QCOMPARE(h.backend.model(), QString("sonnet"));
        h.say("Hey Jarvis, use Opus.");
        QCOMPARE(h.agent.model(), QString("opus"));
        QVERIFY(h.agent.sent.isEmpty()); // for hark, not the agent
        QCOMPARE(h.speaker.said.constLast(), QString("Opus"));
        QCOMPARE(h.backend.conversation()->entries().constLast().note, int(Conversation::ModelChanged));

        Server server(&h.backend);
        QCOMPARE(server.command("model haiku"), QString("ok"));
        QCOMPARE(h.agent.model(), QString("haiku"));
        QVERIFY(server.command("model gpt").startsWith("error: unknown model"));
        QCOMPARE(server.state().value("model").toString(), QString("haiku"));
    }

    void repliesAreSpokenInTheirOwnLanguage() {
        QCOMPARE(guessLanguage("Ik heb de map met je downloads geopend.", "en"), QString("nl"));
        QCOMPARE(guessLanguage("I opened the folder with your downloads.", "nl"), QString("en"));
        QCOMPARE(guessLanguage("Jeg har åbnet mappen med dine downloads.", "en"), QString("da"));
        QCOMPARE(guessLanguage("OK.", "nl"), QString("nl"));

        Harness h;
        h.say("hey jarvis, antwoord voortaan in het Engels", "nl");
        emit h.agent.replied("Sure, I will answer in English now.");
        QCOMPARE(h.speaker.languages.constLast(), QString("en"));
    }

    void claudeDescribesStepsReadably() {
        auto tool = [](const char *json) { return ClaudeAgent::describe(QJsonDocument::fromJson(json).object()); };
        QCOMPARE(tool(R"({"name":"Bash","input":{"command":"hyprctl clients -j | jq .","description":"List open windows"}})"),
                 QString("List open windows"));
        QCOMPARE(tool(R"({"name":"Bash","input":{"command":"omarchy agent computer scroll 2 --foreground"}})"),
                 QString("omarchy agent computer scroll 2 --foreground"));
        QCOMPARE(tool(R"({"name":"mcp__solidcraft__batch","input":{"commands":[
                     {"command":"parameters.add"},{"command":"parameters.add"},{"command":"solid.box"},{"command":"parameters.add"}]}})"),
                 QString("Solidcraft: batch parameters.add ×3, solid.box"));
        QCOMPARE(tool(R"({"name":"mcp__solidcraft__find_commands","input":{"query":"fix lock constraint"}})"),
                 QString("Solidcraft: find_commands fix lock constraint"));
        QCOMPARE(tool(R"({"name":"mcp__solidcraft__inspect_design","input":{"measure":false}})"),
                 QString("Solidcraft: inspect_design"));
        QCOMPARE(tool(R"({"name":"Read","input":{"file_path":"/tmp/cliamp.jpg"}})"), QString("Read: cliamp.jpg"));
        QCOMPARE(tool(R"({"name":"Skill","input":{"skill":"omarchy-computer"}})"), QString("Skill: omarchy-computer"));
    }

    void claudeReportsAnotherDefaultAgentAndErrors() {
        QTemporaryDir bin;
        script(bin.filePath("omarchy-default-agent"), "echo codex\n");
        OnlyPath path(bin.path());
        QTemporaryDir dir;
        QSettings settings(dir.filePath("hark.conf"), QSettings::IniFormat);
        ClaudeAgent agent(&settings);
        QSignalSpy failed(&agent, &Agent::failed);
        agent.send("open Firefox");
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(failed.constFirst().at(0).toInt(), int(Agent::Unsupported));
        QCOMPARE(failed.constFirst().at(1).toString(), QString("codex"));

        script(bin.filePath("omarchy-default-agent"), "echo claude\n");
        script(bin.filePath("claude"), "read -r request\n"
                                       "echo '{\"type\":\"result\",\"subtype\":\"error_during_execution\",\"is_error\":true,\"result\":\"Rate limited\"}'\nexit 1\n");
        agent.send("open Firefox");
        QTRY_COMPARE(failed.size(), 2);
        QCOMPARE(failed.constLast().at(0).toInt(), int(Agent::Failed));
        QCOMPARE(failed.constLast().at(1).toString(), QString("Rate limited"));
    }

    void superwhisperTranscribesTheRecording() {
        QTemporaryDir bin;
        script(bin.filePath("omarchy-default-dictation"), "echo superwhisper\n");
        // Answers `read` with nothing at first, as while it is still working,
        // then with the session's text.
        script(bin.filePath("superwhisper"),
               "case \"$1\" in\n"
               "transcribe) [ -s \"$2\" ] && echo '{\"ok\":true,\"session_id\":7}' ;;\n"
               "read) if [ -e '" + bin.filePath("asked").toUtf8() + "' ]; then\n"
               "  echo '{\"session_id\":7,\"text\":\"Open mijn downloads.\",\"language\":\"nl\"}'\n"
               "else : > '" + bin.filePath("asked").toUtf8() + "'; echo null; fi ;;\n"
               "esac\n");
        OnlyPath path(bin.path());
        DictationTranscriber transcriber;
        QSignalSpy transcribed(&transcriber, &Transcriber::transcribed);
        transcriber.transcribe(QByteArray(3200, '\0'));
        QTRY_COMPARE(transcribed.size(), 1);
        QCOMPARE(transcribed.constFirst().at(0).toString(), QString("Open mijn downloads."));
        QCOMPARE(transcribed.constFirst().at(1).toString(), QString("nl"));
        // The recording of the person's voice is gone once it is written down.
        QVERIFY(!QFileInfo::exists(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/request.wav"));
    }

    void voxtypeTranscribesAndOthersAreUnsupported() {
        QTemporaryDir bin;
        script(bin.filePath("omarchy-default-dictation"), "echo voxtype\n");
        script(bin.filePath("voxtype"), "echo 'Loading audio file: \"x\"'\necho 'Audio format: 16000 Hz'\n"
                                        "echo 'Processing 100 samples...'\necho\necho 'Scroll down.'\n");
        OnlyPath path(bin.path());
        DictationTranscriber transcriber;
        QSignalSpy transcribed(&transcriber, &Transcriber::transcribed);
        QSignalSpy failed(&transcriber, &Transcriber::failed);
        transcriber.transcribe(QByteArray(3200, '\0'));
        QTRY_COMPARE(transcribed.size(), 1);
        QCOMPARE(transcribed.constFirst().at(0).toString(), QString("Scroll down."));

        script(bin.filePath("omarchy-default-dictation"), "echo hex\n");
        transcriber.transcribe(QByteArray(3200, '\0'));
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(failed.constFirst().at(0).toInt(), int(Transcriber::Unsupported));
        QCOMPARE(failed.constFirst().at(1).toString(), QString("hex"));
    }

    void wavHeaderDescribesTheSamples() {
        const QByteArray file = DictationTranscriber::wav(QByteArray(320, '\0'));
        QCOMPARE(file.size(), 44 + 320);
        QVERIFY(file.startsWith("RIFF"));
        QCOMPARE(file.mid(8, 8), QByteArray("WAVEfmt "));
        QCOMPARE(file.mid(36, 4), QByteArray("data"));
    }

    void speakerPicksAVoiceForTheLanguage() {
        QTemporaryDir voices;
        for (const QString voice : {"en/en_US/amy/low/en_US-amy-low.onnx", "en/en_US/lessac/medium/en_US-lessac-medium.onnx",
                                    "en/en_GB/alba/medium/en_GB-alba-medium.onnx", "nl/nl_NL/mls/medium/nl_NL-mls-medium.onnx",
                                    "nl/nl_BE/nathalie/medium/nl_BE-nathalie-medium.onnx"}) {
            QVERIFY(QDir(voices.path()).mkpath(QFileInfo(voice).path()));
            QVERIFY(write(voices.filePath(voice), "x"));
        }
        PiperSpeaker speaker(voices.path());
        QVERIFY(speaker.voiceFor("en").endsWith("en_US-lessac-medium.onnx"));
        QVERIFY(speaker.voiceFor("en-GB").endsWith("en_GB-alba-medium.onnx"));
        QVERIFY(speaker.voiceFor("nl").endsWith("nl_NL-mls-medium.onnx"));
        QVERIFY(speaker.voiceFor("nl-BE").endsWith("nl_BE-nathalie-medium.onnx"));
        QVERIFY(speaker.voiceFor("da").isEmpty());
    }

    void speakerMovesPastAVoiceThatCrashes() {
        QTemporaryDir voices, bin;
        for (const QString voice : {"nl/nl_NL/alex/medium/nl_NL-alex-medium.onnx", "nl/nl_NL/mls/medium/nl_NL-mls-medium.onnx"}) {
            QVERIFY(QDir(voices.path()).mkpath(QFileInfo(voice).path()));
            QVERIFY(write(voices.filePath(voice), "x"));
        }
        // Fails with the alex voice, as Piper aborts on a sound it lacks (with
        // abort's exit code, not a real abort, which would leave a core dump
        // the desktop reports as a crash), and notes which voice spoke otherwise.
        script(bin.filePath("piper-tts"), "case \"$2\" in *alex*) exit 134 ;; esac\n"
                                          "read -r line; echo \"$2\" > '" + bin.filePath("used").toUtf8() + "'\n");
        script(bin.filePath("pw-play"), "while read -r line; do :; done\n");
        OnlyPath path(bin.path());
        QSettings settings(bin.filePath("hark.conf"), QSettings::IniFormat);
        PiperSpeaker speaker(voices.path(), &settings);
        QVERIFY(speaker.voiceFor("nl").endsWith("nl_NL-alex-medium.onnx"));
        QSignalSpy finished(&speaker, &Speaker::finished);
        QSignalSpy failed(&speaker, &Speaker::failed);
        speaker.say("Je downloads staan open.", "nl");
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(failed.isEmpty());
        QFile used(bin.filePath("used"));
        QVERIFY(used.open(QIODevice::ReadOnly));
        QVERIFY(used.readAll().trimmed().endsWith("nl_NL-mls-medium.onnx"));
        QVERIFY(speaker.voiceFor("nl").endsWith("nl_NL-mls-medium.onnx"));
        // A later run doesn't try the broken voice again.
        PiperSpeaker later(voices.path(), &settings);
        QVERIFY(later.voiceFor("nl").endsWith("nl_NL-mls-medium.onnx"));
    }

    void speakerSaysPlainWords() {
        QCOMPARE(PiperSpeaker::spoken("**Done.** I opened [your downloads](file:///home/x/Downloads)."),
                 QString("Done. I opened your downloads."));
        QCOMPARE(PiperSpeaker::spoken("- one\n- two `code`"), QString("one two code"));
        QCOMPARE(PiperSpeaker::spoken("See https://example.com for more."), QString("See for more."));
    }


    void wakeWordHearsThePhrase() {
        WakeWord wake;
        QString error;
        QVERIFY2(wake.load(testModels(), testModels() + "/hey_jarvis_v0.1.onnx", &error), qPrintable(error));
        for (const QString clip : {"hey-jarvis-1.wav", "hey-jarvis-2.wav", "hey-jarvis-3.wav"}) {
            wake.reset();
            const float score = wakeScore(wake, readWav(clip));
            QVERIFY2(score > 0.5f, qPrintable(clip + ": " + QString::number(score)));
        }
    }

    void wakeWordIgnoresOtherSpeech() {
        WakeWord wake;
        QString error;
        QVERIFY2(wake.load(testModels(), testModels() + "/hey_jarvis_v0.1.onnx", &error), qPrintable(error));
        for (const QString clip : {"request.wav", "not-the-wake-word.wav"}) {
            wake.reset();
            const float score = wakeScore(wake, readWav(clip));
            QVERIFY2(score < 0.2f, qPrintable(clip + ": " + QString::number(score)));
        }
    }

    void wakeWordSaysWhichModelIsMissing() {
        QTemporaryDir dir;
        WakeWord wake;
        QString error;
        QVERIFY(!wake.load(dir.path(), dir.filePath("hey_jarvis_v0.1.onnx"), &error));
        QCOMPARE(error, QString("melspectrogram.onnx"));
        QVERIFY(!wake.loaded());
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/main.cpp")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void serverTakesCommands() {
        Harness h;
        Server server(&h.backend);
        QCOMPARE(server.command("talk"), QString("ok"));
        QCOMPARE(h.lastMode(), int(Listener::Capture));
        QCOMPARE(server.command("stop"), QString("ok"));
        QCOMPARE(h.lastMode(), int(Listener::Wake));
        QCOMPARE(server.command("mute"), QString("ok"));
        QVERIFY(h.backend.muted());
        QCOMPARE(server.command("speak"), QString("ok"));
        QVERIFY(!h.backend.speak());
        QSignalSpy quit(&server, &Server::quitRequested);
        QCOMPARE(server.command("quit"), QString("ok"));
        QCOMPARE(quit.size(), 1);
        QVERIFY(server.command("rm -rf /").startsWith("error: unknown command"));
    }

    void serverDescribesTheState() {
        Harness h;
        Server server(&h.backend);
        h.say("open Firefox");
        emit h.agent.step("omarchy agent computer launch --foreground firefox");
        QJsonObject state = server.state();
        QCOMPARE(state.value("state").toString(), QString("working"));
        QCOMPARE(state.value("wakePhrase").toString(), QString("Hey Jarvis"));
        QCOMPARE(state.value("problem").toString(), QString());
        const QJsonArray entries = state.value("entries").toArray();
        QCOMPARE(entries.size(), 2);
        QCOMPARE(entries.at(0).toObject().value("kind").toString(), QString("you"));
        QCOMPARE(entries.at(1).toObject().value("kind").toString(), QString("step"));
        h.backend.stop();
        state = server.state();
        QCOMPARE(state.value("entries").toArray().last().toObject().value("note").toString(), QString("stopped"));
        emit h.transcriber.failed(Transcriber::Unsupported, "hex");
        QCOMPARE(server.state().value("problem").toString(), QString("dictationUnsupported"));
        // The widget shows only the latest entries.
        for (int i = 0; i < 30; ++i)
            h.backend.conversation()->add(Conversation::Step, QString::number(i));
        QCOMPARE(server.state().value("entries").toArray().size(), 20);
    }

    void serverPushesChangesToSubscribers() {
        Harness h;
        QTemporaryDir dir;
        Server server(&h.backend);
        QString error;
        QVERIFY2(server.listen(dir.filePath("hark.sock"), &error), qPrintable(error));
        // Only this user can reach the socket that drives the desktop.
        QCOMPARE(QFileInfo(dir.filePath("hark.sock")).permissions() & (QFile::ReadOther | QFile::WriteOther | QFile::ReadGroup | QFile::WriteGroup),
                 QFile::Permissions());

        QLocalSocket client;
        client.connectToServer(dir.filePath("hark.sock"));
        QVERIFY(client.waitForConnected(1000));
        client.write("subscribe\n");
        QTRY_VERIFY(client.canReadLine());
        QCOMPARE(QJsonDocument::fromJson(client.readLine()).object().value("state").toString(), QString("waiting"));

        client.write("talk\n");
        QTRY_VERIFY(client.canReadLine());
        QStringList lines;
        QTRY_VERIFY([&] {
            while (client.canReadLine())
                lines << QString::fromUtf8(client.readLine()).trimmed();
            return lines.contains("ok") && std::any_of(lines.begin(), lines.end(), [](const QString &l) {
                return QJsonDocument::fromJson(l.toUtf8()).object().value("state").toString() == "hearing";
            });
        }());

        // A second hark finds the first and steps aside.
        Harness other;
        Server second(&other.backend);
        QVERIFY(!second.listen(dir.filePath("hark.sock"), &error));
        QCOMPARE(error, QString("Hark is already running."));
    }

    void lockingClosesTheMicrophone() {
        Harness h;
        h.say("open Firefox");
        h.backend.setLocked(true);
        QCOMPARE(h.agent.cancels, 1);
        QCOMPARE(h.lastMode(), int(Listener::Off));
        QCOMPARE(h.backend.state(), Backend::Muted);
        // Nothing opens it while locked, not even talk.
        h.backend.talk();
        QCOMPARE(h.lastMode(), int(Listener::Off));
        h.backend.setLocked(false);
        QCOMPARE(h.lastMode(), int(Listener::Wake));
        QCOMPARE(h.backend.state(), Backend::Waiting);
    }

    void hudFollowsHark() {
        QTemporaryDir bin;
        script(bin.filePath("omarchy-shell"), "printf '%s\\n' \"$*\" >> '" + bin.filePath("calls").toUtf8() + "'\n");
        Harness h;
        Hud hud(&h.backend, {bin.filePath("omarchy-shell"), "-q", "voice"});
        auto calls = [&] {
            QFile file(bin.filePath("calls"));
            return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts) : QStringList();
        };

        h.backend.onWoke();
        QCOMPARE(hud.payload().value("phase").toString(), QString("listening"));
        QTRY_COMPARE(calls().size(), 1);
        QVERIFY(calls().constLast().startsWith("-q voice update "));
        h.backend.onCaptured(QByteArray(3200, '\0'));
        QCOMPARE(hud.payload().value("phase").toString(), QString("thinking"));
        emit h.transcriber.transcribed("model a bracket", "en");
        // While the agent works: the request, the step count, and the latest
        // steps, in the HUD's box at the bottom.
        QCOMPARE(hud.payload().value("phase").toString(), QString("thinking"));
        QVERIFY(hud.payload().value("text_reply").toBool());
        emit h.agent.narration("I'll start with the base plate.");
        for (int i = 1; i <= 6; ++i)
            emit h.agent.step(QString("Solidcraft: batch solid.box ×%1").arg(i));
        const QStringList box = hud.payload().value("assistant_text").toString().split('\n');
        QCOMPARE(box.value(0), QString("model a bracket"));
        QCOMPARE(box.value(1), QString("6 steps"));
        // The latest five, oldest first; the narration has scrolled away.
        QCOMPARE(box.size(), 2 + 5);
        QCOMPARE(box.constLast(), QString("›  Solidcraft: batch solid.box ×6"));
        QTRY_VERIFY(calls().constLast().contains("6 steps"));
        h.backend.stop();
        h.say("open Firefox");
        // A new request starts the count over.
        QCOMPARE(hud.payload().value("assistant_text").toString(), QString("open Firefox"));
        emit h.agent.replied("Firefox is open.");
        QCOMPARE(hud.payload().value("phase").toString(), QString("speaking"));
        QCOMPARE(hud.payload().value("assistant_text").toString(), QString("Firefox is open."));
        QCOMPARE(hud.payload().value("user_text").toString(), QString("open Firefox"));
        QTRY_VERIFY(calls().constLast().contains("\"speaking\""));
        emit h.speaker.finished();
        QTRY_VERIFY(calls().constLast() == "-q voice close");
    }
};

QTEST_MAIN(HarkTests)
#include "hark_tests.moc"
