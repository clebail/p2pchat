#pragma once
#include <cstdint>
#include <string>

// Trames du socket local entre la fenêtre de console et P2P Chat (cf. terminalclient.h) : type (1 octet), longueur
// (4 octets, big-endian), contenu. En C++ seul : la console (terminalclient_*.cpp) tourne sans application Qt.
namespace TerminalFrame {

constexpr uint32_t MaxPayload = 1024 * 1024; // au-delà : flux incohérent, abandonné (des deux côtés)

inline std::string encode(char type, const std::string &payload)
{
    const auto len = uint32_t(payload.size());
    std::string f;
    f.reserve(5 + payload.size());
    f += type;
    f += char(len >> 24);
    f += char(len >> 16);
    f += char(len >> 8);
    f += char(len);
    f += payload;
    return f;
}

// La première trame complète de in, retirée de in ; false : pas encore complète, ou invalide (bad : longueur
// au-delà de MaxPayload, le flux est à abandonner)
inline bool next(std::string &in, char &type, std::string &payload, bool &bad)
{
    bad = false;
    if (in.size() < 5)
        return false;
    const uint32_t len = (uint32_t(uint8_t(in[1])) << 24) | (uint32_t(uint8_t(in[2])) << 16)
                         | (uint32_t(uint8_t(in[3])) << 8) | uint32_t(uint8_t(in[4]));
    if (len > MaxPayload) {
        bad = true;
        return false;
    }
    if (in.size() < 5 + size_t(len))
        return false;
    type = in[0];
    payload = in.substr(5, len);
    in.erase(0, 5 + size_t(len));
    return true;
}

} // namespace TerminalFrame
