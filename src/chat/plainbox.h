#pragma once
#include <QMessageBox>

// Boîtes de message en texte brut. QMessageBox devine sinon le format (Qt::AutoText) : un pseudo, un nom de fichier
// ou un texte de paquet qui ressemble à du HTML serait mis en forme, et un lien y serait ouvert d'un clic, hors de Tor.
// Les mêmes signatures que les fonctions statiques de QMessageBox ; celles-ci ne restent que pour du HTML voulu, dont
// chaque morceau venu d'ailleurs est échappé (toHtmlEscaped).
namespace PlainBox {

QMessageBox::StandardButton information(QWidget *parent, const QString &title, const QString &text,
                                        QMessageBox::StandardButtons buttons = QMessageBox::Ok,
                                        QMessageBox::StandardButton defaultButton = QMessageBox::NoButton);
QMessageBox::StandardButton warning(QWidget *parent, const QString &title, const QString &text,
                                    QMessageBox::StandardButtons buttons = QMessageBox::Ok,
                                    QMessageBox::StandardButton defaultButton = QMessageBox::NoButton);
QMessageBox::StandardButton critical(QWidget *parent, const QString &title, const QString &text,
                                     QMessageBox::StandardButtons buttons = QMessageBox::Ok,
                                     QMessageBox::StandardButton defaultButton = QMessageBox::NoButton);
QMessageBox::StandardButton question(QWidget *parent, const QString &title, const QString &text,
                                     QMessageBox::StandardButtons buttons = QMessageBox::Yes | QMessageBox::No,
                                     QMessageBox::StandardButton defaultButton = QMessageBox::NoButton);

} // namespace PlainBox
