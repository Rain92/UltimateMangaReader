#pragma once

#include <QAbstractListModel>
#include <QSet>

#include "sourceregistry.h"

// The sources of the registry with a check box each, for the dialogs, by their ids (their names are shown). It
// follows the changes of the registry.
class SourceListModel : public QAbstractListModel
{
    Q_OBJECT

public:
    enum Mode
    {
        // all sources, the check enables the source
        EnableSources,
        // the enabled sources, checked are the selected ones (e.g. to update), all at first
        SelectSources,
    };
    enum Roles
    {
        IdRole = Qt::UserRole + 1,
    };

    SourceListModel(SourceRegistry *sources, Mode mode, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;

    // How the source is shown.
    QString name(const QString &id) const;
    bool isChecked(const QString &id) const;
    void setChecked(const QString &id, bool checked);
    // SelectSources: checks all of them.
    void selectAll();
    // In the order of the list.
    QStringList checkedIds() const;

private:
    SourceRegistry *sources;
    Mode mode;
    QStringList ids;
    // SelectSources: the ones that were unchecked, a new source is checked
    QSet<QString> unselected;

    QStringList currentIds() const;
    void sourcesChanged();
};
