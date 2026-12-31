// A runner's setup command for tst_runnersetup: it keeps a "driver setting" as a file and, like larp.exe
// nvprofile, can only write it as administrator (FAKE_SETUP_ELEVATED=1, which the test's elevator sets).
//   status  exit 0 when set, 1 when not
//   set     exit 0 when set (now or before), 2 when it would need administrator rights
//   remove  exit 0 once removed, 2 without administrator rights
//   na      exit 3 (nothing to do on this PC); its last line says whether FAKE_SETUP_CLEARED reached it
//   odd     exit 42 (a code no step declares)
//   hang    prints a line, then never ends on its own
// With FAKE_SETUP_BACKUP set, set also keeps a backup file there (as a script that saves the old value
// beside itself does), and remove puts the setting back only from that backup: without it, it says
// there is nothing to put back and leaves the setting set.
// Every run appends "<mode> <elevated 0|1>" to FAKE_SETUP_LOG.
#include <QCoreApplication>
#include <QFile>
#include <QTextStream>
#include <QThread>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const QString mode = app.arguments().value(1);
    const bool elevated = qEnvironmentVariable("FAKE_SETUP_ELEVATED") == QLatin1String("1");
    const QString state = qEnvironmentVariable("FAKE_SETUP_STATE");
    const QString backup = qEnvironmentVariable("FAKE_SETUP_BACKUP");
    QFile log(qEnvironmentVariable("FAKE_SETUP_LOG"));
    if (log.open(QIODevice::Append | QIODevice::Text))
        QTextStream(&log) << mode << ' ' << (elevated ? 1 : 0) << '\n';
    QTextStream out(stdout);
    if (mode == QLatin1String("status"))
        return QFile::exists(state) ? 0 : 1;
    if (mode == QLatin1String("set")) {
        if (QFile::exists(state)) {
            out << "the setting is set\n";
            return 0;
        }
        if (!elevated) {
            out << "writing the setting needs administrator rights\n";
            return 2;
        }
        if (!backup.isEmpty()) {
            QFile kept(backup);
            if (!kept.open(QIODevice::WriteOnly))
                return 1;
            kept.write("not set before\n");
        }
        QFile f(state);
        out << "the setting was written\n";
        return f.open(QIODevice::WriteOnly) ? 0 : 1;
    }
    if (mode == QLatin1String("remove")) {
        if (!elevated)
            return 2;
        if (!backup.isEmpty()) {
            if (!QFile::exists(backup)) {
                out << "no backup: nothing to put back\n";
                return 0;
            }
            QFile::remove(backup);
        }
        QFile::remove(state);
        return 0;
    }
    if (mode == QLatin1String("na")) {
        out << "nothing to set here\n";
        if (qEnvironmentVariableIsSet("FAKE_SETUP_CLEARED"))
            out << "FAKE_SETUP_CLEARED reached the command\n";
        return 3;
    }
    if (mode == QLatin1String("hang")) {
        out << "waiting for ever" << Qt::endl;
        QThread::sleep(600);
    }
    return 42;
}
