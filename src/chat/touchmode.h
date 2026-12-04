#pragma once

// Écran tactile de téléphone (Android ; ailleurs, P2P_PHONE=1 dans l'environnement pour l'essayer) : interface pour
// téléphone (cf. src/app/phone.h), apps en plein écran, appui long pour le clic droit.
namespace TouchMode {

bool enabled();
void setEnabled(bool on); // tests

} // namespace TouchMode
