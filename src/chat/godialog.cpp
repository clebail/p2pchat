#include "godialog.h"

#include "conversation.h"
#include "goview.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QDateTime>
#include <QHeaderView>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QRandomGenerator>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace {

constexpr int KindRole = Qt::UserRole + 1; // élément de la liste : tournoi ou partie

} // namespace

GoDialog::GoDialog(Conversation &conversation, const QString &matchId, QWidget *parent)
    : QDialog(parent), m_conversation(&conversation), m_current(matchId)
{
    setWindowTitle(tr("Go"));
    auto *root = new QHBoxLayout(this);

    auto *left = new QVBoxLayout;
    auto *create = new QHBoxLayout;
    auto *newChallenge = new QPushButton(tr("Nouveau défi…"), this);
    newChallenge->setObjectName("primary");
    connect(newChallenge, &QPushButton::clicked, this, &GoDialog::challenge);
    auto *newTournament = new QPushButton(tr("Nouveau tournoi…"), this);
    connect(newTournament, &QPushButton::clicked, this, &GoDialog::newTournament);
    create->addWidget(newChallenge);
    create->addWidget(newTournament);
    left->addLayout(create);
    m_list = new QListWidget(this);
    m_list->setMinimumWidth(240);
    m_list->setWordWrap(true);
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_refreshing || row < 0)
            return;
        m_current = m_list->item(row)->data(Qt::UserRole).toString();
        m_tournamentShown = m_list->item(row)->data(KindRole).toBool();
        m_hint->clear();
        showCurrent();
    });
    left->addWidget(m_list, 1);
    root->addLayout(left);

    m_stack = new QStackedWidget(this);
    root->addWidget(m_stack, 1);
    m_empty = new QLabel(tr("Aucune partie pour l'instant. Défiez un membre de la conversation, ou organisez un "
                            "tournoi : chacun joue quand il veut, coup par coup, et les autres membres peuvent suivre "
                            "les parties."),
                         m_stack);
    m_empty->setWordWrap(true);
    m_empty->setAlignment(Qt::AlignCenter);
    m_stack->addWidget(m_empty);

    // Une partie
    m_matchPanel = new QWidget(m_stack);
    m_stack->addWidget(m_matchPanel);
    auto *right = new QVBoxLayout(m_matchPanel);
    right->setContentsMargins(0, 0, 0, 0);
    m_title = new QLabel(this);
    m_title->setTextFormat(Qt::RichText); // noms échappés
    m_title->setAlignment(Qt::AlignCenter);
    right->addWidget(m_title);
    m_view = new GoView(this);
    connect(m_view, &GoView::pointClicked, this, [this](int point) {
        if (m_conversation)
            act(m_conversation->playGo(m_current, point));
    });
    right->addWidget(m_view, 1);
    m_status = new QLabel(this);
    m_status->setTextFormat(Qt::PlainText); // pseudos des membres : jamais interprétés
    m_status->setWordWrap(true);
    m_status->setAlignment(Qt::AlignCenter);
    right->addWidget(m_status);
    m_hint = new QLabel(this);
    m_hint->setTextFormat(Qt::PlainText);
    m_hint->setAlignment(Qt::AlignCenter);
    m_hint->setStyleSheet(QStringLiteral("color: #b3261e;"));
    right->addWidget(m_hint);
    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    m_accept = new QPushButton(tr("Accepter"), this);
    m_accept->setObjectName("primary");
    m_decline = new QPushButton(this);
    m_pass = new QPushButton(tr("Passer"), this);
    m_resign = new QPushButton(tr("Abandonner"), this);
    m_propose = new QPushButton(tr("Proposer ce décompte"), this);
    m_propose->setObjectName("primary");
    m_agree = new QPushButton(tr("Accepter ce décompte"), this);
    m_agree->setObjectName("primary");
    m_resume = new QPushButton(tr("Reprendre la partie"), this);
    m_claim = new QPushButton(this);
    m_claim->setObjectName("primary");
    for (QPushButton *b : {m_accept, m_decline, m_propose, m_agree, m_claim, m_pass, m_resume, m_resign})
        buttons->addWidget(b);
    buttons->addStretch();
    right->addLayout(buttons);

    // Un tournoi
    m_tournamentPanel = new QWidget(m_stack);
    m_stack->addWidget(m_tournamentPanel);
    auto *tl = new QVBoxLayout(m_tournamentPanel);
    tl->setContentsMargins(0, 0, 0, 0);
    m_tTitle = new QLabel(m_tournamentPanel);
    m_tTitle->setTextFormat(Qt::RichText); // nom échappé
    m_tTitle->setAlignment(Qt::AlignCenter);
    tl->addWidget(m_tTitle);
    m_tStatus = new QLabel(m_tournamentPanel);
    m_tStatus->setTextFormat(Qt::PlainText); // pseudos des membres
    m_tStatus->setWordWrap(true);
    m_tStatus->setAlignment(Qt::AlignCenter);
    tl->addWidget(m_tStatus);
    m_standings = new QTableWidget(0, 4, m_tournamentPanel);
    m_standings->setHorizontalHeaderLabels({tr("Rang"), tr("Joueur"), tr("Victoires"), tr("Parties jouées")});
    m_standings->verticalHeader()->hide();
    m_standings->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_standings->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_standings->setSelectionMode(QAbstractItemView::NoSelection);
    tl->addWidget(m_standings, 1);
    tl->addWidget(new QLabel(tr("Parties du tournoi (un clic pour l'ouvrir) :"), m_tournamentPanel));
    m_tMatches = new QListWidget(m_tournamentPanel);
    connect(m_tMatches, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        select(item->data(Qt::UserRole).toString(), false);
    });
    tl->addWidget(m_tMatches, 1);
    auto *tButtons = new QHBoxLayout;
    tButtons->addStretch();
    m_join = new QPushButton(tr("S'inscrire"), m_tournamentPanel);
    m_join->setObjectName("primary");
    m_leave = new QPushButton(tr("Se désinscrire"), m_tournamentPanel);
    m_start = new QPushButton(tr("Lancer le tournoi"), m_tournamentPanel);
    m_start->setObjectName("primary");
    m_cancel = new QPushButton(tr("Annuler le tournoi"), m_tournamentPanel);
    for (QPushButton *b : {m_join, m_leave, m_start, m_cancel})
        tButtons->addWidget(b);
    tButtons->addStretch();
    tl->addLayout(tButtons);
    connect(m_join, &QPushButton::clicked, this, [this] {
        if (m_conversation)
            act(m_conversation->joinGoTournament(m_current, true));
    });
    connect(m_leave, &QPushButton::clicked, this, [this] {
        if (m_conversation)
            act(m_conversation->joinGoTournament(m_current, false));
    });
    connect(m_start, &QPushButton::clicked, this, [this] {
        if (m_conversation
            && QMessageBox::question(this, tr("Lancer le tournoi"),
                                     tr("Lancer le tournoi avec les inscrits ? Toutes les parties commencent, plus "
                                        "personne ne peut s'inscrire."))
                   == QMessageBox::Yes)
            act(m_conversation->startGoTournament(m_current));
    });
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        if (m_conversation
            && QMessageBox::question(this, tr("Annuler le tournoi"), tr("Annuler ce tournoi ?")) == QMessageBox::Yes)
            act(m_conversation->cancelGoTournament(m_current));
    });

    connect(m_accept, &QPushButton::clicked, this, [this] {
        if (m_conversation)
            act(m_conversation->answerGo(m_current, true));
    });
    connect(m_decline, &QPushButton::clicked, this, [this] {
        if (m_conversation)
            act(m_conversation->answerGo(m_current, false));
    });
    connect(m_pass, &QPushButton::clicked, this, [this] {
        if (m_conversation)
            act(m_conversation->playGo(m_current, Go::Pass));
    });
    connect(m_resign, &QPushButton::clicked, this, [this] {
        if (m_conversation
            && QMessageBox::question(this, tr("Abandonner"), tr("Abandonner cette partie ? Votre adversaire gagne."))
                   == QMessageBox::Yes)
            act(m_conversation->resignGo(m_current));
    });
    connect(m_propose, &QPushButton::clicked, this, [this] {
        if (m_conversation)
            act(m_conversation->proposeGoCount(m_current, m_view->dead()));
    });
    connect(m_agree, &QPushButton::clicked, this, [this] {
        const Go::Match::Proposal *p = m_match.latestProposal(m_match.playerOf(
            Go::opponent(m_match.colorOf(m_conversation ? m_conversation->dailyPlayer() : QString()))));
        if (m_conversation && p)
            act(m_conversation->agreeGoCount(m_current, p->id));
    });
    connect(m_resume, &QPushButton::clicked, this, [this] {
        if (m_conversation
            && QMessageBox::question(this, tr("Reprendre la partie"),
                                     tr("Reprendre la partie plutôt que de s'accorder sur le décompte ? Le joueur qui "
                                        "n'a pas passé en dernier rejoue."))
                   == QMessageBox::Yes)
            act(m_conversation->resumeGo(m_current));
    });
    connect(m_claim, &QPushButton::clicked, this, [this] {
        if (m_conversation)
            act(m_conversation->claimGoTimeout(m_current));
    });
    // Le temps passe : délais et boutons à jour sans attendre un nouvel enregistrement
    auto *clock = new QTimer(this);
    clock->setInterval(60 * 1000);
    connect(clock, &QTimer::timeout, this, &GoDialog::updateCounting);
    clock->start();
    connect(m_view, &GoView::deadChanged, this, &GoDialog::updateCounting);
    connect(&conversation, &Conversation::goChanged, this, &GoDialog::refresh);

    resize(860, 600);
    refresh();
}

