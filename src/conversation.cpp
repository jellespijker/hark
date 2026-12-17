#include "conversation.h"

namespace {
// Enough to scroll back through a session; older entries go first.
constexpr int Limit = 300;
} // namespace

int Conversation::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : int(m_entries.size());
}

QVariant Conversation::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= m_entries.size())
        return {};
    const Entry &entry = m_entries.at(index.row());
    switch (role) {
    case KindRole:
        return entry.kind;
    case TextRole:
        return entry.text;
    case NoteRole:
        return entry.note;
    default:
        return {};
    }
}

QHash<int, QByteArray> Conversation::roleNames() const {
    return {{KindRole, "kind"}, {TextRole, "text"}, {NoteRole, "note"}};
}

void Conversation::add(Kind kind, const QString &text, int note) {
    if (m_entries.size() >= Limit) {
        beginRemoveRows({}, 0, 0);
        m_entries.removeFirst();
        endRemoveRows();
    }
    beginInsertRows({}, int(m_entries.size()), int(m_entries.size()));
    m_entries.append({kind, text, note});
    endInsertRows();
    emit countChanged();
}

void Conversation::clear() {
    beginResetModel();
    m_entries.clear();
    endResetModel();
    emit countChanged();
}
