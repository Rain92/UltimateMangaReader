#include "sourcechecklist.h"

#include <QCheckBox>
#include <QVBoxLayout>

SourceCheckList::SourceCheckList(SourceListModel *model, QWidget *parent) : QWidget(parent), model(model)
{
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    connect(model, &QAbstractItemModel::modelReset, this, &SourceCheckList::rebuild);
    connect(model, &QAbstractItemModel::dataChanged, this, &SourceCheckList::updateBoxes);
    rebuild();
}

void SourceCheckList::rebuild()
{
    // a reset can come from a click on one of them
    for (auto checkbox : findChildren<QCheckBox *>(Qt::FindDirectChildrenOnly))
    {
        layout()->removeWidget(checkbox);
        checkbox->deleteLater();
    }

    for (int row = 0; row < model->rowCount(); row++)
    {
        auto index = model->index(row);
        auto id = index.data(SourceListModel::IdRole).toString();
        auto checkbox = new QCheckBox(index.data().toString(), this);
        checkbox->setProperty("sourceId", id);
        // no focus frame on the first one, it's for touch
        checkbox->setFocusPolicy(Qt::NoFocus);
        checkbox->setChecked(model->isChecked(id));
        connect(checkbox, &QCheckBox::clicked, this, [this, id](bool checked) { model->setChecked(id, checked); });
        layout()->addWidget(checkbox);
    }
}

void SourceCheckList::updateBoxes()
{
    // (an update of the sources can rename one)
    for (auto checkbox : findChildren<QCheckBox *>(Qt::FindDirectChildrenOnly))
    {
        auto id = checkbox->property("sourceId").toString();
        checkbox->setChecked(model->isChecked(id));
        checkbox->setText(model->name(id));
    }
}
