#include "dailydialog.h"

#include "chatstyle.h"
#include "conversation.h"
#include "scriptrules.h"

#include <QDateTime>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QTimer>
#include <QVBoxLayout>

DailyDialog::DailyDialog(Conversation &conversation, const QString &game, QWidget *parent)
    : QDialog(parent), m_conversation(&conversation), m_game(game),
      m_day(Daily::todayUtc(conversation.now()))
{
    m_layout = new QVBoxLayout(this);

    m_rules = new QLabel(this);
    m_rules->setTextFormat(Qt::PlainText); // écrit par le paquet : jamais lu comme du HTML
    m_rules->setWordWrap(true);
    m_rules->hide();
    m_layout->addWidget(m_rules);

    m_waiting = new QLabel(tr("Préparation de la partie…"), this);
    m_waiting->setAlignment(Qt::AlignCenter);
    m_waiting->setTextFormat(Qt::PlainText); // peut citer l'erreur du paquet
    m_waiting->setWordWrap(true);
    m_waiting->setMinimumHeight(240);
    m_layout->addWidget(m_waiting, 1);

    m_row = new QHBoxLayout;
    m_chrono = new QLabel(this);
    m_chrono->setTextFormat(Qt::PlainText); // le score est écrit par le paquet
    QFont big = ChatStyle::withSymbols(m_chrono->font()); // ✘ Pas trouvé
    big.setPointSizeF(big.pointSizeF() * 1.3);
    big.setBold(true);
    m_chrono->setFont(big);
    m_row->addWidget(m_chrono, 1);
    m_layout->addLayout(m_row);

    m_results = new QLabel(this);
    m_results->setTextFormat(Qt::RichText);
    m_results->setWordWrap(true);
    m_results->setFont(ChatStyle::withSymbols(m_results->font()));
    m_layout->addWidget(m_results);
    m_streak = new QLabel(this);
    m_streak->setTextFormat(Qt::RichText); // 🔥 en police d'émojis (cf. ChatStyle::emojiHtml)
    m_streak->setWordWrap(true);
    m_layout->addWidget(m_streak);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    m_layout->addWidget(buttons);

    m_timer = new QTimer(this);
    m_timer->setInterval(250);
    connect(m_timer, &QTimer::timeout, this, &DailyDialog::tick);
    connect(&conversation, &Conversation::dailyChanged, this, [this](const QString &changed) {
        if (changed == m_game)
            refresh();
    });
    conversation.prepareDaily(game);
}

void DailyDialog::setPlayArea(QWidget *area)
{
    m_area = area;
    m_area->hide();
    m_layout->insertWidget(m_layout->indexOf(m_waiting) + 1, m_area, 1);
}

void DailyDialog::addBelowActions(QWidget *widget)
{
    m_layout->insertWidget(m_layout->indexOf(m_row) + 1, widget);
}

void DailyDialog::setRules(const QString &rules)
{
    m_rules->setText(rules);
    m_rules->setVisible(!rules.isEmpty());
}

Conversation *DailyDialog::conversation() const
{
    return m_conversation;
}

Daily::Board *DailyDialog::board() const
{
    return m_conversation ? m_conversation->daily(m_game) : nullptr;
}

QString DailyDialog::scoreText(const Daily::Score &score) const
{
    return Conversation::formatDuration(score.ms);
}

void DailyDialog::refresh()
{
    if (m_conversation && m_shown && !board()) { // désinstallée, la fenêtre ouverte : la partie s'arrête là
        m_done = true;
        m_timer->stop();
        m_chrono->setText(tr("Cette app n'est plus installée : la partie s'arrête là."));
        return;
    }
    if (!m_conversation || !board() || !m_conversation->dailyReady(m_game))
        return; // dailyChanged nous rappellera
    // Pas de partie du jour : le paquet ne se charge pas, ou day a échoué (aucun résultat ne compte ce jour-là)
    const QString failed = board()->rules().dayError(m_day);
    if (!m_shown && !failed.isEmpty()) {
        m_waiting->setText(tr("L'app ne peut pas préparer la partie du jour : %1")
                               .arg(Apps::Package::displayText(failed, 300)));
        return;
    }
    if (!m_shown) {
        m_shown = true;
        m_waiting->hide();
        if (m_area)
            m_area->show();
        QString payload;
        if (m_conversation->dailyResult(m_game, m_day, &payload)) { // déjà jouée (ici ou sur un autre de nos postes)
            m_done = true;
            showPlayed(payload);
            showStatus(payload);
        } else {
            start();
            if (m_area)
                m_area->setFocus();
            m_conversation->startDaily(m_game, m_day, m_conversation->now());
            m_timer->start();
            tick();
        }
    }
    showResults();
}

