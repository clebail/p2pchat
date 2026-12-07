#pragma once
#include <QIcon>
#include <QString>

// Apparence de la fenêtre principale : feuille de style (couleurs Material) et icônes dessinées, aux couleurs du thème
// du moment (cf. theme.h) : à refaire quand il change
namespace AppStyle {

QString styleSheet(); // avec, sur téléphone, des cibles tactiles plus grandes (cf. phone.h)
QIcon attachIcon(); // trombone
QIcon sendIcon();   // avion en papier
QIcon moreIcon();   // « ⋮ »
QIcon sidebarIcon(); // « ☰ »
QIcon addIcon();     // « + »
QIcon backIcon();    // « ← » (téléphone : retour à la liste des conversations)

} // namespace AppStyle
