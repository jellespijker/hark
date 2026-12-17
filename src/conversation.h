#pragma once

#include <QAbstractListModel>

// What was said and done, newest last: the person's requests, the agent's
// steps and replies, and notes from hark itself.
class Conversation : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    enum Kind { You, Step, Narration, Reply, Note };
    Q_ENUM(Kind)
    // Notes are kept as codes and shown in the window's language, so they
    // follow a language switch.
    enum NoteCode { Stopped, NewConversation, NothingHeard, TranscriptionFailed, AgentFailed, SpeechFailed, Queued, ModelChanged };
    Q_ENUM(NoteCode)
    enum Role { KindRole = Qt::UserRole + 1, TextRole, NoteRole };

    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    int count() const { return int(m_entries.size()); }

    void add(Kind kind, const QString &text, int note = -1);
    Q_INVOKABLE void clear();

    struct Entry {
        Kind kind;
        QString text;
        int note;
    };
    const QList<Entry> &entries() const { return m_entries; }

signals:
    void countChanged();

private:
    QList<Entry> m_entries;
};
