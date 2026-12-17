#include "speaker.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

PiperSpeaker::PiperSpeaker(const QString &voices, QObject *parent) : Speaker(parent), m_voices(voices) {}

PiperSpeaker::~PiperSpeaker() {
    stop();
}

QString PiperSpeaker::voiceFor(const QString &language) const {
    // Piper's voices are filed as <language>/<language_REGION>/<name>/<quality>.
    const QString base = language.section('-', 0, 0).toLower();
    const QString region = language.contains('-') ? base + '_' + language.section('-', 1).toUpper() : QString();
    QStringList found;
    QDirIterator it(QDir(m_voices).filePath(base), {"*.onnx"}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
        found << it.next();
    if (found.isEmpty())
        return {};
    // A clear medium voice first; lessac is Piper's reference English voice.
    auto rank = [&](const QString &path) {
        int score = 0;
        if (!region.isEmpty() && path.contains("/" + region + "/"))
            score += 8;
        if (path.contains("/medium/"))
            score += 4;
        // The language's home country first: nl_NL before nl_BE.
        if (path.contains("/" + base + "_" + base.toUpper() + "/"))
            score += 3;
        if (path.contains("/lessac/"))
            score += 2;
        if (path.contains("/en_US/"))
            score += 1;
        return score;
    };
    std::stable_sort(found.begin(), found.end(), [&](const QString &a, const QString &b) {
        return rank(a) != rank(b) ? rank(a) > rank(b) : a < b;
    });
    return found.constFirst();
}

QString PiperSpeaker::spoken(const QString &text) {
    QString s = text;
    s.replace(QRegularExpression("```.*?```", QRegularExpression::DotMatchesEverythingOption), " ");
    s.replace(QRegularExpression("\\[([^\\]]+)\\]\\([^)]*\\)"), "\\1");
    s.replace(QRegularExpression("https?://\\S+"), " ");
    s.replace(QRegularExpression("[*_`#>|]+"), " ");
    s.replace(QRegularExpression("^\\s*[-+]\\s+", QRegularExpression::MultilineOption), "");
    return s.simplified();
}

void PiperSpeaker::say(const QString &text, const QString &language) {
    stop();
    const QString line = spoken(text);
    if (line.isEmpty()) {
        emit finished();
        return;
    }
    QString voice = voiceFor(language);
    if (voice.isEmpty())
        voice = voiceFor("en");
    if (voice.isEmpty()) {
        emit failed(QStringLiteral("piper-voices"));
        return;
    }
    int rate = 22050;
    QFile config(voice + ".json");
    if (config.open(QIODevice::ReadOnly))
        rate = QJsonDocument::fromJson(config.readAll()).object().value("audio").toObject().value("sample_rate").toInt(rate);

    // Piper writes raw samples as it makes them, so playback starts after the
    // first sentence rather than after the whole reply.
    m_errors.clear();
    auto *piper = new QProcess(this);
    auto *player = new QProcess(this);
    m_piper = piper;
    m_player = player;
    piper->setStandardOutputProcess(player);
    connect(piper, &QProcess::readyReadStandardError, this,
            [this, piper] { m_errors = (m_errors + piper->readAllStandardError()).right(2000); });
    auto fail = [this, piper, player](const QString &detail) {
        piper->disconnect(this);
        player->disconnect(this);
        piper->kill();
        player->kill();
        piper->deleteLater();
        player->deleteLater();
        emit failed(detail);
    };
    connect(piper, &QProcess::errorOccurred, this, [piper, fail](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            fail("piper-tts: " + piper->errorString());
    });
    connect(player, &QProcess::errorOccurred, this, [player, fail](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            fail("pw-play: " + player->errorString());
    });
    // Some voices abort on a sound their phoneme table lacks; say so rather
    // than stay silent.
    connect(piper, &QProcess::finished, this, [this, fail](int exitCode, QProcess::ExitStatus status) {
        if (exitCode != 0 || status != QProcess::NormalExit) {
            const QString errors = QString::fromUtf8(m_errors).trimmed().section('\n', -1);
            fail(errors.isEmpty() ? QStringLiteral("piper-tts") : errors);
        }
    });
    connect(player, &QProcess::finished, this, [this, piper, player] {
        piper->deleteLater();
        player->deleteLater();
        emit finished();
    });
    player->start("pw-play", {"--raw", "--rate", QString::number(rate), "--channels", "1", "--format", "s16", "-"});
    piper->start("piper-tts", {"-m", voice, "--output-raw"});
    piper->write(line.toUtf8() + '\n');
    piper->closeWriteChannel();
}

void PiperSpeaker::stop() {
    for (QProcess *process : {m_piper.data(), m_player.data()}) {
        if (!process)
            continue;
        process->disconnect(this);
        process->kill();
        process->waitForFinished(500);
        process->deleteLater();
    }
    m_piper = m_player = nullptr;
}
