#include "language.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

namespace {

// Short words each language uses all the time and the others rarely do.
const QHash<QString, QSet<QString>> &commonWords() {
    static const QHash<QString, QSet<QString>> words{
        {"en", {"the", "and", "you", "is", "it", "to", "of", "your", "have", "what", "that", "this", "with",
                "are", "would", "like", "i", "will", "there", "my", "was", "open", "now", "which", "done", "can", "want", "should", "for"}},
        {"nl", {"de", "het", "een", "en", "je", "jij", "ik", "is", "van", "dat", "wat", "niet", "met", "nu", "wil",
                "heb", "staat", "zijn", "voor", "op", "welke", "kan", "moet", "gedaan", "geopend", "jouw", "naar"}},
        {"da", {"og", "jeg", "du", "det", "er", "en", "at", "ikke", "har", "med", "nu", "vil", "skal", "hvad",
                "til", "på", "den", "kan", "dig", "din", "hvilken", "åbnet", "gjort", "af"}},
    };
    return words;
}

} // namespace

QString guessLanguage(const QString &text, const QString &fallback) {
    static const QRegularExpression word(QStringLiteral("[\\p{L}']+"));
    QStringList words;
    for (auto match = word.globalMatch(text.toLower()); match.hasNext();)
        words << match.next().captured();

    QString best;
    int bestScore = 0, second = 0;
    for (auto it = commonWords().cbegin(); it != commonWords().cend(); ++it) {
        int score = 0;
        for (const QString &w : words)
            score += it.value().contains(w);
        if (score > bestScore) {
            second = bestScore;
            bestScore = score;
            best = it.key();
        } else if (score > second) {
            second = score;
        }
    }
    // Two words and a clear lead, or the fallback: "OK." says nothing.
    if (bestScore >= 2 && bestScore > second)
        return best;
    return fallback;
}
