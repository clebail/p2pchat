// Console partagée, Linux et macOS : fenêtre de terminal du bureau, shell dans un pseudo-terminal (forkpty)
#include "terminalsession.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QProcess>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QUuid>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <vector>
#ifdef Q_OS_MACOS
#  include <util.h> // forkpty
#else
#  include <pty.h>
#  include <sys/syscall.h>
#endif

extern char **environ;

struct TerminalSession::Shell
{
    int master = -1;
    pid_t pid = -1;
    QSocketNotifier *readNotifier = nullptr, *writeNotifier = nullptr;
    QByteArray toPty; // frappes pas encore acceptées par le pseudo-terminal
    bool paused = false;

    void flushWrites()
    {
        while (!toPty.isEmpty() && master >= 0) {
            const ssize_t n = ::write(master, toPty.constData(), size_t(toPty.size()));
            if (n > 0) {
                toPty.remove(0, int(n));
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            break; // EAGAIN : on attend que le pseudo-terminal puisse recevoir
        }
        if (writeNotifier)
            writeNotifier->setEnabled(!toPty.isEmpty());
    }
};

namespace {

#ifdef Q_OS_MACOS

QString shellQuote(const QString &s)
{
    QString q = s;
    q.replace('\'', QLatin1String("'\\''"));
    return '\'' + q + '\'';
}

#endif

// Récupère le shell terminé ; s'il ignore SIGHUP, SIGKILL au bout de 3 s
void reapChild(pid_t pid)
{
    auto tries = std::make_shared<int>(0);
    auto *timer = new QTimer(QCoreApplication::instance());
    timer->setInterval(200);
    QObject::connect(timer, &QTimer::timeout, timer, [pid, tries, timer] {
        int status = 0;
        const pid_t r = ::waitpid(pid, &status, WNOHANG);
        if (r == pid || (r < 0 && errno == ECHILD)) {
            timer->deleteLater();
            return;
        }
        if (++*tries == 15)
            ::kill(pid, SIGKILL);
    });
    timer->start();
}

} // namespace

#ifdef Q_OS_MACOS

// Fenêtre de terminal qui exécute `P2PChat --terminal <socket> <titre>`.
// Terminal.app n'accepte pas de commande en argument : on lui fait ouvrir un petit script
// .command (pas d'AppleScript, qui demanderait l'autorisation de piloter Terminal).
bool TerminalSession::launchTerminal(const QStringList &clientArgs, QString *error)
{
    QString command = shellQuote(QCoreApplication::applicationFilePath());
    for (const QString &a : clientArgs)
        command += ' ' + shellQuote(a);
    const QString path = QDir::tempPath() + QStringLiteral("/p2pchat-%1.command")
                                                .arg(QString::fromLatin1(QUuid::createUuid().toRfc4122().toHex().left(16)));
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error)
            *error = tr("script de lancement impossible : %1").arg(f.errorString());
        return false;
    }
    f.write("#!/bin/sh\nrm -f \"$0\"\nclear\nexec " + command.toUtf8() + "\n");
    f.close();
    f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

    // P2PCHAT_TERMINAL : nom d'application (« iTerm », « Ghostty »…) ; sinon iTerm2 s'il est installé
    QStringList apps;
    const QString forced = qEnvironmentVariable("P2PCHAT_TERMINAL");
    if (!forced.isEmpty())
        apps << forced;
    if (QFileInfo::exists("/Applications/iTerm.app"))
        apps << "iTerm";
    apps << "Terminal";
    for (const QString &app : std::as_const(apps))
        if (QProcess::execute("/usr/bin/open", {"-a", app, path}) == 0)
            return true;
    QFile::remove(path);
    if (error)
        *error = tr("impossible d'ouvrir le Terminal");
    return false;
}

#else

// Fenêtre de terminal qui exécute `p2pchat --terminal <socket> <titre>`
bool TerminalSession::launchTerminal(const QStringList &clientArgs, QString *error)
{
    const QString self = QCoreApplication::applicationFilePath();
    struct Candidate
    {
        QString exe;
        QStringList before; // arguments avant la commande
    };
    QList<Candidate> candidates;
    // P2PCHAT_TERMINAL : terminal imposé, appelé avec « -e commande… »
    const QString forced = qEnvironmentVariable("P2PCHAT_TERMINAL");
    if (!forced.isEmpty())
        candidates.append({forced, {"-e"}});
    candidates += {{"konsole", {"-e"}},
                   {"gnome-terminal", {"--"}},
                   {"xfce4-terminal", {"-x"}},
                   {"kitty", {}},
                   {"alacritty", {"-e"}},
                   {"foot", {}},
                   {"wezterm", {"start", "--"}},
                   {"x-terminal-emulator", {"-e"}},
                   {"xterm", {"-e"}}};
    for (const Candidate &c : std::as_const(candidates)) {
        const QString path = QStandardPaths::findExecutable(c.exe);
        if (path.isEmpty())
            continue;
        if (QProcess::startDetached(path, c.before + QStringList{self} + clientArgs))
            return true;
    }
    if (error)
        *error = tr("aucun terminal trouvé (konsole, gnome-terminal, xterm…) ; "
                    "la variable P2PCHAT_TERMINAL permet d'en indiquer un");
    return false;
}

#endif

