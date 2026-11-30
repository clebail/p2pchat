// Mode « console », Windows : P2P Chat est une application graphique, il s'ouvre donc sa propre fenêtre de
// console (AllocConsole : la console Windows, ou Windows Terminal s'il est le terminal par défaut), la passe
// en mode brut avec séquences VT, et la relie à la session par un tube nommé.
//
// Un fil lit le clavier ; le fil principal lit le tube et surveille la taille de la fenêtre (Windows ne la
// signale qu'à ReadConsoleInput, que le mode VT ne permet pas d'utiliser).
#include "terminalclient.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#  define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#ifndef DISABLE_NEWLINE_AUTO_RETURN
#  define DISABLE_NEWLINE_AUTO_RETURN 0x0008
#endif
#ifndef ENABLE_VIRTUAL_TERMINAL_INPUT
#  define ENABLE_VIRTUAL_TERMINAL_INPUT 0x0200
#endif

namespace {

HANDLE g_pipe = INVALID_HANDLE_VALUE;
HANDLE g_in = INVALID_HANDLE_VALUE, g_out = INVALID_HANDLE_VALUE;
std::mutex g_pipeWrite;            // frappes (fil du clavier) et taille (fil principal)
std::atomic<bool> g_ended{false};  // liaison terminée : la prochaine touche ferme la fenêtre
HANDLE g_keyPressed = nullptr;
std::string g_utf8Tail;            // fin d'un caractère UTF-8 coupé entre deux affichages

// Écriture dans le tube, ouvert en mode asynchrone (sinon une lecture en attente bloquerait l'écriture)
bool pipeWrite(const std::string &data)
{
    std::lock_guard<std::mutex> lock(g_pipeWrite);
    OVERLAPPED ov{};
    ov.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = ov.hEvent != nullptr;
    for (size_t done = 0; ok && done < data.size();) {
        ::ResetEvent(ov.hEvent);
        DWORD n = 0;
        if (!::WriteFile(g_pipe, data.data() + done, DWORD(data.size() - done), nullptr, &ov)
            && ::GetLastError() != ERROR_IO_PENDING) {
            ok = false;
            break;
        }
        ok = ::GetOverlappedResult(g_pipe, &ov, &n, TRUE) && n > 0;
        done += n;
    }
    if (ov.hEvent)
        ::CloseHandle(ov.hEvent);
    return ok;
}

bool sendFrame(char type, const std::string &payload)
{
    const uint32_t len = uint32_t(payload.size());
    std::string f;
    f.reserve(5 + payload.size());
    f += type;
    f += char(len >> 24);
    f += char(len >> 16);
    f += char(len >> 8);
    f += char(len);
    f += payload;
    return pipeWrite(f);
}

// Affichage (UTF-8, séquences VT) dans la console
void writeOut(const std::string &bytes)
{
    std::string s = g_utf8Tail + bytes;
    g_utf8Tail.clear();
    // Caractère incomplet en fin : gardé pour le prochain affichage
    for (size_t back = 1; back <= 4 && back <= s.size(); ++back) {
        const unsigned char c = static_cast<unsigned char>(s[s.size() - back]);
        if ((c & 0xC0) == 0x80)
            continue; // octet de continuation
        const size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (need > back) {
            g_utf8Tail = s.substr(s.size() - back);
            s.resize(s.size() - back);
        }
        break;
    }
    if (s.empty())
        return;
    const int wlen = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (wlen <= 0)
        return;
    std::wstring w(size_t(wlen), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), wlen);
    for (size_t done = 0; done < w.size();) {
        DWORD n = 0;
        if (!::WriteConsoleW(g_out, w.data() + done, DWORD(w.size() - done), &n, nullptr) || n == 0)
            return;
        done += n;
    }
}

void notice(const std::string &msg)
{
    writeOut("\r\n\033[1;36m[P2P Chat]\033[0m " + msg + "\r\n");
}