void GoDialog::select(const QString &id, bool tournament)
{
    m_current = id;
    m_tournamentShown = tournament;
    refresh();
}

QString GoDialog::tournamentName(const Go::Tournament &t, const QString &player) const
{
    QString n = m_conversation ? m_conversation->goPlayerName(t, player) : QString();
    if (!n.isEmpty() && player == m_conversation->dailyPlayer())
        n[0] = n[0].toUpper();
    return n;
}

QString GoDialog::tournamentSummary(const Go::Tournament &t) const
{
    QString state;
    switch (t.status) {
    case Go::Tournament::Status::Open:
        state = tr("inscriptions ouvertes (%n inscrit(s))", nullptr, int(t.entrants.size()));
        break;
    case Go::Tournament::Status::Cancelled:
        state = tr("annulé");
        break;
    case Go::Tournament::Status::Running:
        state = tr("en cours");
        break;
    case Go::Tournament::Status::Finished:
        state = tr("fini");
        break;
    }
    return QStringLiteral("🏆 %1\n%2×%2 · %3").arg(t.name, QString::number(t.size), state);
}

QString GoDialog::name(const Go::Match &m, const QString &player) const
{
    QString n = m_conversation ? m_conversation->goPlayerName(m, player) : QString();
    if (!n.isEmpty() && player == m_conversation->dailyPlayer())
        n[0] = n[0].toUpper(); // « Vous »
    return n;
}

