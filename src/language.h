#pragma once

#include <QString>

// The language a short text is written in, from its most common words, for
// the languages hark speaks: "en", "nl" or "da". A reply in Dutch to an
// English question, or the other way round, is spoken in its own language.
// Returns fallback when the words don't tell.
QString guessLanguage(const QString &text, const QString &fallback);
