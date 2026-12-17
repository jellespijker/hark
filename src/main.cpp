// hark — control the desktop by voice: say the wake word, say what you want,
// and Omarchy's default agent does it on your screen and answers aloud.

#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include "agent.h"
#include "backend.h"
#include "listener.h"
#include "speaker.h"
#include "transcriber.h"
#include "theme.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    QGuiApplication app(argc, argv);
    app.setApplicationName("hark");
    // Settings in ~/.config/hark/hark.conf.
    app.setOrganizationName("hark");
    app.setApplicationVersion("0.1.0");

    // Matches the window to hark.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName("hark");
    app.setWindowIcon(QIcon::fromTheme("hark", QIcon(":/hark.svg")));

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;

    QSettings settings;
    DictationTranscriber transcriber;
    ClaudeAgent agent(&settings);
    PiperSpeaker speaker;
    const QString models = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/hark/models";
    Backend backend(&settings, &transcriber, &agent, &speaker, models);
    backend.setLanguage(translator.language());
    QObject::connect(&translator, &Translator::changed, &backend,
                     [&] { backend.setLanguage(translator.language()); });

    // The microphone and the wake word run on a thread of their own, so the
    // models never hold up the window, and the window never drops audio.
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

    Backend::registerQmlTypes();
    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    // A look at the window never opens the microphone.
    if (qEnvironmentVariableIsEmpty("OMARCHY_LOOK_SCREENSHOT"))
        backend.start();

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit.
    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); !shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    const int result = app.exec();
    // Close the microphone before the backend it reports to goes away.
    QMetaObject::invokeMethod(listener, "setMode", Qt::BlockingQueuedConnection, Q_ARG(int, Listener::Off), Q_ARG(int, 0));
    audio.quit();
    audio.wait();
    return result;
}
