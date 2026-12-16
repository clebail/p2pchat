// Console partagée, Windows : fenêtre de console Windows, shell dans une pseudo-console (ConPTY,
// Windows 10 1809 et plus).
//
// Les tubes de la pseudo-console sont bloquants : un fil lit l'affichage du shell, un autre écrit les
// frappes. Ils ne touchent jamais la session : l'affichage lui parvient par la boucle d'événements, et
// seulement si elle n'a pas arrêté le shell entre-temps.
#include "terminalsession.h"

#include <QCoreApplication>
#include <QDir>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QWinEventNotifier>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#  define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif

namespace {

// ConPTY, chargé à l'exécution : absent avant Windows 10 1809 (et des anciens SDK / MinGW)
struct ConPty
{
    using Create = HRESULT(WINAPI *)(COORD, HANDLE, HANDLE, DWORD, void **);
    using Resize = HRESULT(WINAPI *)(void *, COORD);
    using Close = void(WINAPI *)(void *);
    Create create = nullptr;
    Resize resize = nullptr;
    Close close = nullptr;

    static const ConPty &get()
    {
        static const ConPty api = [] {
            ConPty a;
            if (HMODULE k = ::GetModuleHandleW(L"kernel32.dll")) {
                a.create = reinterpret_cast<Create>(reinterpret_cast<void *>(::GetProcAddress(k, "CreatePseudoConsole")));
                a.resize = reinterpret_cast<Resize>(reinterpret_cast<void *>(::GetProcAddress(k, "ResizePseudoConsole")));
                a.close = reinterpret_cast<Close>(reinterpret_cast<void *>(::GetProcAddress(k, "ClosePseudoConsole")));
            }
            return a;
        }();
        return api;
    }
    bool available() const { return create && resize && close; }
};

// Argument de ligne de commande Windows (règles de CommandLineToArgvW)
QString quoteArg(const QString &arg)
{
    if (!arg.isEmpty() && !arg.contains(' ') && !arg.contains('\t') && !arg.contains('"'))
        return arg;
    QString out = QStringLiteral("\"");
    int backslashes = 0;
    for (const QChar c : arg) {
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        if (c == '"')
            out += QString(backslashes * 2 + 1, '\\');
        else
            out += QString(backslashes, '\\');
        backslashes = 0;
        out += c;
    }
    out += QString(backslashes * 2, '\\');
    return out + '"';
}

// Shell : P2PCHAT_SHELL, sinon PowerShell 7, Windows PowerShell, l'invite de commandes
QStringList shellCommand()
{
    const QString forced = qEnvironmentVariable("P2PCHAT_SHELL");
    if (!forced.isEmpty())
        return {forced};
    for (const char *exe : {"pwsh", "powershell"}) {
        const QString path = QStandardPaths::findExecutable(QString::fromLatin1(exe));
        if (!path.isEmpty())
            return {QDir::toNativeSeparators(path), QStringLiteral("-NoLogo")};
    }
    return {qEnvironmentVariable("ComSpec", QStringLiteral("cmd.exe"))};
}

} // namespace

struct TerminalSession::Shell
{
    void *console = nullptr; // HPCON
    HANDLE process = nullptr;
    HANDLE input = nullptr;  // frappes -> pseudo-console
    HANDLE output = nullptr; // pseudo-console -> affichage
    QWinEventNotifier *exitNotifier = nullptr;
    TerminalSession *session = nullptr; // fil principal seulement ; nul une fois le shell arrêté

    std::thread reader, writer;
    std::atomic<bool> paused{false}, stopping{false};
    std::mutex mutex;
    std::condition_variable wake;
    std::string toPty; // sous mutex

    ~Shell()
    {
        for (HANDLE h : {process, input, output})
            if (h)
                ::CloseHandle(h);
    }
};

