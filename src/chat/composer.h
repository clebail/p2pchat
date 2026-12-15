#pragma once
#include "protocol.h"

#include <QPlainTextEdit>

#include <functional>
#include <optional>

class ComposerHighlighter;
class QMimeData;
class SpellChecker;

// Zone de saisie des messages, sur plusieurs lignes :
//  - Entrée envoie (returnPressed), Maj+Entrée va à la ligne ;
//  - la hauteur suit le texte, de 1 à MaxLines lignes (ascenseur au-delà) ;
//  - une image ou un fichier collé ou déposé n'est pas inséré : attachmentInserted le transmet ;
//  - le texte collé l'est sans mise en forme ;
//  - avec un correcteur (setSpellChecker), les mots inconnus sont soulignés, et le clic droit propose des
//    corrections et l'ajout au dictionnaire.
class Composer : public QPlainTextEdit
{
    Q_OBJECT
public:
    static constexpr int MaxLines = 6;

    explicit Composer(QWidget *parent = nullptr);

    // Avec le mot que le clavier est en train de composer (Android : il ne rejoint le texte qu'une fois validé, par
    // une espace ou la fermeture du clavier)
    QString text() const;
    void setText(const QString &text); // n'émet pas textEdited ; abandonne le mot en cours de composition
    // Texte indicatif, masqué pendant la composition d'un mot (Qt l'afficherait par-dessus : le champ est vide)
    void setPlaceholderText(const QString &text);
    int cursorPosition() const;
    void setCursorPosition(int position);
    void setMaxLength(int length) { m_maxLength = length; }
    int maxLength() const { return m_maxLength; }
    void setMinimumHeight(int h) { m_minHeight = h; } // hauteur d'une ligne, alignée sur les boutons
    int visibleLines() const; // lignes affichées (1 à MaxLines)
    // Liste de complétion (mentions) : ouverte, Entrée et Tab lui reviennent
    void setCompletionPopup(QWidget *popup) { m_popup = popup; }
    // Correcteur orthographique (nul ou sans dictionnaire : aucun soulignement) ; il doit rester valable
    void setSpellChecker(const SpellChecker *checker);
    void recheckSpelling(); // après un ajout au dictionnaire

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void returnPressed();
    void textEdited(const QString &text);    // modification faite par l'utilisateur (frappe, collage)
    void attachmentInserted(const QMimeData *mime); // image ou fichier collé ou déposé
    void wordAdded(const QString &word);            // « Ajouter au dictionnaire » (clic droit)

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    bool canInsertFromMimeData(const QMimeData *source) const override;
    void insertFromMimeData(const QMimeData *source) override;
    void resizeEvent(QResizeEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

private:
    void onTextChanged();
    void onCursorMoved();
    void withoutEditSignal(const std::function<void()> &f);
    std::optional<QPair<int, int>> misspelledAt(const QTextCursor &at) const; // (position, longueur) du mot
    void updateHeight();
    int heightForLines(int lines) const;
    int totalLines() const;

    int m_maxLength = Protocol::MaxTextLength;
    int m_minHeight = 0;
    QWidget *m_popup = nullptr;
    bool m_programmatic = false;
    QString m_preedit;     // mot en cours de composition
    bool m_changed = false; // textChanged reçu (cf. inputMethodEvent)
    QString m_placeholder;
    ComposerHighlighter *m_highlighter = nullptr;
};