QString GoDialog::summary(const Go::Match &m) const
{
    const QString me = m_conversation->dailyPlayer();
    const QString players = QStringLiteral("⚫ %1  ⚪ %2").arg(name(m, m.black), name(m, m.white));
    QString state;
    switch (m.status) {
    case Go::Match::Status::Proposed:
        state = m.opponent == me ? tr("défi reçu") : tr("en attente de réponse");
        break;
    case Go::Match::Status::Declined:
        state = tr("décliné");
        break;
    case Go::Match::Status::Playing:
        state = m.toMove() == me ? tr("à vous de jouer") : tr("coup %1").arg(m.moveIds.size() + 1);
        break;
    case Go::Match::Status::Counting:
        state = tr("décompte");
        break;
    case Go::Match::Status::Finished:
        state = m.playerOf(m.winner()) == me ? tr("gagnée") : m.colorOf(me) != Go::Stone::Empty ? tr("perdue")
                                                                                                : tr("finie");
        break;
    }
    return QStringLiteral("%1%2\n%3×%3 · %4")
        .arg(m.tournamentId.isEmpty() ? QString() : QStringLiteral("🏆 "), players, QString::number(m.game.size()),
             state);
}

QString GoDialog::status(const Go::Match &m) const
{
    const QString me = m_conversation->dailyPlayer();
    switch (m.status) {
    case Go::Match::Status::Proposed:
        return m.opponent == me ? tr("%1 vous défie : vous auriez les %2.")
                                      .arg(name(m, m.challenger),
                                           m.colorOf(me) == Go::Stone::Black ? tr("noirs (vous commencez)")
                                                                             : tr("blancs"))
                                : tr("En attente de la réponse de %1.").arg(name(m, m.opponent));
    case Go::Match::Status::Declined:
        return tr("Défi décliné ou retiré.");
    case Go::Match::Status::Playing: {
        const QString turn = m.toMove() == me ? tr("À vous de jouer.") : tr("Au tour de %1.").arg(name(m, m.toMove()));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const QString deadline =
            now > m.deadline()
                ? tr("Délai dépassé : %1 peut réclamer la victoire.")
                      .arg(name(m, m.playerOf(Go::opponent(m.game.toPlay()))))
                : tr("À jouer avant le %1.")
                      .arg(QLocale().toString(QDateTime::fromMSecsSinceEpoch(m.deadline()), QLocale::ShortFormat));
        return tr("%1 %2 Coup %3 · prisonniers : ⚫ %4, ⚪ %5")
            .arg(turn, deadline, QString::number(m.moveIds.size() + 1),
                 QString::number(m.game.prisoners(Go::Stone::Black)),
                 QString::number(m.game.prisoners(Go::Stone::White)));
    }
    case Go::Match::Status::Counting: {
        const Go::Game::Score s = m.game.score(m_view->dead());
        const QString score = tr("⚫ %1, ⚪ %2 (komi compris)")
                                  .arg(Conversation::formatPoints(s.black), Conversation::formatPoints(s.white));
        if (m.colorOf(me) == Go::Stone::Empty)
            return tr("Décompte en cours. Dernière proposition : %1.").arg(score);
        const QString other = m.playerOf(Go::opponent(m.colorOf(me)));
        const Go::Match::Proposal *theirs = m.latestProposal(other);
        if (theirs && theirs->dead == m_view->dead())
            return tr("%1 propose ce décompte : acceptez-le, ou marquez autrement les groupes morts et proposez le "
                      "vôtre. %2.")
                .arg(name(m, other), score);
        return tr("Décompte : cliquez sur les groupes morts pour les marquer, puis proposez ce décompte à votre "
                  "adversaire. %1.")
            .arg(score);
    }
    case Go::Match::Status::Finished: {
        if (m.end == Go::Match::End::Timeout) {
            const QString loser = m.playerOf(m.loser), winner = m.playerOf(m.winner());
            return loser == me    ? tr("Délai dépassé : vous perdez.")
                   : winner == me ? tr("Délai dépassé : %1 n'a pas joué à temps, vous gagnez.").arg(name(m, loser))
                                  : tr("Délai dépassé : %1 n'a pas joué à temps, %2 gagne.").arg(name(m, loser), name(m, winner));
        }
        if (m.end == Go::Match::End::Count) {
            const QString score = tr("⚫ %1, ⚪ %2")
                                      .arg(Conversation::formatPoints(m.score.black),
                                           Conversation::formatPoints(m.score.white));
            const QString margin = Conversation::formatPoints(m.score.marginHalves());
            const QString winner = m.playerOf(m.winner());
            return winner == me ? tr("Vous gagnez de %1 points (%2).").arg(margin, score)
                                : tr("%1 gagne de %2 points (%3).").arg(name(m, winner), margin, score);
        }
        const QString loser = m.playerOf(m.loser), winner = m.playerOf(m.winner());
        if (loser == me)
            return tr("Vous abandonnez : %1 gagne.").arg(name(m, winner));
        if (winner == me)
            return tr("%1 abandonne : vous gagnez.").arg(name(m, loser));
        return tr("%1 abandonne : %2 gagne.").arg(name(m, loser), name(m, winner));
    }
    }
    return {};
}