bool TerminalSession::launchTerminal(const QStringList &clientArgs, QString *error)
{
    // P2P Chat est une application graphique : en mode --terminal, il s'ouvre sa propre fenêtre de
    // console (AllocConsole, cf. terminalclient_win.cpp), celle de Windows ou Windows Terminal
    if (QProcess::startDetached(QCoreApplication::applicationFilePath(), clientArgs))
        return true;
    if (error)
        *error = tr("impossible d'ouvrir la fenêtre de console");
    return false;
}

bool TerminalSession::spawnShell(QString *error)
{
    const ConPty &api = ConPty::get();
    if (!api.available()) {
        if (error)
            *error = tr("la console partagée demande Windows 10 (version 1809) ou plus récent");
        return false;
    }
    auto fail = [error](const QString &what) {
        if (error)
            *error = tr("pseudo-console impossible (%1, erreur %2)").arg(what).arg(::GetLastError());
        return false;
    };

    auto sh = std::make_shared<Shell>();
    HANDLE inRead = nullptr, outWrite = nullptr;
    if (!::CreatePipe(&inRead, &sh->input, nullptr, 0))
        return fail(QStringLiteral("CreatePipe"));
    if (!::CreatePipe(&sh->output, &outWrite, nullptr, 0)) {
        ::CloseHandle(inRead);
        return fail(QStringLiteral("CreatePipe"));
    }
    const HRESULT hr = api.create(COORD{80, 24}, inRead, outWrite, 0, &sh->console);
    // La pseudo-console a ses propres copies de ces deux extrémités
    ::CloseHandle(inRead);
    ::CloseHandle(outWrite);
    if (FAILED(hr)) {
        if (error)
            *error = tr("pseudo-console impossible (CreatePseudoConsole, erreur 0x%1)")
                         .arg(quint32(hr), 8, 16, QLatin1Char('0'));
        return false;
    }

    // Shell rattaché à la pseudo-console
    SIZE_T attrSize = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<char> attrBuffer(attrSize);
    auto *attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuffer.data());
    if (!::InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize)
        || !::UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, sh->console, sizeof(void *),
                                        nullptr, nullptr)) {
        api.close(sh->console);
        return fail(QStringLiteral("ProcThreadAttribute"));
    }
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    // Sans cela, le shell hériterait des entrées / sorties standard de P2P Chat au lieu de la pseudo-console
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.lpAttributeList = attrs;

    QString commandLine;
    for (const QString &a : shellCommand())
        commandLine += (commandLine.isEmpty() ? QString() : QStringLiteral(" ")) + quoteArg(a);
    std::wstring cmd = commandLine.toStdWString();

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("P2PCHAT_SHARED_WITH"), m_peerNick);
    std::wstring envBlock;
    for (const QString &kv : env.toStringList())
        envBlock += kv.toStdWString() + L'\0';
    envBlock += L'\0';
    const std::wstring home = QDir::toNativeSeparators(QDir::homePath()).toStdWString();

    PROCESS_INFORMATION pi{};
    const BOOL created = ::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                                          EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                                          envBlock.data(), home.c_str(), &si.StartupInfo, &pi);
    ::DeleteProcThreadAttributeList(attrs);
    if (!created) {
        const DWORD err = ::GetLastError();
        api.close(sh->console);
        if (error)
            *error = tr("impossible de lancer %1 (erreur %2)").arg(commandLine).arg(err);
        return false;
    }
    ::CloseHandle(pi.hThread);
    sh->process = pi.hProcess;
    sh->session = this;
    m_shell = sh;

    // Lecture de l'affichage : jusqu'à la fermeture de la pseudo-console
    const std::weak_ptr<Shell> weak = sh;
    Shell *raw = sh.get();
    sh->reader = std::thread([raw, weak] {
        char buf[16384];
        for (;;) {
            while (raw->paused && !raw->stopping)
                ::Sleep(20); // Tor ne suit pas : le shell attend, comme sous Unix
            DWORD n = 0;
            if (!::ReadFile(raw->output, buf, sizeof(buf), &n, nullptr) || n == 0)
                return;
            if (raw->stopping)
                continue; // on vide le tube pour que la pseudo-console puisse se fermer
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [weak, data = QByteArray(buf, int(n))] {
                    if (const auto s = weak.lock(); s && s->session)
                        s->session->onShellOutput(data);
                },
                Qt::QueuedConnection);
        }
    });
    // Écriture des frappes : WriteFile peut attendre que la pseudo-console les lise
    sh->writer = std::thread([raw] {
        std::unique_lock<std::mutex> lock(raw->mutex);
        for (;;) {
            raw->wake.wait(lock, [raw] { return raw->stopping || !raw->toPty.empty(); });
            if (raw->stopping)
                return;
            // Par petits morceaux : le reste peut encore être abandonné (dropPendingKeys)
            const std::string data = raw->toPty.substr(0, 4096);
            raw->toPty.erase(0, data.size());
            lock.unlock();
            DWORD written = 0;
            for (size_t done = 0; done < data.size(); done += written)
                if (!::WriteFile(raw->input, data.data() + done, DWORD(data.size() - done), &written, nullptr))
                    return;
            lock.lock();
        }
    });

    // Fin du shell (« exit ») : on laisse arriver ses derniers affichages
    sh->exitNotifier = new QWinEventNotifier(sh->process, this);
    connect(sh->exitNotifier, &QWinEventNotifier::activated, this, [this] {
        if (m_shell)
            m_shell->exitNotifier->setEnabled(false);
        QTimer::singleShot(200, this, [this] { end(tr("le shell s'est terminé")); });
    });
    return true;
}