bool TerminalSession::spawnShell(QString *error)
{
    // Shell de l'utilisateur ($SHELL, absent si l'application est lancée depuis le Finder)
    QByteArray shell = qgetenv("SHELL");
    if (shell.isEmpty())
        if (const passwd *pw = ::getpwuid(::getuid()); pw && pw->pw_shell)
            shell = pw->pw_shell;
    if (shell.isEmpty() || !QFileInfo(QFile::decodeName(shell)).isExecutable())
        shell = QFileInfo::exists("/bin/bash") ? "/bin/bash" : "/bin/sh";
    QByteArray argv0 = QFileInfo(QFile::decodeName(shell)).fileName().toLocal8Bit();
#ifdef Q_OS_MACOS
    // Comme Terminal.app : shell de connexion, sinon ~/.zprofile (PATH de Homebrew…) n'est pas lu
    argv0.prepend('-');
#endif
    const QByteArray home = QFile::encodeName(QDir::homePath());

    // Environnement préparé avant fork() : l'enfant d'un programme multithread ne doit plus allouer
    QList<QByteArray> env;
    for (char **e = environ; *e; ++e) {
        const QByteArray kv(*e);
        if (!kv.startsWith("TERM=") && !kv.startsWith("P2PCHAT_SHARED_WITH="))
            env << kv;
    }
    env << "TERM=xterm-256color" << "P2PCHAT_SHARED_WITH=" + m_peerNick.toUtf8();
    if (qEnvironmentVariableIsEmpty("LANG")) // application graphique macOS : souvent absent
        env << "LANG=" + QLocale::system().name().toLatin1() + ".UTF-8";
    std::vector<char *> envp;
    for (QByteArray &kv : env)
        envp.push_back(kv.data());
    envp.push_back(nullptr);
    char *argv[] = {argv0.data(), nullptr};

    winsize ws{};
    ws.ws_col = 80;
    ws.ws_row = 24;
    int master = -1;
    const pid_t pid = ::forkpty(&master, nullptr, nullptr, &ws);
    if (pid < 0) {
        if (error)
            *error = tr("pseudo-terminal impossible : %1").arg(QString::fromLocal8Bit(strerror(errno)));
        return false;
    }
    if (pid == 0) {
        // Enfant : ne garder que le terminal (pas les sockets de P2P Chat ni Tor)
#ifdef SYS_close_range
        if (::syscall(SYS_close_range, 3U, ~0U, 0U) != 0)
#endif
            for (int fd = 3; fd < 4096; ++fd)
                ::close(fd);
        if (::chdir(home.constData()) != 0) {
        }
        ::execve(shell.constData(), argv, envp.data());
        ::_exit(127);
    }

    m_shell = std::make_shared<Shell>();
    Shell *sh = m_shell.get();
    sh->pid = pid;
    sh->master = master;
    ::fcntl(master, F_SETFL, ::fcntl(master, F_GETFL) | O_NONBLOCK);
    ::fcntl(master, F_SETFD, FD_CLOEXEC);
    sh->readNotifier = new QSocketNotifier(master, QSocketNotifier::Read, this);
    connect(sh->readNotifier, &QSocketNotifier::activated, this, [this] {
        char buf[16384];
        while (m_shell && !m_shell->paused) {
            const ssize_t n = ::read(m_shell->master, buf, sizeof(buf));
            if (n > 0) {
                onShellOutput(QByteArray(buf, int(n)));
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EINTR))
                return;
            // EIO : le shell s'est terminé (plus personne côté esclave)
            end(tr("le shell s'est terminé"));
            return;
        }
    });
    sh->writeNotifier = new QSocketNotifier(master, QSocketNotifier::Write, this);
    sh->writeNotifier->setEnabled(false);
    connect(sh->writeNotifier, &QSocketNotifier::activated, this, [this] {
        if (m_shell)
            m_shell->flushWrites();
    });
    return true;
}

void TerminalSession::writePty(const QByteArray &data)
{
    if (!m_shell || data.isEmpty())
        return;
    if (m_shell->toPty.size() > 1024 * 1024) // shell bloqué : on n'accumule pas sans fin
        return;
    m_shell->toPty += data;
    m_shell->flushWrites();
}

qsizetype TerminalSession::pendingKeys() const
{
    return m_shell ? m_shell->toPty.size() : 0;
}

void TerminalSession::dropPendingKeys()
{
    if (!m_shell)
        return;
    m_shell->toPty.clear();
    m_shell->writeNotifier->setEnabled(false);
    // Celles que le pseudo-terminal garde pour le shell : en route, puis prêtes à être lues
    ::tcflush(m_shell->master, TCOFLUSH);
    const char *name = ::ptsname(m_shell->master);
    const int slave = name ? ::open(name, O_RDWR | O_NOCTTY | O_CLOEXEC) : -1;
    if (slave >= 0) {
        ::tcflush(slave, TCIFLUSH);
        ::close(slave);
    }
}

void TerminalSession::resizePty(int cols, int rows)
{
    winsize ws{};
    ws.ws_col = ushort(cols);
    ws.ws_row = ushort(rows);
    ::ioctl(m_shell->master, TIOCSWINSZ, &ws); // le noyau prévient le shell (SIGWINCH)
}

void TerminalSession::setShellOutputPaused(bool paused)
{
    if (!m_shell)
        return;
    m_shell->paused = paused;
    m_shell->readNotifier->setEnabled(!paused);
}

bool TerminalSession::shellOutputPaused() const
{
    return m_shell && m_shell->paused;
}

void TerminalSession::stopShell()
{
    if (!m_shell)
        return;
    const std::shared_ptr<Shell> sh = std::move(m_shell);
    delete sh->readNotifier;
    delete sh->writeNotifier;
    ::close(sh->master);
    ::kill(sh->pid, SIGHUP);
    reapChild(sh->pid);
}