void GoDialog::refresh()
{
    if (!m_conversation)
        return;
    const QList<Go::Match> matches = m_conversation->goMatches();
    const QList<Go::Tournament> tournaments = m_conversation->goTournaments();
    m_refreshing = true;
    m_list->clear();
    int row = -1;
    for (const Go::Tournament &t : tournaments) {
        auto *item = new QListWidgetItem(tournamentSummary(t), m_list);
        item->setData(Qt::UserRole, t.id);
        item->setData(KindRole, true);
        if (m_tournamentShown && t.id == m_current)
            row = m_list->count() - 1;
    }
    for (const Go::Match &m : matches) {
        auto *item = new QListWidgetItem(summary(m), m_list);
        item->setData(Qt::UserRole, m.id);
        item->setData(KindRole, false);
        if (!m_tournamentShown && m.id == m_current)
            row = m_list->count() - 1;
    }
    if (row < 0 && m_list->count() > 0) {
        row = 0;
        m_current = m_list->item(0)->data(Qt::UserRole).toString();
        m_tournamentShown = m_list->item(0)->data(KindRole).toBool();
    }
    m_list->setCurrentRow(row);
    m_refreshing = false;
    showCurrent();
}

void GoDialog::showCurrent()
{
    if (m_tournamentShown)
        showTournament();
    else
        showMatch();
}

