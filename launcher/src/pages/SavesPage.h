#pragma once

#include "core/SaveTransfer.h"

#include <QWidget>

class Button;
class Label;
class ProgressBlock;
class QVBoxLayout;
class Services;

class SavesPage : public QWidget {
    Q_OBJECT

public:
    explicit SavesPage(Services& services, QWidget* parent = nullptr);
    void showArchiveProgressForScreenshot();

protected:
    void showEvent(QShowEvent* event) override;

private:
    struct Inventory {
        SaveTransfer::Target target;
        QList<SaveStore::Entry> entries;
        QList<SaveTransfer::Backup> backups;
        QString warning;
    };
    using Job = std::function<QString(const Saves::Progress&)>;

    QString runnerName(const QString& id) const; // the runner's own name, custom runners included
    void refresh();
    void render(const QList<Inventory>& inventory);
    void exportZip(const SaveTransfer::Target& source, const SaveStore::Entry& entry);
    void chooseImportSource();
    void importSaves(bool folder);
    void chooseTarget(const QString& title, const QString& description, const QString& excludedRunner,
                      std::function<void(SaveTransfer::Target)> choose);
    void runJob(const QString& title, const QString& success, const QStringList& involved, Job job);
    void showProgress(qint64 done, qint64 total);

    Services& m_s;
    QVBoxLayout* m_rows;
    QWidget* m_inventory;
    Button* m_rescan;
    Button* m_import;
    Label* m_idleNote;
    ProgressBlock* m_progress;
    bool m_scanning = false;
    bool m_busy = false;
    bool m_rescanPending = false;
};
