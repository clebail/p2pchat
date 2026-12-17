#pragma once

#include <QSet>
#include <QString>
#include <QStringList>

namespace Apps {

// Disjoncteur des paquets signés (cf. APP_PLATFORM.md, « The sandbox ») : le moteur JavaScript a des récursions natives
// qu'aucune garde ne voit (pile C++), et un paquet hostile peut s'en servir pour faire planter toute l'application, à
// chaque démarrage pour un jeu du jour. Pendant chaque appel d'un paquet, son empreinte est écrite dans un témoin
// (quelques octets, sans fsync : un plantage du processus n'efface pas ce que le système a déjà reçu) ; au démarrage
// suivant, un témoin resté plein désigne le coupable, désactivé jusqu'à ce qu'on le réinstalle.
// Les paquets intégrés n'y passent pas : notre code, et un plantage venu d'ailleurs pendant leur calcul les
// désactiverait sans raison.
class Breaker
{
public:
    // dir : dossier des apps installées (témoin « running », liste « disabled »). Les paquets du témoin d'un plantage
    // précédent sont désactivés ; rend leurs noms, pour prévenir. Sans cet appel (tests), rien n'est écrit.
    static QStringList start(const QString &dir);
    static void stop(); // plus de témoin (fin des tests)
    static bool isDisabled(const QString &fingerprint);
    static void enable(const QString &fingerprint); // réinstallé : on lui refait confiance

    // Le temps d'un appel du paquet fingerprint (vide : paquet intégré, rien n'est écrit). Plusieurs fils à la fois
    class Scope
    {
    public:
        Scope(const QString &fingerprint, const QString &name);
        ~Scope();
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

    private:
        QString m_fingerprint;
    };
};

} // namespace Apps