void GoDialog::showTournament()
{
    const Go::Tournament t = m_conversation ? m_conversation->goTournament(m_current) : Go::Tournament();
    if (t.id.isEmpty()) {
        m_stack->setCurrentWidget(m_empty);
        return;
    }
    m_stack->setCurrentWidget(m_tournamentPanel);
    const QString me = m_conversation->dailyPlayer();
    m_tTitle->setText(tr("<b>🏆 %1</b> · %2×%2 · %n jour(s) par coup", nullptr, t.moveDays)
                          .arg(t.name.toHtmlEscaped(), QString::number(t.size)));
    const bool open = t.status == Go::Tournament::Status::Open;
    const bool organizer = t.organizer == me;
    switch (t.status) {
    case Go::Tournament::Status::Open:
        m_tStatus->setText(
            organizer ? tr("Vous organisez ce tournoi. Lancez-le quand au moins %1 joueurs sont inscrits (%2 au plus) : "
                           "chacun rencontre tous les autres.")
                            .arg(Go::MinPlayers)
                            .arg(Go::MaxPlayers)
                      : tr("Organisé par %1. Inscrivez-vous : chaque joueur rencontre tous les autres, une victoire "
                           "vaut un point.")
                            .arg(tournamentName(t, t.organizer)));
        break;
    case Go::Tournament::Status::Cancelled:
        m_tStatus->setText(tr("Tournoi annulé."));
        break;
    case Go::Tournament::Status::Running:
        m_tStatus->setText(tr("En cours : %1 parties, toutes en même temps.").arg(t.matchIds.size()));
        break;
    case Go::Tournament::Status::Finished: {
        QStringList names;
        for (const QString &w : t.winners)
            names << tournamentName(t, w);
        m_tStatus->setText(tr("Tournoi fini. Vainqueur : %1.").arg(names.join(QStringLiteral(", "))));
        break;
    }
    }

    // Classement (inscrits, avant le lancement)
    QList<Go::Tournament::Standing> rows = t.standings;
    if (rows.isEmpty())
        for (const QString &p : open ? t.entrants : t.players)
            rows.append({p, 0, 0, 0});
    m_standings->setRowCount(int(rows.size()));
    for (int i = 0; i < rows.size(); ++i) {
        const bool ranked = !t.standings.isEmpty();
        const int rank = ranked && i > 0 && rows[i].points == rows[i - 1].points ? 0 : i + 1;
        const QStringList cells{ranked ? (rank ? QString::number(rank) : QStringLiteral("=")) : QString(),
                                tournamentName(t, rows[i].player),
                                ranked ? QString::number(rows[i].points) : QString(),
                                ranked ? QString::number(rows[i].played) : QString()};
        for (int c = 0; c < cells.size(); ++c)
            m_standings->setItem(i, c, new QTableWidgetItem(cells[c]));
    }
    m_tMatches->clear();
    const QList<Go::Match> all = m_conversation->goMatches();
    for (const QString &id : t.matchIds)
        for (const Go::Match &m : all)
            if (m.id == id) {
                auto *item = new QListWidgetItem(summary(m).replace(QLatin1Char('\n'), QStringLiteral(" · ")), m_tMatches);
                item->setData(Qt::UserRole, m.id);
            }
    m_join->setVisible(open && !organizer && !t.entrants.contains(me));
    m_leave->setVisible(open && !organizer && t.entrants.contains(me));
    m_start->setVisible(open && organizer);
    m_start->setEnabled(t.entrants.size() >= Go::MinPlayers);
    m_cancel->setVisible(open && organizer);
}

