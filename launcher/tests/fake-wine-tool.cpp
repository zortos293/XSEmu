// Stands in for umu-run, Proton's proton script, wine and winetricks in tst_winelauncher, by the name it
// is started as. Each start appends one line to $FAKE_WINE_LOG: its name, then its arguments and the
// variables a Wine run sets, tab-separated. What it does:
//   umu-run cmd /c exit 0, proton run cmd /c exit 0, wine cmd /c exit 0: makes the prefix (pfx/system.reg
//     under WINEPREFIX for umu-run, STEAM_COMPAT_DATA_PATH for proton; system.reg in WINEPREFIX for wine)
//   umu-run winetricks -q <verb>, winetricks -q <verb>: writes drive_c/windows/system32/<verb>.verb
//     (exit 1 instead when $FAKE_WINE_FAIL is "winetricks")
//   anything else is a run: prints "fake run <args>", and with $FAKE_WINE_DAEMON=1 first starts a
//     daemon the way wineserver detaches (a new session, its parent gone) and prints "daemon <pid>"; then it
//     sleeps until killed, or exits with $FAKE_WINE_EXIT after $FAKE_WINE_EXIT_MS milliseconds.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

std::string env(const char* name)
{
    const char* v = std::getenv(name);
    return v ? v : "";
}

void makePrefix(const fs::path& pfx)
{
    fs::create_directories(pfx / "drive_c" / "windows" / "system32");
    std::ofstream(pfx / "system.reg") << "WINE REGISTRY Version 2\n";
}

int winetricks(const fs::path& pfx, const std::string& verb)
{
    if (env("FAKE_WINE_FAIL") == "winetricks")
        return 1;
    fs::create_directories(pfx / "drive_c" / "windows" / "system32");
    std::ofstream(pfx / "drive_c" / "windows" / "system32" / (verb + ".verb")) << verb;
    return 0;
}

}

int main(int argc, char** argv)
{
    const std::string name = fs::path(argv[0]).filename().string();
    std::vector<std::string> args(argv + 1, argv + argc);
    if (const std::string log = env("FAKE_WINE_LOG"); !log.empty()) {
        std::ofstream out(log, std::ios::app);
        out << name;
        for (const std::string& a : args)
            out << '\t' << a;
        for (const char* v : {"WINEPREFIX", "GAMEID", "PROTONPATH", "STEAM_COMPAT_DATA_PATH", "STEAM_COMPAT_CLIENT_INSTALL_PATH",
                              "PRESSURE_VESSEL_FILESYSTEMS_RW", "WINE", "XSEMU_TREE"})
            out << '\t' << v << '=' << env(v);
        out << '\n';
    }
    if (name == "proton") {
        if (args.empty() || args[0] != "run")
            return 2;
        args.erase(args.begin());
    }
    const bool init = args.size() == 4 && args[0] == "cmd" && args[1] == "/c" && args[2] == "exit" && args[3] == "0";
    if (init) {
        if (name == "proton")
            makePrefix(fs::path(env("STEAM_COMPAT_DATA_PATH")) / "pfx");
        else if (name == "umu-run")
            makePrefix(fs::path(env("WINEPREFIX")) / "pfx");
        else
            makePrefix(env("WINEPREFIX"));
        return 0;
    }
    if (name == "winetricks" && args.size() == 2 && args[0] == "-q")
        return winetricks(env("WINEPREFIX"), args[1]);
    if (name == "umu-run" && args.size() == 3 && args[0] == "winetricks" && args[1] == "-q")
        return winetricks(fs::path(env("WINEPREFIX")) / "pfx", args[2]);

    if (env("FAKE_WINE_DAEMON") == "1") {
        // forks twice and the middle one exits, so the daemon's parent is no longer in the tree
        int fds[2];
        if (pipe(fds) != 0)
            return 3;
        const pid_t child = fork();
        if (child == 0) {
            setsid();
            const pid_t daemon = fork();
            if (daemon == 0) {
                std::this_thread::sleep_for(std::chrono::minutes(5));
                _exit(0);
            }
            if (write(fds[1], &daemon, sizeof daemon) != sizeof daemon)
                _exit(1);
            _exit(0);
        }
        pid_t daemon = 0;
        if (read(fds[0], &daemon, sizeof daemon) != sizeof daemon)
            return 3;
        waitpid(child, nullptr, 0);
        std::printf("daemon %d\n", int(daemon));
    }
    std::string line = "fake run";
    for (const std::string& a : args)
        line += " " + a;
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    if (const std::string ms = env("FAKE_WINE_EXIT_MS"); !ms.empty()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(ms.c_str())));
        return std::atoi(env("FAKE_WINE_EXIT").c_str());
    }
    std::this_thread::sleep_for(std::chrono::minutes(5));
    return 0;
}
