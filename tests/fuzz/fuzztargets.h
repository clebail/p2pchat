#pragma once
#include <QByteArray>
#include <QList>
#include <QStringList>

#include <random>

// Robustesse des analyseurs : tout ce qui lit des données venues d'ailleurs (autre membre, code collé, fichier
// choisi, navigateur) doit supporter n'importe quels octets. Les mêmes cibles servent à deux programmes :
//   tests/fuzz      recherche guidée par la couverture (libFuzzer, clang, Linux), à lancer à la main ;
//   tests/tst_fuzz  les exemples et des variantes tirées d'une graine fixe, à chaque passage des tests.
namespace Fuzz {

QStringList targets();
// Des entrées valables, d'où partent les variantes
QList<QByteArray> examples(const QString &target);
void run(const QString &target, const QByteArray &data);
// Une variante : JSON déformé (valeurs absurdes, champs retirés, échangés, répétés) ou octets changés
QByteArray mutate(const QString &target, const QByteArray &data, std::mt19937 &random);

// Dossier où est gardé l'état du groupe attaqué (créé s'il est vide) : les exemples d'un lancement restent valables
// au suivant. Sans lui : un dossier temporaire
void setStateDir(const QString &dir);
void cleanup(); // avant la fin de l'application Qt

} // namespace Fuzz
