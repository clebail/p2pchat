#pragma once
#include <functional>

class QAbstractScrollArea;
class QWidget;

// Interface pour téléphone : une page à la fois (liste des conversations, ou conversation affichée), touche retour,
// cibles tactiles plus grandes, dialogues ramenés à la taille de l'écran.
//
// Sous Android ; ailleurs, P2P_PHONE=1 dans l'environnement pour l'essayer.
namespace Phone {

bool enabled();
void setEnabled(bool on); // tests

// Dialogues de toute l'application ajustés à l'écran à leur affichage, défilement au doigt (si enabled() ; à
// appeler une fois, avant la première fenêtre)
void install();
// Défilement au doigt (glisser) ; fait par install() pour toutes les zones qui défilent, sauf les zones de saisie
void enableTouchScroll(QAbstractScrollArea *area);
// Ajuste une fenêtre (dialogue) à l'écran : largeurs minimales imposées par le code ramenées à celle de l'écran,
// taille bornée, centrée
void fitToScreen(QWidget *window);
// Touche retour sur la première page : l'appli passe en arrière-plan (sans quitter : elle reçoit encore les messages
// tant qu'Android la laisse vivre)
void moveToBack();
// Android : vérification périodique des messages, l'appli en arrière-plan (cf.
// android/package/src/org/p2pchat/Background.java). onCheck : une vérification commence, Android rend le réseau à
// l'appli pour un moment (à appeler une fois ; sans effet ailleurs). online : connexion permanente (cf. setOnline).
void startBackgroundChecks(std::function<void()> onCheck, bool online);
// Android : connexion permanente (service au premier plan, notification discrète) : l'appli reste en ligne en
// arrière-plan, les messages arrivent dès leur envoi. Sinon, vérification toutes les 15 minutes. En l'activant,
// demande aussi l'exclusion de l'optimisation de la batterie (sans effet ailleurs).
void setOnline(bool on);
// Android : quitter pour de bon (l'appli balayée des applis récentes continue en connexion permanente), vérifications
// comprises (sans effet ailleurs)
void quit();
// Android : réglages du canal de notification de la connexion permanente, pour masquer sa notification (sans effet
// ailleurs)
void openOnlineNotificationSettings();

} // namespace Phone
