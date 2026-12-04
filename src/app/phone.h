#pragma once

class QWidget;

// Interface pour téléphone : une page à la fois (liste des conversations, ou conversation affichée), touche retour,
// cibles tactiles plus grandes, dialogues ramenés à la taille de l'écran.
//
// Sous Android ; ailleurs, P2P_PHONE=1 dans l'environnement pour l'essayer.
namespace Phone {

bool enabled();
void setEnabled(bool on); // tests

// Dialogues de toute l'application ajustés à l'écran à leur affichage (si enabled() ; à appeler une fois, avant le
// premier dialogue)
void install();
// Ajuste une fenêtre (dialogue) à l'écran : largeurs minimales imposées par le code ramenées à celle de l'écran,
// taille bornée, centrée
void fitToScreen(QWidget *window);
// Touche retour sur la première page : l'appli passe en arrière-plan (sans quitter : elle reçoit encore les messages
// tant qu'Android la laisse vivre)
void moveToBack();

} // namespace Phone
