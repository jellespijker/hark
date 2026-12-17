#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "theme.h"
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

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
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
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        Backend::registerQmlTypes();
    }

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
        QSignalSpy replied(&agent, &Agent::replied);

        agent.send("open Firefox");
        QTRY_COMPARE(replied.size(), 1);
        QCOMPARE(replied.constFirst().at(0).toString(), QString("Firefox is open."));
        QCOMPARE(steps.size(), 1);
        QCOMPARE(steps.constFirst().at(0).toString(), QString("omarchy agent computer launch --foreground firefox"));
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

        agent.reset();
        QVERIFY(!settings.contains("session"));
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
        // Aborts with the alex voice, as Piper does on a sound it lacks, and
        // notes which voice spoke otherwise.
        script(bin.filePath("piper-tts"), "case \"$2\" in *alex*) kill -ABRT $$ ;; esac\n"
                                          "read -r line; echo \"$2\" > '" + bin.filePath("used").toUtf8() + "'\n");
        script(bin.filePath("pw-play"), "while read -r line; do :; done\n");
        OnlyPath path(bin.path());
        PiperSpeaker speaker(voices.path());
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

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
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
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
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

    void windowShowsWhatHarkIsDoing() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Harness h;

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &h.backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *headline = item(window->contentItem(), "headline");
        QVERIFY(headline);
        QCOMPARE(headline->property("text").toString(), QString("Say “Hey Jarvis”"));

        // Space listens without the wake word; Escape stops listening.
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(h.lastMode(), int(Listener::Capture));
        QCOMPARE(headline->property("text").toString(), QString("Listening…"));
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(h.lastMode(), int(Listener::Wake));

        h.say("open Firefox");
        QCOMPARE(headline->property("text").toString(), QString("Working on it…"));
        emit h.agent.step("omarchy agent computer launch --foreground firefox");
        emit h.agent.replied("Firefox is open.");
        auto *log = item(window->contentItem(), "log");
        // The Escape above left a note that it stopped.
        QTRY_COMPARE(log->property("count").toInt(), 4);
        QCOMPARE(headline->property("text").toString(), QString("Speaking…"));
        emit h.speaker.finished();

        QTest::keyClick(window, Qt::Key_M);
        QCOMPARE(headline->property("text").toString(), QString("The microphone is off"));
        QTest::keyClick(window, Qt::Key_M);

        // A problem shows with its fix.
        h.backend.onWakeWordLoaded(false, "hey_jarvis_v0.1.onnx");
        auto *problem = item(window->contentItem(), "problem");
        QVERIFY(problem->isVisible());
        QCOMPARE(headline->property("text").toString(), QString("The wake word isn't ready"));

        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        // Quitting while the agent works asks first.
        h.say("open the calendar");
        auto *quitAsk = window->findChild<QObject *>("quitAsk");
        QTest::keyClick(window, Qt::Key_Q);
        QTRY_VERIFY(quitAsk->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!quitAsk->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(HarkTests)
#include "hark_tests.moc"
