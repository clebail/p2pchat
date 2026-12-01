#include "lettrodialog.h"

#include "conversation.h"
#include "lettroview.h"
#include "spellchecker.h"

#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QTimer>

LettroDialog::LettroDialog(Conversation &conversation, QWidget *parent)
    : DailyDialog(conversation, QString::fromLatin1(Lettro::GameName),
                  tr("Lettro du %1")
                      .arg(QLocale().toString(Daily::todayUtc(QDateTime::currentMSecsSinceEpoch()),
                                              QLocale::LongFormat)),
                  tr("Trouvez le mot du jour (5 lettres) en 6 essais au plus. Après chaque essai : en vert, la lettre "
                     "est bien placée ; en jaune, elle est dans le mot mais ailleurs ; en gris, elle n'y est pas. "
                     "Accents ignorés."),
                  parent)
{
    // Dictionnaire français, s'il est installé : chargé une fois pour cette fenêtre
    if (SpellChecker::supported()) {
        const QString dic = SpellChecker::findDictionary("fr");
        if (!dic.isEmpty()) {
            m_spell = std::make_unique<SpellChecker>();
            if (!m_spell->load(dic))
                m_spell.reset();
        }
    }
    m_view = new LettroView(this);
    const SpellChecker *spell = m_spell.get();
    m_view->setValidator([spell](const QString &guess) { return known(spell, guess); });
    setPlayArea(m_view);
    m_hint = new QLabel(this);
    actionRow()->addWidget(m_hint);
    connect(m_view, &LettroView::rejected, this, [this](const QString &reason) {
        m_hint->setText(reason);
        QTimer::singleShot(2500, m_hint, [this, reason] {
            if (m_hint->text() == reason)
                m_hint->clear();
        });
    });
    connect(m_view, &LettroView::accepted, this, [this] {
        m_hint->clear();
        // Partie en cours : gardée si on ferme la fenêtre (finie : finish() l'efface)
        Conversation *c = DailyDialog::conversation();
        if (c && !m_view->finishedGame())
            c->setDailyProgress(QString::fromLatin1(Lettro::GameName), day(), m_view->guesses().join(QLatin1Char(',')));
    });
    connect(m_view, &LettroView::finished, this, [this](bool) {
        m_view->setReadOnly(true);
        const QStringList guesses = m_view->guesses();
        finish([guesses](qint64 ms) { return Lettro::encodeResult(guesses, ms); });
        reveal();
    });
    resize(420, 720);
    refresh();
}

LettroDialog::~LettroDialog() = default;

bool LettroDialog::known(const SpellChecker *spell, const QString &guess)
{
    if (!spell || !spell->isLoaded())
        return true;
    const QString lower = guess.toLower();
    if (spell->isCorrect(lower))
        return true;
    // Le dictionnaire veut les accents (« école ») : une suggestion qui redonne le même mot sans eux suffit
    for (const QString &s : spell->suggestions(lower, 10))
        if (Lettro::normalize(s) == guess)
            return true;
    return false;
}

void LettroDialog::start()
{
    m_view->setWord(static_cast<Lettro::Rules &>(board()->rules()).word(day()));
    // Partie commencée plus tôt (fenêtre fermée, application relancée) : ses essais, s'ils sont lisibles
    const QString saved = conversation()->dailyProgress(QString::fromLatin1(Lettro::GameName), day());
    QStringList guesses;
    for (const QString &g : saved.split(QLatin1Char(','), Qt::SkipEmptyParts))
        if (Lettro::normalize(g) == g && guesses.size() < Lettro::MaxGuesses - 1)
            guesses << g;
    m_view->setGuesses(guesses);
    if (m_view->finishedGame()) // le mot parmi eux : ne devrait pas arriver (seules les parties pas finies sont gardées)
        m_view->setGuesses({});
}

void LettroDialog::showPlayed(const QString &payload)
{
    m_view->setWord(static_cast<Lettro::Rules &>(board()->rules()).word(day()));
    QStringList guesses;
    qint64 ms = 0;
    if (Lettro::decodeResult(payload, &guesses, &ms))
        m_view->setGuesses(guesses);
    m_view->setReadOnly(true);
    reveal();
}

QString LettroDialog::scoreText(const Daily::Score &score) const
{
    return tr("%1/%2 · %3").arg(score.rank).arg(Lettro::MaxGuesses).arg(Conversation::formatDuration(score.ms));
}

void LettroDialog::reveal()
{
    m_hint->setText(tr("Le mot : %1").arg(static_cast<Lettro::Rules &>(board()->rules()).word(day())));
}