void GoDialog::showMatch()
{
    m_match = m_conversation ? m_conversation->goMatch(m_current) : Go::Match();
    const Go::Match &m = m_match;
    const bool shown = !m.id.isEmpty();
    m_stack->setCurrentWidget(shown ? m_matchPanel : m_empty);
    const QString me = shown ? m_conversation->dailyPlayer() : QString();
    const bool proposed = m.status == Go::Match::Status::Proposed;
    const bool player = shown && m.colorOf(me) != Go::Stone::Empty;
    m_accept->setVisible(proposed && m.opponent == me);
    m_decline->setVisible(proposed && player);
    m_decline->setText(m.challenger == me ? tr("Retirer le défi") : tr("Décliner"));
    m_pass->setVisible(m.status == Go::Match::Status::Playing && m.toMove() == me);
    m_resign->setVisible(player
                         && (m.status == Go::Match::Status::Playing || m.status == Go::Match::Status::Counting));
    if (!shown) {
        updateCounting();
        return;
    }
    QString title = tr("<b>⚫ %1</b> contre <b>⚪ %2</b> · %3×%3")
                        .arg(name(m, m.black).toHtmlEscaped(), name(m, m.white).toHtmlEscaped())
                        .arg(m.game.size());
    if (!m.tournamentId.isEmpty())
        title = QStringLiteral("🏆 %1 · ").arg(m_conversation->goTournament(m.tournamentId).name.toHtmlEscaped())
                + title;
    m_title->setText(title);
    m_view->setGame(m.game);
    m_view->setInteractive(m.status == Go::Match::Status::Playing && m.toMove() == me);
    const bool counting = m.status == Go::Match::Status::Counting;
    const bool counted = m.status == Go::Match::Status::Finished && m.end == Go::Match::End::Count;
    m_view->setCounting(counting || counted);
    m_view->setMarking(counting && player);
    if (counted) {
        m_view->setDead(m.dead);
    } else if (!counting) {
        m_view->setDead({});
        m_markedFor.clear();
    } else {
        // Marquage de départ : la dernière proposition de l'adversaire, sinon la nôtre (à chaque nouvelle proposition,
        // pas à chaque rafraîchissement : le marquage en cours n'est pas perdu)
        QString signature = m.id + QLatin1Char('|') + m.lastMoveId();
        for (const Go::Match::Proposal &p : m.proposals)
            signature += QLatin1Char('|') + p.id;
        if (signature != m_markedFor) {
            m_markedFor = signature;
            const Go::Match::Proposal *p =
                player ? m.latestProposal(m.playerOf(Go::opponent(m.colorOf(me)))) : nullptr;
            if (!p)
                p = player ? m.latestProposal(me) : (m.proposals.isEmpty() ? nullptr : &m.proposals.last());
            m_view->setDead(p ? p->dead : QSet<int>());
        }
    }
    updateCounting();
}

void GoDialog::updateCounting()
{
    const Go::Match &m = m_match;
    const QString me = m_conversation ? m_conversation->dailyPlayer() : QString();
    const bool counting = !m.id.isEmpty() && m.status == Go::Match::Status::Counting
                          && m.colorOf(me) != Go::Stone::Empty;
    const Go::Match::Proposal *theirs =
        counting ? m.latestProposal(m.playerOf(Go::opponent(m.colorOf(me)))) : nullptr;
    const Go::Match::Proposal *ours = counting ? m.latestProposal(me) : nullptr;
    const QSet<int> marked = m_view->dead();
    const bool agreeable = theirs && theirs->dead == marked;
    m_agree->setVisible(agreeable);
    m_propose->setVisible(counting && !agreeable);
    const bool proposed = ours && ours->dead == marked;
    m_propose->setEnabled(!proposed);
    m_propose->setText(proposed ? tr("Proposé : en attente de %1").arg(name(m, m.playerOf(Go::opponent(m.colorOf(me)))))
                                : tr("Proposer ce décompte"));
    m_resume->setVisible(counting);
    QString cite;
    const bool claimable =
        !m.id.isEmpty() && m.timeoutClaim(me, QDateTime::currentMSecsSinceEpoch(), &cite);
    m_claim->setVisible(claimable);
    m_claim->setText(m.status == Go::Match::Status::Counting ? tr("Clore avec mon décompte")
                                                             : tr("Réclamer la victoire"));
    if (claimable && counting)
        m_propose->setVisible(false); // déjà proposé, resté sans réponse
    if (!m.id.isEmpty())
        m_status->setText(status(m));
}

