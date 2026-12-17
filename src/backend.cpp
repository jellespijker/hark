#include "backend.h"
#include "language.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <utility>

#include "listener.h"

namespace {

// Where the models come from: openWakeWord's own release. Tests point this
// at a local folder.
QString modelSource() {
    const QString url = qEnvironmentVariable("HARK_MODEL_URL");
    return url.isEmpty() ? QStringLiteral("https://github.com/dscripka/openWakeWord/releases/download/v0.5.1") : url;
}

// Lower case, with punctuation turned into spaces, for comparing phrases.
QString normalized(const QString &text) {
    static const QRegularExpression punctuation("[\\p{P}\\p{S}]+");
    return QString(text).replace(punctuation, " ").toLower().simplified();
}

} // namespace

const QList<Backend::WakeWordModel> &Backend::wakeWords() {
    // The phrases openWakeWord publishes models for. They are names, so they
    // are said the same in every language.
    static const QList<WakeWordModel> words{
        {"hey_jarvis", "hey_jarvis_v0.1.onnx", "Hey Jarvis"},
        {"hey_mycroft", "hey_mycroft_v0.1.onnx", "Hey Mycroft"},
        {"alexa", "alexa_v0.1.onnx", "Alexa"},
    };
    return words;
}

Backend::Backend(QSettings *settings, Transcriber *transcriber, Agent *agent, Speaker *speaker,
                 const QString &models, QObject *parent)
    : QObject(parent), m_settings(settings), m_transcriber(transcriber), m_agent(agent), m_speaker(speaker),
      m_models(models), m_speak(settings->value("speak", true).toBool()) {
    connect(m_transcriber, &Transcriber::transcribed, this, &Backend::heard);
    connect(m_transcriber, &Transcriber::failed, this, [this](int failure, const QString &detail) {
        m_transcribing = false;
        if (failure == Transcriber::Unsupported)
            setProblem(DictationUnsupported, detail);
        else
            m_conversation.add(Conversation::Note, detail, Conversation::TranscriptionFailed);
        update();
    });
    connect(m_agent, &Agent::step, this, [this](const QString &text) { m_conversation.add(Conversation::Step, text); });
    connect(m_agent, &Agent::narration, this,
            [this](const QString &text) { m_conversation.add(Conversation::Narration, text); });
    connect(m_agent, &Agent::replied, this, &Backend::replied);
    connect(m_agent, &Agent::failed, this, [this](int failure, const QString &detail) {
        m_working = false;
        m_queue.clear();
        if (failure == Agent::Unsupported)
            setProblem(AgentUnsupported, detail);
        else if (failure == Agent::Missing)
            setProblem(AgentMissing, detail);
        else
            m_conversation.add(Conversation::Note, detail, Conversation::AgentFailed);
        update();
    });
    connect(m_speaker, &Speaker::finished, this, [this] {
        m_speaking = false;
        update();
        // A reply that asked something waits for the answer, without the
        // wake word: the person was just asked.
        if (m_followUp) {
            m_followUp = false;
            listen(Listener::Capture, FollowUpMs);
        }
    });
    connect(m_speaker, &Speaker::failed, this, [this](const QString &detail) {
        m_speaking = false;
        m_conversation.add(Conversation::Note, detail, Conversation::SpeechFailed);
        update();
        if (m_followUp) {
            m_followUp = false;
            listen(Listener::Capture, FollowUpMs);
        }
    });
}

const Backend::WakeWordModel &Backend::wakeWord() const {
    const QString id = m_settings->value("wakeWord").toString();
    for (const auto &word : wakeWords())
        if (word.id == id)
            return word;
    return wakeWords().constFirst();
}

QStringList Backend::missingModels() const {
    QStringList missing;
    for (const QString &file : {QStringLiteral("melspectrogram.onnx"), QStringLiteral("embedding_model.onnx"), wakeWord().file})
        if (!QFileInfo(QDir(m_models).filePath(file)).size())
            missing << file;
    return missing;
}