void TerminalSession::writePty(const QByteArray &data)
{
    if (!m_shell || data.isEmpty())
        return;
    {
        std::lock_guard<std::mutex> lock(m_shell->mutex);
        if (m_shell->toPty.size() > 1024 * 1024) // shell bloqué : on n'accumule pas sans fin
            return;
        m_shell->toPty.append(data.constData(), size_t(data.size()));
    }
    m_shell->wake.notify_one();
}

qsizetype TerminalSession::pendingKeys() const
{
    if (!m_shell)
        return 0;
    std::lock_guard<std::mutex> lock(m_shell->mutex);
    return qsizetype(m_shell->toPty.size());
}

void TerminalSession::dropPendingKeys()
{
    if (!m_shell)
        return;
    std::lock_guard<std::mutex> lock(m_shell->mutex);
    m_shell->toPty.clear();
}

void TerminalSession::resizePty(int cols, int rows)
{
    ConPty::get().resize(m_shell->console, COORD{SHORT(cols), SHORT(rows)});
}

void TerminalSession::setShellOutputPaused(bool paused)
{
    if (m_shell)
        m_shell->paused = paused;
}

bool TerminalSession::shellOutputPaused() const
{
    return m_shell && m_shell->paused;
}

void TerminalSession::stopShell()
{
    if (!m_shell)
        return;
    std::shared_ptr<Shell> sh = std::move(m_shell);
    sh->session = nullptr; // plus aucun affichage vers cette session
    delete sh->exitNotifier;
    sh->exitNotifier = nullptr;
    {
        std::lock_guard<std::mutex> lock(sh->mutex);
        sh->stopping = true;
    }
    sh->wake.notify_one();
    // Fermer la pseudo-console peut attendre (jusqu'à Windows 11 24H2, qu'elle ait tout écrit) : hors du
    // fil principal. Elle met fin au shell ; s'il résiste, il est arrêté au bout de 3 s.
    std::thread([sh] {
        ConPty::get().close(sh->console);
        if (::WaitForSingleObject(sh->process, 3000) == WAIT_TIMEOUT)
            ::TerminateProcess(sh->process, 1);
        sh->reader.join(); // la pseudo-console fermée, la lecture s'arrête
        if (sh->writer.joinable())
            sh->writer.join();
    }).detach();
}