void GoDialog::act(bool published)
{
    m_hint->setText(published ? QString() : tr("Impossible pour l'instant : réseau pas prêt, ou coup plus permis."));
    refresh();
}

void GoDialog::challenge()
{
    if (!m_conversation)
        return;
    const QList<QPair<QString, QString>> opponents = m_conversation->goOpponents();
    if (opponents.isEmpty()) {
        QMessageBox::information(this, tr("Nouveau défi"), tr("Personne d'autre dans cette conversation à défier."));
        return;
    }
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Nouveau défi"));
    auto *form = new QFormLayout(&dlg);
    auto *who = new QComboBox(&dlg);
    for (const auto &[player, nick] : opponents)
        who->addItem(nick, player);
    auto *size = new QComboBox(&dlg);
    size->addItem(tr("9×9 (une partie courte)"), 9);
    size->addItem(tr("13×13"), 13);
    size->addItem(tr("19×19 (une longue partie)"), 19);
    auto *color = new QComboBox(&dlg);
    color->addItem(tr("Au hasard"), 0);
    color->addItem(tr("Noirs (vous commencez)"), int(Go::Stone::Black));
    color->addItem(tr("Blancs (avec 7,5 points de komi)"), int(Go::Stone::White));
    form->addRow(tr("Adversaire"), who);
    form->addRow(tr("Goban"), size);
    form->addRow(tr("Vos pierres"), color);
    auto *days = new QComboBox(&dlg);
    for (int d : {1, 3, 7})
        days->addItem(tr("%n jour(s)", nullptr, d), d);
    days->setCurrentIndex(1);
    days->setToolTip(tr("Passé ce délai sans jouer, l'adversaire peut réclamer la victoire."));
    form->addRow(tr("Délai par coup"), days);
    auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    box->button(QDialogButtonBox::Ok)->setText(tr("Défier"));
    connect(box, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(box);
    if (dlg.exec() != QDialog::Accepted || !m_conversation)
        return;
    int c = color->currentData().toInt();
    if (c == 0)
        c = int(QRandomGenerator::global()->bounded(2) == 0 ? Go::Stone::Black : Go::Stone::White);
    const QString id =
        m_conversation->challengeGo(who->currentData().toString(), size->currentData().toInt(), Go::Stone(c),
                                    days->currentData().toInt());
    if (!id.isEmpty()) {
        m_current = id;
        m_tournamentShown = false;
    }
    act(!id.isEmpty());
}

void GoDialog::newTournament()
{
    if (!m_conversation)
        return;
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Nouveau tournoi"));
    auto *form = new QFormLayout(&dlg);
    auto *title = new QLineEdit(&dlg);
    title->setMaxLength(Go::MaxNameLength);
    title->setText(tr("Tournoi de %1").arg(QLocale().standaloneMonthName(QDate::currentDate().month())));
    auto *size = new QComboBox(&dlg);
    size->addItem(tr("9×9 (une partie courte)"), 9);
    size->addItem(tr("13×13"), 13);
    size->addItem(tr("19×19 (une longue partie)"), 19);
    auto *days = new QComboBox(&dlg);
    for (int d : {1, 3, 7})
        days->addItem(tr("%n jour(s)", nullptr, d), d);
    days->setCurrentIndex(1);
    form->addRow(tr("Nom"), title);
    form->addRow(tr("Goban"), size);
    form->addRow(tr("Délai par coup"), days);
    form->addRow(new QLabel(tr("Les membres s'inscrivent, puis vous lancez le tournoi : chacun rencontre tous les "
                               "autres (%1 joueurs au plus), une victoire vaut un point.")
                                .arg(Go::MaxPlayers),
                            &dlg));
    auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    box->button(QDialogButtonBox::Ok)->setText(tr("Organiser"));
    connect(box, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(box);
    if (dlg.exec() != QDialog::Accepted || !m_conversation)
        return;
    const QString id = m_conversation->createGoTournament(title->text(), size->currentData().toInt(),
                                                          days->currentData().toInt());
    if (!id.isEmpty()) {
        m_current = id;
        m_tournamentShown = true;
    }
    act(!id.isEmpty());
}
