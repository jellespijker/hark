// hark — control the desktop by voice: say the wake word, say what you want,
// and Omarchy's default agent does it on your screen and answers aloud.
//
// `hark` runs it in the background, with no window: its bar widget shows what
// it is doing, and Omarchy's Voice HUD shows it while you talk. `hark talk`,
// `hark stop` and the rest send it one command.

#include <QCoreApplication>
#include <QGuiApplication>
#include <QJsonObject>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTextStream>
#include <QThread>

#include <cstdio>

#include "agent.h"
#include "backend.h"
#include "hud.h"
#include "listener.h"
#include "server.h"
#include "speaker.h"
#include "transcriber.h"
#include "translator.h"

namespace {

const char *Version = "0.2.0";

const QStringList Commands{"talk", "stop", "mute", "speak", "new", "model", "wake-word", "download", "retry", "status", "quit"};

void usage(FILE *out) {
    std::fputs("Usage: hark [command]\n"
               "\n"
               "Control the desktop by voice: say the wake word, say what you want, and\n"
               "Omarchy's default agent does it on your screen and answers aloud.\n"
               "\n"
               "With no command, hark starts listening in the background; its bar widget\n"
               "shows what it is doing. The commands drive the running hark:\n"
               "\n"
               "  talk        Listen for a request now, without the wake word\n"
               "  stop        Stop listening, the agent, and speech\n"
               "  mute        Turn the microphone off or on\n"
               "  speak       Read replies aloud, or not\n"
               "  new         Start a new conversation\n"
               "  model [M]   Print the agent's model, or switch it: haiku, sonnet (the\n"
               "              default), opus or fable\n"
               "  wake-word   Change the wake word\n"
               "  download    Download the wake word model\n"
               "  retry       Open the microphone again after it stopped\n"
               "  status      Print the state as JSON\n"
               "  quit        Stop hark\n",
               out);
}

// Sends one command to the running hark and prints its answer.
int send(const QString &command) {
    QLocalSocket socket;
    socket.connectToServer(Server::defaultPath());
    if (!socket.waitForConnected(1000)) {
        std::fputs("Hark isn't running. Start it with `hark`.\n", stderr);
        return 1;
    }
    const bool asking = command == "status" || command == "model";
    socket.write((asking ? QStringLiteral("state") : command).toUtf8() + '\n');
    socket.flush();
    while (!socket.canReadLine()) {
        if (!socket.waitForReadyRead(3000)) {
            std::fputs("Hark didn't answer.\n", stderr);
            return 1;
        }
    }
    const QByteArray reply = socket.readLine().trimmed();
    if (reply.startsWith("error:")) {
        std::fprintf(stderr, "%s\n", reply.constData());
        return 1;
    }
    if (command == "status")
        std::printf("%s\n", reply.constData());
    if (command == "model")
        std::printf("%s\n", qPrintable(QJsonDocument::fromJson(reply).object().value("model").toString()));
    return 0;
}

int run(int argc, char *argv[]) {
    // hark draws nothing; Qt still needs a platform for the translator's
    // layout direction, and offscreen needs no display.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    app.setApplicationName("hark");
    app.setOrganizationName("hark");
    app.setApplicationVersion(Version);
    app.setDesktopFileName("hark");

    Translator translator;
    app.installTranslator(&translator);

    QSettings settings;
    DictationTranscriber transcriber;
    ClaudeAgent agent(&settings);
    PiperSpeaker speaker(QStringLiteral("/usr/share/piper-voices"), &settings);
    const QString models = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/hark/models";
    Backend backend(&settings, &transcriber, &agent, &speaker, models);
    backend.setLanguage(translator.language());
    QObject::connect(&translator, &Translator::changed, &backend,
                     [&] { backend.setLanguage(translator.language()); });

    Server server(&backend);
    QString error;
    if (!server.listen(Server::defaultPath(), &error)) {
        std::fprintf(stderr, "%s\n", qPrintable(error));
        // A second start is not an error: hark is running, as asked.
        return error.startsWith("Hark is already running") ? 0 : 1;
    }
    QObject::connect(&server, &Server::quitRequested, &app, &QCoreApplication::quit, Qt::QueuedConnection);
    Hud hud(&backend);

    // The microphone and the wake word run on a thread of their own, so the
    // models never hold up the rest, and nothing else ever drops audio.
    QThread audio;
    audio.setObjectName("audio");
    auto *listener = new Listener;
    listener->moveToThread(&audio);
    QObject::connect(&audio, &QThread::finished, listener, &QObject::deleteLater);
    QObject::connect(&backend, &Backend::listenerModeRequested, listener, &Listener::setMode);
    QObject::connect(&backend, &Backend::wakeWordRequested, listener, &Listener::loadWakeWord);
    QObject::connect(listener, &Listener::wakeWordLoaded, &backend, &Backend::onWakeWordLoaded);
    QObject::connect(listener, &Listener::woke, &backend, &Backend::onWoke);
    QObject::connect(listener, &Listener::level, &backend, &Backend::onLevel);
    QObject::connect(listener, &Listener::captured, &backend, &Backend::onCaptured);
    QObject::connect(listener, &Listener::nothingHeard, &backend, &Backend::onNothingHeard);
    QObject::connect(listener, &Listener::microphoneFailed, &backend, &Backend::onMicrophoneFailed);
    audio.start();
    backend.start();

    const int result = app.exec();
    // Close the microphone and the HUD before what they report to goes away.
    backend.stop();
    QProcess::execute("omarchy-shell", {"-q", "voice", "close"});
    QMetaObject::invokeMethod(listener, "setMode", Qt::BlockingQueuedConnection, Q_ARG(int, Listener::Off), Q_ARG(int, 0));
    audio.quit();
    audio.wait();
    return result;
}

} // namespace

int main(int argc, char *argv[]) {
    const QString first = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString();
    if (first == "--help" || first == "-h" || first == "help") {
        usage(stdout);
        return 0;
    }
    if (first == "--version") {
        std::printf("hark %s\n", Version);
        return 0;
    }
    if (first.isEmpty() || first == "run")
        return run(argc, argv);
    if (first == "model" && argc == 3) {
        QCoreApplication app(argc, argv);
        return send("model " + QString::fromLocal8Bit(argv[2]));
    }
    if (!Commands.contains(first) || argc > 2) {
        usage(stderr);
        return 2;
    }
    QCoreApplication app(argc, argv);
    return send(first);
}