std::string toUtf8(const std::wstring &w)
{
    if (w.empty())
        return {};
    const int len = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(len > 0 ? len : 0), '\0');
    if (len > 0)
        ::WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), len, nullptr, nullptr);
    return s;
}

// Fil du clavier : frappes (séquences VT) vers P2P Chat ; une fois la liaison terminée, la touche qui ferme
void readKeyboard()
{
    wchar_t buf[4096];
    wchar_t highSurrogate = 0; // moitié d'un caractère hors du plan de base, lue seule
    for (;;) {
        DWORD n = 0;
        if (!::ReadConsoleW(g_in, buf, DWORD(sizeof(buf) / sizeof(buf[0])), &n, nullptr))
            break;
        if (g_ended)
            break;
        std::wstring w;
        if (highSurrogate)
            w += highSurrogate;
        highSurrogate = 0;
        w.append(buf, n);
        if (!w.empty() && w.back() >= 0xD800 && w.back() <= 0xDBFF) {
            highSurrogate = w.back();
            w.pop_back();
        }
        if (!w.empty())
            sendFrame('D', toUtf8(w)); // en cas d'échec, le fil principal voit la liaison tomber
    }
    ::SetEvent(g_keyPressed);
}

// Ctrl+C arrive comme une frappe (mode brut) ; Ctrl+Pause ne doit pas fermer la fenêtre
BOOL WINAPI onConsoleControl(DWORD type)
{
    return type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT;
}

} // namespace