Backend::State Backend::state() const {
    return m_state;
}

void Backend::update() {
    State next = Waiting;
    if (m_downloading)
        next = Downloading;
    else if (m_hearing)
        next = Hearing;
    else if (m_transcribing)
        next = Transcribing;
    else if (m_speaking)
        next = Speaking;
    else if (m_working)
        next = Working;
    else if (m_muted || m_locked)
        next = Muted;
    else if (!m_wakeReady)
        next = NoWakeWord;
    // `working` and `queued` live on the same signal, and change without the
    // headline changing, so this always tells.
    m_state = next;
    emit stateChanged();
}

void Backend::setProblem(Problem problem, const QString &detail) {
    if (m_problem == problem && m_problemDetail == detail)
        return;
    m_problem = problem;
    m_problemDetail = detail;
    emit problemChanged();
}

void Backend::listen(int mode, int startTimeoutMs) {
    if (mode == Listener::Capture) {
        m_hearing = true;
        if (m_muted) {
            m_muted = false;
        }
    } else {
        m_hearing = false;
    }
    if (m_muted || m_locked) {
        mode = Listener::Off;
        m_hearing = false;
    }
    // Without the wake word, the microphone stays closed between requests.
    if (mode == Listener::Wake && !m_wakeReady)
        mode = Listener::Off;
    emit listenerModeRequested(mode, startTimeoutMs);
    update();
}

void Backend::start() {
    const QStringList missing = missingModels();
    if (!missing.isEmpty()) {
        m_wakeReady = false;
        setProblem(ModelsMissing, missing.join(", "));
        listen(Listener::Off);
        return;
    }
    emit wakeWordRequested(m_models, QDir(m_models).filePath(wakeWord().file));
}

void Backend::onWakeWordLoaded(bool ok, const QString &problem) {
    m_wakeReady = ok;
    if (ok) {
        if (m_problem == ModelsMissing || m_problem == DownloadFailed || m_problem == MicrophoneFailed)
            setProblem(None);
        if (!m_hearing)
            listen(Listener::Wake);
    } else {
        setProblem(ModelsMissing, problem);
        update();
    }
}

void Backend::onWoke() {
    // The wake word interrupts a reply being read out.
    if (m_speaking) {
        m_speaker->stop();
        m_speaking = false;
    }
    m_followUp = false;
    m_fromWake = true;
    // The Listener is already capturing; only the window needs telling.
    m_hearing = true;
    update();
}

void Backend::onLevel(double level) {
    m_level = level;
    emit levelChanged();
}

void Backend::onCaptured(const QByteArray &pcm) {
    m_hearing = false;
    m_transcribing = true;
    update();
    m_transcriber->transcribe(pcm);
}

void Backend::onNothingHeard() {
    m_hearing = false;
    // Said, so a person who spoke too softly knows to try again.
    m_conversation.add(Conversation::Note, {}, Conversation::NothingHeard);
    update();
}

void Backend::onMicrophoneFailed(const QString &detail) {
    m_hearing = false;
    setProblem(MicrophoneFailed, detail);
    update();
}

