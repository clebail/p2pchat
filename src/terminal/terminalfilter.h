#pragma once
#include <QByteArray>

// Affichage venu d'un autre membre, avant de l'écrire dans le terminal de l'invité. L'hôte choisit ce qui s'y
// affiche, pas ce que fait ce terminal : les séquences « chaîne » (OSC, DCS, APC, PM, SOS) savent écrire dans le
// presse-papiers, lire des fichiers, envoyer des notifications… Seuls passent les titres, les couleurs et les
// liens web ; le reste est retiré. Texte, couleurs et déplacements du curseur (CSI) ne sont pas touchés.
//
// Une chaîne est retirée dès son introducteur : le terminal ne la voit jamais commencer, et une différence
// d'interprétation de sa fin ne lui en livre pas un morceau. Celles qui passent sont réécrites entières.
class TerminalFilter
{
public:
    QByteArray filter(const QByteArray &data)
    {
        QByteArray out;
        out.reserve(data.size());
        for (const char c : data)
            put(uchar(c), out);
        return out;
    }

    void reset() { *this = TerminalFilter(); }

private:
    enum State { Text, Escape, Lead, String, StringLead };
    static constexpr int MaxString = 4096; // au-delà : retirée

    void put(uchar c, QByteArray &out)
    {
        switch (m_state) {
        case Text:
            if (c == 0x1b)
                m_state = Escape;
            else if (c == 0xc2) // premier octet, en UTF-8, des introducteurs sur 8 bits (U+0080 à U+009F)
                m_state = Lead;
            else
                out += char(c);
            return;
        case Escape:
            if (c == 0x1b)
                return; // le premier est abandonné par le terminal
            if (c == 0x18 || c == 0x1a) {
                m_state = Text;
                out += char(c);
            } else if (c < 0x20 || c == 0x7f) {
                out += char(c); // exécuté par le terminal sans quitter la séquence
            } else if (c == ']' || c == 'P' || c == 'X' || c == '^' || c == '_') {
                begin(c == ']');
            } else {
                m_state = Text;
                out += '\x1b';
                put(c, out);
            }
            return;
        case Lead:
            m_state = Text;
            if (c == 0x9d || c == 0x90 || c == 0x98 || c == 0x9e || c == 0x9f) {
                begin(c == 0x9d);
            } else {
                out += '\xc2';
                put(c, out);
            }
            return;
        case String:
            if (c == 0x1b || c == 0x07) { // ESC : début de « ESC \ », ou d'une autre séquence
                finish(out);
                m_state = c == 0x1b ? Escape : Text;
            } else if (c == 0x18 || c == 0x1a) {
                m_state = Text;
            } else if (c == 0xc2) {
                m_state = StringLead;
            } else if (c >= 0x20 && c != 0x7f) {
                keep(c);
            }
            return;
        case StringLead:
            if (c == 0x9c) {
                finish(out);
                m_state = Text;
                return;
            }
            m_state = String;
            if (c >= 0xa0 && c < 0xc0) { // caractère ordinaire ; les autres contrôles sont retirés
                keep(0xc2);
                keep(c);
            } else if (c < 0x80 || c >= 0xc0) {
                put(c, out);
            }
            return;
        }
    }

    void begin(bool osc)
    {
        m_state = String;
        m_osc = osc;
        m_string.clear();
    }

    void keep(uchar c)
    {
        if (!m_osc)
            return;
        m_string += char(c);
        if (m_string.size() > MaxString) {
            m_osc = false;
            m_string.clear();
        }
    }

    void finish(QByteArray &out)
    {
        if (m_osc && allowed(m_string))
            out += "\x1b]" + m_string + '\x07';
        m_string.clear();
    }

    static bool allowed(const QByteArray &s)
    {
        const int sep = s.indexOf(';');
        const QByteArray code = s.left(sep < 0 ? s.size() : sep);
        if (code == "8") { // lien : 8;paramètres;adresse (vide : fin du lien)
            const int at = s.indexOf(';', sep + 1);
            if (sep < 0 || at < 0)
                return false;
            const QByteArray url = s.mid(at + 1).toLower();
            return url.isEmpty() || url.startsWith("https://") || url.startsWith("http://");
        }
        for (const char *ok : {"0", "1", "2",                          // titre
                               "4", "10", "11", "12",                  // couleurs
                               "104", "110", "111", "112"})            // retour aux couleurs d'origine
            if (code == ok)
                return true;
        return false;
    }

    State m_state = Text;
    bool m_osc = false;
    QByteArray m_string;
};
