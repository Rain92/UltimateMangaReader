#include "sourcelistmodel.h"

SourceListModel::SourceListModel(SourceRegistry *sources, Mode mode, QObject *parent)
    : QAbstractListModel(parent), sources(sources), mode(mode), ids(), unselected()
{
    ids = currentIds();
    connect(sources, &SourceRegistry::sourcesChanged, this, &SourceListModel::sourcesChanged);
}

QStringList SourceListModel::currentIds() const
{
    return mode == EnableSources ? sources->ids() : sources->enabledIds();
}

void SourceListModel::sourcesChanged()
{
    auto now = currentIds();
    if (now == ids)
    {
        // e.g. one was enabled in the list of all sources, or renamed by an update of the sources
        if (!ids.isEmpty())
            emit dataChanged(index(0), index(ids.size() - 1), {Qt::DisplayRole, Qt::CheckStateRole});
        return;
    }

    beginResetModel();
    ids = now;
    endResetModel();
}

int SourceListModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : ids.size();
}

QVariant SourceListModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= ids.size())
        return {};

    const auto &id = ids[index.row()];
    switch (role)
    {
        case Qt::DisplayRole:
            return name(id);
        case IdRole:
            return id;
        case Qt::CheckStateRole:
            return isChecked(id) ? Qt::Checked : Qt::Unchecked;
        default:
            return {};
    }
}

bool SourceListModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    if (role != Qt::CheckStateRole || !index.isValid() || index.row() >= ids.size())
        return false;

    setChecked(ids[index.row()], value.toInt() == Qt::Checked);
    return true;
}

QString SourceListModel::name(const QString &id) const
{
    return sources->name(id);
}

bool SourceListModel::isChecked(const QString &id) const
{
    return mode == EnableSources ? sources->isEnabled(id) : !unselected.contains(id);
}

void SourceListModel::setChecked(const QString &id, bool checked)
{
    if (mode == EnableSources)
    {
        // the registry signals the change
        sources->setEnabled(id, checked);
        return;
    }

    if (checked)
        unselected.remove(id);
    else
        unselected.insert(id);

    int row = ids.indexOf(id);
    if (row >= 0)
        emit dataChanged(index(row), index(row), {Qt::CheckStateRole});
}

void SourceListModel::selectAll()
{
    if (mode != SelectSources || unselected.isEmpty())
        return;

    unselected.clear();
    emit dataChanged(index(0), index(ids.size() - 1), {Qt::CheckStateRole});
}

QStringList SourceListModel::checkedIds() const
{
    QStringList checked;
    for (const auto &id : ids)
        if (isChecked(id))
            checked.append(id);
    return checked;
}
