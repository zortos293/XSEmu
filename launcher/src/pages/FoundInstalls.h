#pragma once

#include "core/RunnerDetect.h"

#include <QHash>
#include <QWidget>

class Button;
class Label;
class QVBoxLayout;
class Services;
class Spinner;

// Runners the player set up before XSEmu Launcher, as a scan finds them (RunnerDetect), each with
// Use in place and Copy into XSEmu (RunnerManager::adopt). When a scan ends, the game folders it found
// join the library and the data folders with saves are offered to the save sync
// (AppSettings::addFoundSaves). The Runners page shows it in a dialog; Quick Start above its runners.
class FoundInstalls : public QWidget {
    Q_OBJECT
public:
    explicit FoundInstalls(Services& services, QWidget* parent = nullptr);
    // The usual places, a few levels down.
    void scan();
    // One folder the player picked, deeper.
    void scanFolder(const QString& dir);
    // Asks for a folder, then scanFolder().
    void pickFolder();
    RunnerDetect::InstallScan& scanner() { return m_scan; }
    // Something was found (or is being looked for): what Quick Start shows the section for.
    bool hasSomething() const;

signals:
    void changed();

private:
    void refresh();
    void take(const RunnerDetect::Install& found, bool inPlace);
    void keep(const RunnerDetect::Result& result);

    Services& m_s;
    RunnerDetect::InstallScan m_scan;
    Spinner* m_spinner;
    Label* m_status;
    Button* m_cancel;
    Label* m_kept;
    QVBoxLayout* m_rows;
    QHash<QString, QString> m_errors; // by found folder: why taking it failed
    QString m_keptText;
};

// The Runners page's dialog around it; startScan: look in the usual places at once.
FoundInstalls* openFoundInstalls(QWidget* window, Services& s, bool startScan = true);