int runTerminalClient(const char *pipeName, const char * /*title*/, const char *language)
{
    const bool en = language && std::strcmp(language, "en") == 0;

    // argv est dans la page de code ANSI : le titre (pseudo accentué…) est relu en UTF-16
    std::wstring title;
    int argc = 0;
    if (LPWSTR *wargv = ::CommandLineToArgvW(::GetCommandLineW(), &argc)) {
        if (argc >= 4)
            title = wargv[3];
        ::LocalFree(wargv);
    }

    ::AllocConsole(); // échoue si une console est déjà là : on s'en sert
    g_in = ::CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, 0, nullptr);
    g_out = ::CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                          OPEN_EXISTING, 0, nullptr);
    if (g_in == INVALID_HANDLE_VALUE || g_out == INVALID_HANDLE_VALUE) {
        ::MessageBoxW(nullptr, en ? L"P2P Chat: cannot open a console window." : L"P2P Chat : impossible d'ouvrir une fenêtre de console.",
                      L"P2P Chat", MB_ICONERROR);
        return 1;
    }
    ::SetConsoleCtrlHandler(onConsoleControl, TRUE);
    ::SetConsoleOutputCP(CP_UTF8);
    ::SetConsoleCP(CP_UTF8);
    if (!title.empty())
        ::SetConsoleTitleW(title.c_str());

    // Séquences VT dans les deux sens ; à l'entrée, plus de ligne, d'écho ni de Ctrl+C traité par Windows
    DWORD outMode = 0;
    ::GetConsoleMode(g_out, &outMode);
    const bool vt = ::SetConsoleMode(g_out, outMode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING
                                                | DISABLE_NEWLINE_AUTO_RETURN)
                    && ::SetConsoleMode(g_in, ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_EXTENDED_FLAGS
                                                  | ENABLE_QUICK_EDIT_MODE);
    if (!vt) {
        const std::wstring msg = en ? L"P2P Chat: the shared console requires Windows 10 (version 1809) or later.\r\n"
                                    : L"P2P Chat : la console partagée demande Windows 10 (version 1809) ou plus récent.\r\n";
        DWORD n = 0;
        ::WriteConsoleW(g_out, msg.data(), DWORD(msg.size()), &n, nullptr);
        ::Sleep(5000);
        return 1;
    }

    // Tube nommé de la session (\\.\pipe\p2pchat-….sock)
    const std::string nameUtf8 = pipeName ? pipeName : "";
    const int wlen = ::MultiByteToWideChar(CP_UTF8, 0, nameUtf8.data(), int(nameUtf8.size()), nullptr, 0);
    std::wstring name(size_t(wlen > 0 ? wlen : 0), L'\0');
    if (wlen > 0)
        ::MultiByteToWideChar(CP_UTF8, 0, nameUtf8.data(), int(nameUtf8.size()), name.data(), wlen);
    for (int tries = 0;; ++tries) {
        g_pipe = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (g_pipe != INVALID_HANDLE_VALUE)
            break;
        const DWORD err = ::GetLastError();
        if (err == ERROR_PIPE_BUSY && tries < 5 && ::WaitNamedPipeW(name.c_str(), 2000))
            continue;
        notice((en ? "Cannot connect to P2P Chat (error " : "Connexion à P2P Chat impossible (erreur ")
               + std::to_string(err) + ").");
        ::Sleep(5000);
        return 1;
    }

    g_keyPressed = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread(readKeyboard).detach();

    OVERLAPPED ov{};
    ov.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    char buf[16384];
    auto startRead = [&] {
        ::ResetEvent(ov.hEvent);
        return ::ReadFile(g_pipe, buf, sizeof(buf), nullptr, &ov) || ::GetLastError() == ERROR_IO_PENDING;
    };

    std::string in, endMessage;
    bool ended = false;
    int lastCols = 0, lastRows = 0;
    bool reading = ov.hEvent && startRead();
    while (reading) {
        // Taille de la fenêtre : envoyée au départ, puis à chaque changement
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (::GetConsoleScreenBufferInfo(g_out, &info)) {
            const int cols = info.srWindow.Right - info.srWindow.Left + 1;
            const int rows = info.srWindow.Bottom - info.srWindow.Top + 1;
            if (cols > 0 && rows > 0 && (cols != lastCols || rows != lastRows)) {
                lastCols = cols;
                lastRows = rows;
                const std::string p{char(cols >> 8), char(cols & 0xff), char(rows >> 8), char(rows & 0xff)};
                if (!sendFrame('R', p))
                    break;
            }
        }
        if (::WaitForSingleObject(ov.hEvent, 250) == WAIT_TIMEOUT)
            continue;
        DWORD n = 0;
        if (!::GetOverlappedResult(g_pipe, &ov, &n, FALSE) || n == 0)
            break;
        in.append(buf, n);
        while (in.size() >= 5) {
            const uint32_t len = (uint32_t(uint8_t(in[1])) << 24) | (uint32_t(uint8_t(in[2])) << 16)
                                 | (uint32_t(uint8_t(in[3])) << 8) | uint32_t(uint8_t(in[4]));
            if (in.size() < 5 + size_t(len))
                break;
            const char type = in[0];
            const std::string payload = in.substr(5, len);
            in.erase(0, 5 + size_t(len));
            if (type == 'D')
                writeOut(payload);
            else if (type == 'T')
                writeOut("\033]0;" + payload + "\007");
            else if (type == 'M')
                notice(payload);
            else if (type == 'E') {
                endMessage = payload;
                ended = true;
            }
        }
        if (ended)
            break;
        reading = startRead();
    }
    if (::CancelIoEx(g_pipe, &ov)) { // lecture encore en cours : on attend son annulation (buf, ov)
        DWORD n = 0;
        ::GetOverlappedResult(g_pipe, &ov, &n, TRUE);
    }
    ::CloseHandle(g_pipe);
    if (ov.hEvent)
        ::CloseHandle(ov.hEvent);

    g_ended = true;
    notice(ended ? endMessage : std::string(en ? "Lost connection to P2P Chat." : "Liaison avec P2P Chat perdue."));
    notice(en ? "Press any key to close this window." : "Appuyez sur une touche pour fermer cette fenêtre.");
    ::WaitForSingleObject(g_keyPressed, INFINITE);
    ::FreeConsole();
    return 0;
}