QString Backend::request(const QString &heard) const {
    QString text = heard.trimmed();
    // The wake word's end may be heard again at the start of the request,
    // whole ("Hey Jarvis, open…") or in part ("Jarvis, open…").
    QStringList words = wakeWord().phrase.split(' ');
    for (QString &word : words)
        word = QRegularExpression::escape(word);
    for (qsizetype from = 0; from < words.size(); ++from) {
        QString phrase = words.mid(from).join("\\W+");
        // The last word may follow a greeting the model also accepts, as
        // "Hé Jarvis" or "Hoi Jarvis" in Dutch.
        if (from > 0 && from == words.size() - 1)
            phrase = "(?:\\w+\\W+)?" + phrase;
        const QRegularExpression leading("^\\W*" + phrase + "\\b[\\s\\p{P}]*", QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        const auto match = leading.match(text);
        if (match.hasMatch()) {
            text = text.mid(match.capturedLength());
            break;
        }
    }
    return text.trimmed();
}

void Backend::heard(const QString &transcript, const QString &language) {
    m_transcribing = false;
    // Replies are spoken in the language the request was, when the dictation
    // backend says which: a Dutch question gets a Dutch voice in an English
    // desktop.
    m_spokenLanguage = language == "auto" ? QString() : language;
    const QString text = request(transcript);
    const bool fromWake = std::exchange(m_fromWake, false);
    // Only the wake word, then a pause to think: listen for the rest.
    if (text.isEmpty() && fromWake) {
        listen(Listener::Capture, TalkMs);
        return;
    }
    if (text.isEmpty()) {
        m_conversation.add(Conversation::Note, {}, Conversation::NothingHeard);
        update();
        return;
    }
    m_lastHeard = text;
    emit lastHeardChanged();

    // A few words are for hark itself, so stopping never waits on the agent.
    const QString said = normalized(text);
    // English and Dutch always, whatever the desktop's language, and the
    // desktop's own words through the catalog.
    const QStringList stops{"stop", "cancel", "never mind", "nevermind", "stop it", "be quiet",
                            "stoppen", "annuleer", "annuleren", "laat maar", "hou op", "wees stil",
                            normalized(tr("stop")), normalized(tr("cancel")), normalized(tr("never mind"))};
    const QStringList restarts{"new conversation", "start over", "start a new conversation",
                               "nieuw gesprek", "opnieuw beginnen", "begin opnieuw",
                               normalized(tr("new conversation")), normalized(tr("start over"))};
    if (stops.contains(said)) {
        m_conversation.add(Conversation::You, text);
        stop();
        return;
    }
    if (restarts.contains(said)) {
        newConversation();
        return;
    }
    if (const QString model = modelAskedFor(said); !model.isEmpty()) {
        m_conversation.add(Conversation::You, text);
        setModel(model);
        // Said back by name, which reads the same in every language.
        if (m_speak) {
            m_speaking = true;
            m_speaker->say(model.left(1).toUpper() + model.mid(1), m_spokenLanguage.isEmpty() ? m_language : m_spokenLanguage);
        }
        update();
        return;
    }

    m_conversation.add(Conversation::You, text);
    m_queue << text;
    if (m_working)
        m_conversation.add(Conversation::Note, {}, Conversation::Queued);
    sendNext();
    update();
}

QString Backend::model() const {
    return m_agent->model();
}

bool Backend::setModel(const QString &model) {
    const QString name = model.trimmed().toLower();
    if (!Agent::models().contains(name))
        return false;
    if (name != m_agent->model()) {
        m_agent->setModel(name);
        m_conversation.add(Conversation::Note, name, Conversation::ModelChanged);
        emit modelChanged();
    }
    return true;
}

QString Backend::modelAskedFor(const QString &request) {
    // Short on purpose: "use opus to model a bracket" is a request for the
    // agent, not a switch. English and Dutch, as the other words hark knows.
    static const QRegularExpression ask(
        QStringLiteral("^(?:please |alsjeblieft |graag )?"
                       "(?:use|switch to|change to|change the model to|switch the model to|go to|"
                       "gebruik|schakel naar|schakel over naar|wissel naar|ga naar|neem)"
                       " (?:the |het |de )?(?:model )?(haiku|sonnet|opus|fable)(?: model)?(?: please| alsjeblieft)?$"));
    const QRegularExpressionMatch match = ask.match(request);
    return match.hasMatch() ? match.captured(1) : QString();
}

void Backend::sendNext() {
    if (m_working || m_queue.isEmpty())
        return;
    m_working = true;
    const QString next = m_queue.takeFirst();
    emit requestStarted(next);
    m_agent->send(next);
    update();
}

void Backend::replied(const QString &text) {
    m_working = false;
    m_conversation.add(Conversation::Reply, text);
    const bool question = text.trimmed().endsWith('?') && m_queue.isEmpty();
    if (m_speak && !text.trimmed().isEmpty()) {
        m_speaking = true;
        m_followUp = question;
        // The reply's own words decide its voice, so an answer in English to
        // a Dutch question, or a switch of language mid-conversation, is
        // spoken right; the request's language when the words don't tell.
        m_speaker->say(text, guessLanguage(text, m_spokenLanguage.isEmpty() ? m_language : m_spokenLanguage));
    } else if (question) {
        listen(Listener::Capture, FollowUpMs);
    }
    sendNext();
    update();
}

void Backend::talk() {
    m_fromWake = false;
    if (m_speaking) {
        m_speaker->stop();
        m_speaking = false;
    }
    m_followUp = false;
    listen(Listener::Capture, TalkMs);
}

void Backend::stop() {
    const bool any = m_hearing || m_transcribing || m_working || m_speaking || !m_queue.isEmpty();
    if (m_hearing)
        listen(Listener::Wake);
    if (m_transcribing)
        m_transcriber->cancel();
    if (m_working)
        m_agent->cancel();
    if (m_speaking)
        m_speaker->stop();
    m_transcribing = m_working = m_speaking = m_followUp = false;
    m_queue.clear();
    if (any)
        m_conversation.add(Conversation::Note, {}, Conversation::Stopped);
    update();
}

void Backend::setLocked(bool locked) {
    if (m_locked == locked)
        return;
    m_locked = locked;
    if (locked)
        stop();
    listen(Listener::Wake);
}

void Backend::toggleMute() {
    m_muted = !m_muted;
    if (m_muted)
        m_hearing = false;
    listen(m_muted ? Listener::Off : Listener::Wake);
}

void Backend::toggleSpeak() {
    m_speak = !m_speak;
    m_settings->setValue("speak", m_speak);
    if (!m_speak && m_speaking) {
        m_speaker->stop();
        m_speaking = false;
        update();
    }
    emit speakChanged();
}

void Backend::newConversation() {
    stop();
    m_agent->reset();
    m_conversation.clear();
    m_conversation.add(Conversation::Note, {}, Conversation::NewConversation);
}

void Backend::nextWakeWord() {
    const auto &words = wakeWords();
    qsizetype at = 0;
    while (at < words.size() && words[at].id != wakeWord().id)
        ++at;
    m_settings->setValue("wakeWord", words[(at + 1) % words.size()].id);
    emit wakeWordChanged();
    m_wakeReady = false;
    start();
}

void Backend::downloadModels() {
    if (m_downloading)
        return;
    const QStringList missing = missingModels();
    if (missing.isEmpty()) {
        start();
        return;
    }
    QDir().mkpath(m_models);
    m_downloading = true;
    update();
    downloadNext(missing);
}

void Backend::downloadNext(QStringList files) {
    if (files.isEmpty()) {
        m_downloading = false;
        update();
        start();
        return;
    }
    const QString file = files.takeFirst();
    const QString target = QDir(m_models).filePath(file);
    const QString part = target + ".part";
    auto *curl = new QProcess(this);
    m_download = curl;
    auto failed = [this, curl, part](const QString &detail) {
        curl->deleteLater();
        QFile::remove(part);
        m_downloading = false;
        setProblem(DownloadFailed, detail);
        update();
    };
    connect(curl, &QProcess::errorOccurred, this, [curl, failed](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            failed("curl: " + curl->errorString());
    });
    connect(curl, &QProcess::finished, this, [this, curl, part, target, files, failed](int exitCode) {
        if (exitCode != 0) {
            failed(QString::fromUtf8(curl->readAllStandardError()).trimmed());
            return;
        }
        curl->deleteLater();
        // Renamed into place only once whole, so a broken download is never
        // mistaken for a model.
        QFile::remove(target);
        if (!QFile::rename(part, target)) {
            failed(target);
            return;
        }
        downloadNext(files);
    });
    curl->start("curl", {"-fsSL", "--retry", "2", "-o", part, modelSource() + "/" + file});
}