void DailyDialog::showStatus(const QString &payload)
{
    const std::optional<Daily::Score> score = board()->rules().check(m_day, payload);
    QString text = !score          ? QString()
                   : score->solved ? tr("✔ Réussi : %1").arg(scoreText(*score))
                                   : tr("✘ Pas trouvé (%1)").arg(Conversation::formatDuration(score->ms));
    if (m_conversation->dailyPending(m_game))
        text += QStringLiteral(" · ") + tr("publié dès que le réseau sera prêt");
    m_chrono->setText(text);
}

void DailyDialog::showResults()
{
    Daily::Board *b = board();
    const Daily::PlayerOf playerOf = m_conversation->dailyPlayerOf();
    const QList<Daily::Result> results = b->results(m_day, playerOf);
    if (results.isEmpty()) {
        m_results->setText(tr("Personne n'a encore joué aujourd'hui."));
    } else {
        QString html = QStringLiteral("<b>%1</b><br>").arg(tr("Aujourd'hui"));
        const QString me = m_conversation->dailyPlayer();
        for (int i = 0; i < results.size(); ++i) {
            const Daily::Result &r = results[i];
            const QString who = r.player == me ? tr("Vous") : m_conversation->memberNick(r.author);
            const QString score = r.score.solved ? scoreText(r.score) : tr("pas trouvé");
            html += QStringLiteral("%1. %2 — %3<br>").arg(i + 1).arg(who.toHtmlEscaped(), score.toHtmlEscaped());
        }
        m_results->setText(html);
    }
    const int players = m_conversation->node().playerCount();
    const int streak = b->streak(m_day, players, playerOf);
    const int need = Daily::Board::needed(players);
    const int solved = int(std::count_if(results.cbegin(), results.cend(),
                                         [](const Daily::Result &r) { return r.score.solved; }));
    m_streak->setText(ChatStyle::emojiHtml(tr("🔥 Série collective : %n jour(s)", nullptr, streak)
                                           + QStringLiteral(" · ")
                                           + tr("aujourd'hui : %1/%2 pour la garder").arg(qMin(solved, need)).arg(need)));
}

void DailyDialog::tick()
{
    if (!m_conversation || m_done)
        return;
    const qint64 started = m_conversation->dailyStartedAt(m_game, m_day);
    if (started == 0)
        return; // plus de partie commencée (jeu désinstallé)
    m_chrono->setText(QStringLiteral("⏱ ")
                      + Conversation::formatDuration(m_conversation->now() - started));
}

bool DailyDialog::finish(const std::function<std::optional<QString>(qint64 ms)> &payloadFor)
{
    if (!m_conversation || m_done)
        return false;
    m_done = true;
    m_timer->stop();
    const qint64 ms = qBound<qint64>(1, m_conversation->now()
                                            - m_conversation->dailyStartedAt(m_game, m_day),
                                     Daily::MaxResultMs);
    const std::optional<QString> payload = payloadFor(ms);
    // Publié, il serait notre partie du jour sans compter pour personne : on la perdrait
    Daily::Board *b = board();
    if (!payload || !b || !b->score(m_day, *payload)) {
        m_chrono->setText(tr("Résultat non publié : l'app est en erreur. Votre partie reste en cours."));
        return false;
    }
    m_conversation->submitDaily(m_game, *payload);
    m_conversation->setDailyProgress(m_game, m_day, {}); // la partie en cours n'a plus lieu d'être
    showStatus(*payload);
    showResults();
    return true;
}
