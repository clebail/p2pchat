#pragma once
#include <QIcon>
#include <QString>

// Apparence de la fenêtre principale : feuille de style (couleurs Material) et icônes dessinées
namespace AppStyle {

QString styleSheet(); // avec, sur téléphone, des cibles tactiles plus grandes (cf. phone.h)
QIcon attachIcon(); // trombone
QIcon sendIcon();   // avion en papier, en blanc
QIcon moreIcon();   // « ⋮ »
QIcon sidebarIcon(); // « ☰ »
QIcon addIcon();     // « + »
QIcon backIcon();    // « ← » (téléphone : retour à la liste des conversations)

} // namespace AppStyle
