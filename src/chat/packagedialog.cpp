#include "packagedialog.h"
#include "touchmode.h"

#include "chatstyle.h"
#include "appsession.h"
#include "appview.h"
#include "package.h"
#include "script.h"
#include "plainbox.h"
#include "theme.h"

#include <QComboBox>
#include <QDate>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QScopeGuard>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace {

constexpr int IdRole = Qt::UserRole;
constexpr int MaxText = 2000;        // caractères d'un texte de la page
constexpr int MaxProgress = 1 << 16; // caractères gardés sur ce poste (save)

QString textOf(const QJsonValue &v)
{
    return v.toVariant().toString().left(MaxText);
}

QLabel *plainLabel(const QString &text, QWidget *parent) // écrit par le paquet : jamais lu comme du HTML
{
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    return label;
}

} // namespace

PackageDialog::PackageDialog(PackageHost &host, const Apps::Package &package, QWidget *parent)
    : QDialog(parent), m_host(&host),
      m_session(std::make_unique<AppSession>([this](const QString &error) { showHint(error); }))
{
    setWindowTitle(package.icon.isEmpty() ? package.name : package.icon + QLatin1Char(' ') + package.name);
    if (!package.icon.isEmpty())
        setWindowIcon(ChatStyle::emojiIcon(package.icon));
    auto *layout = new QVBoxLayout(this);
    auto *splitter = new QSplitter(this);
    layout->addWidget(splitter, 1);

    // À gauche : les éléments du jeu (parties, tournois…) et ses boutons
    auto *left = new QWidget(splitter);
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    m_sidebar = new QListWidget(left);
    m_sidebar->setObjectName(QStringLiteral("sidebar"));
    m_sidebar->setWordWrap(true);
    m_sidebar->setMinimumWidth(240);
    m_sidebar->setFocusPolicy(Qt::NoFocus); // les flèches vont à la scène, pas à la liste (qui reste cliquable)
    leftLayout->addWidget(m_sidebar, 1);
    m_sidebarButtons = new ButtonRow(this, MaxSidebarButtons, [this](const QString &id) { input({{"click", id}}); });
    leftLayout->addLayout(m_sidebarButtons);
    connect(m_sidebar, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        // Au tour suivant : la page qui suit refait la liste, pas pendant son propre signal
        if (!m_rendering && item && !item->data(IdRole).toString().isEmpty())
            QTimer::singleShot(0, this, [this, id = item->data(IdRole).toString()] { input({{"select", id}}); });
    });

    // À droite : le panneau de l'élément choisi ; la scène est gardée d'une page à l'autre (focus, survol)
    auto *right = new QWidget(splitter);
    m_mainLayout = new QVBoxLayout(right);
    m_mainLayout->setContentsMargins(0, 0, 0, 0);
    m_scene = new AppView(right);
    m_scene->hide();
    AppSession::connectView(m_scene, this, [this](const QJsonObject &event) { input(event); });
    splitter->setStretchFactor(1, 1);
    if (TouchMode::enabled()) { // téléphone : la liste au-dessus, sur une petite hauteur ; la scène prend le reste
        splitter->setOrientation(Qt::Vertical);
        m_sidebar->setMinimumWidth(0);
        splitter->setStretchFactor(0, 0);
        splitter->setSizes({fontMetrics().height() * 8, 10000});
    }

    m_hint = new QLabel(this);
    m_hint->setTextFormat(Qt::PlainText);
    m_hint->setWordWrap(true);
    m_hint->setStyleSheet(QStringLiteral("color: %1;").arg(Theme::hex(Theme::colors().error)));
    layout->addWidget(m_hint);
    m_notice = new QLabel(this);
    m_notice->setObjectName(QStringLiteral("notice"));
    m_notice->setTextFormat(Qt::PlainText);
    m_notice->setWordWrap(true);
    m_notice->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(m_notice);
    auto refreshNotice = [this] {
        const QString text = m_host ? m_host->notice() : QString();
        m_notice->setText(text);
        m_notice->setVisible(!text.isEmpty());
    };
    refreshNotice();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    m_tick = new QTimer(this); // délais, chrono : l'heure avance
    m_tick->setInterval(60 * 1000);
    connect(m_tick, &QTimer::timeout, this, [this] { input({{"tick", true}}); });
    m_tick->start();
    // État reconstitué à nouveau : le jeu peut mettre sa vue à jour (puis la page est refaite)
    connect(&host, &PackageHost::changed, this, [this, refreshNotice] {
        refreshNotice();
        input({{"changed", true}});
    });
    // Désinstallée (ou remplacée par une autre version) pendant que la fenêtre est ouverte : la page reste, figée
    connect(&host, &QObject::destroyed, this, [this] {
        m_tick->stop();
        m_notice->setText(tr("Cette app n'est plus installée (ou une autre version l'a remplacée) : rouvrez-la "
                             "depuis le menu 🧩."));
        m_notice->show();
    });

    if (!m_session->load(&package))
        return;
    m_session->setContextSource([this] { return context(); }); // l'heure, la partie gardée… à chaque appel
    m_scene->setAssets(package.assets);
    QJsonValue view;
    if (m_host && call(QStringLiteral("start"), {m_host->state()}, &view))
        m_view = view.toObject();
    if (TouchMode::enabled())
        setWindowState(windowState() | Qt::WindowMaximized); // tout l'écran : la scène aussi grande que possible
    else
        resize(860, 600);
    input({{"changed", true}}); // comme à chaque nouvel état : la vue suit, la page est faite
}

PackageDialog::~PackageDialog() = default;

QString PackageDialog::error() const
{
    return m_session->error();
}

QJsonObject PackageDialog::context() const
{
    QJsonObject ctx = m_host ? m_host->context() : QJsonObject();
    if (m_host)
        ctx.insert(QStringLiteral("progress"), m_host->progress());
    if (!ctx.contains(QStringLiteral("lang"))) // l'hôte la donne déjà (cf. PackageApp::context)
        ctx.insert(QStringLiteral("lang"), Apps::Package::uiLanguage());
    ctx.insert(QStringLiteral("monthName"), QLocale().standaloneMonthName(QDate::currentDate().month()));
    return ctx;
}

bool PackageDialog::call(const QString &function, const QJsonArray &args, QJsonValue *result)
{
    return m_host && m_session->call(function, args, result); // l'erreur est montrée (cf. showHint)
}

void PackageDialog::input(const QJsonObject &event)
{
    const bool tick = event.contains(QStringLiteral("tick")), changed = event.contains(QStringLiteral("changed"));
    const bool result = event.contains(QStringLiteral("result")), gesture = !tick && !changed && !result;
    if ((tick || changed) && m_depth > 0)
        return; // pendant un autre événement (formulaire ouvert, action en cours) : le suivant suffira
    if (!m_host)
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (gesture) {
        m_gestureAt = now;
        m_mayUse = true;
    } else if (tick && now - m_gestureAt > GestureMs) {
        m_mayUse = false;
    }
    ++m_depth;
    const auto leave = qScopeGuard([this] { --m_depth; });
    QJsonValue answer;
    if (!m_host || !call(QStringLiteral("input"), {m_host->state(), m_view, event}, &answer))
        return;
    const QJsonObject r = answer.toObject();
    if (r.value(QStringLiteral("view")).isObject())
        m_view = r.value(QStringLiteral("view")).toObject();
    if (r.contains(QStringLiteral("save")) && m_host) {
        const QString progress = r.value(QStringLiteral("save")).toString().left(MaxProgress);
        if (progress != m_host->progress())
            m_host->setProgress(progress);
    }
    showHint(textOf(r.value(QStringLiteral("hint"))));
    render();
    if (!event.contains(QStringLiteral("tick")) && !event.contains(QStringLiteral("changed")))
        focusScene(); // pas à chaque seconde du chrono : le clavier peut être sur un bouton (Tab)
    // Un formulaire ou une action : seulement pour un geste du joueur (cf. GestureMs), une seule fois
    const bool forPlayer = !changed && !result;
    if (r.value(QStringLiteral("form")).isObject() && forPlayer && m_mayUse) {
        m_mayUse = false;
        showForm(r.value(QStringLiteral("form")).toObject());
    }
    if (r.value(QStringLiteral("act")).isObject() && forPlayer && m_mayUse && m_host) {
        m_mayUse = false;
        const QJsonObject request = r.value(QStringLiteral("act")).toObject();
        const QString round = m_host->act(request);
        input({{"result", QJsonObject{{"ok", !round.isEmpty()}, {"round", round}, {"request", request}}}});
        if (round.isEmpty() && m_hint->text().isEmpty()) // après le résultat : le jeu peut l'expliquer lui-même
            showHint(tr("Impossible pour l'instant : pas de réseau, ou action refusée."));
    }
}

void PackageDialog::showHint(const QString &hint)
{
    m_hint->setText(hint);
    m_hint->setVisible(!hint.isEmpty());
}

void PackageDialog::render()
{
    QJsonValue page;
    if (!m_host || !call(QStringLiteral("page"), {m_host->state(), m_view}, &page))
        return;
    m_page = page.toObject();
    const int tick = m_page.contains(QStringLiteral("tick"))
                         ? qBound(MinTickMs, m_page.value(QStringLiteral("tick")).toInt(60 * 1000), 60 * 1000)
                         : 60 * 1000;
    if (m_tick->interval() != tick)
        m_tick->start(tick);
    m_rendering = true;
    renderSidebar(m_page.value(QStringLiteral("sidebar")).toObject());
    renderMain(m_page.value(QStringLiteral("main")).toArray());
    m_rendering = false;
}

void PackageDialog::focusScene()
{
    // Le clavier va à la scène affichée (flèches, Entrée…), même après un clic sur un bouton ou dans la liste
    if (!m_scene->isHidden())
        m_scene->setFocus(Qt::OtherFocusReason);
}

void PackageDialog::showEvent(QShowEvent *e)
{
    QDialog::showEvent(e);
    focusScene();
}

void PackageDialog::renderSidebar(const QJsonObject &sidebar)
{
    if (sidebar == m_sidebarShown && m_sidebar->count() > 0)
        return;
    m_sidebarShown = sidebar;
    m_sidebar->clear();
    const QString selected = sidebar.value(QStringLiteral("selected")).toString();
    QString group;
    int count = 0;
    for (const QJsonValue &v : sidebar.value(QStringLiteral("items")).toArray()) {
        if (++count > MaxItems)
            break;
        const QJsonObject o = v.toObject();
        const QString g = textOf(o.value(QStringLiteral("group")));
        if (!g.isEmpty() && g != group) { // en-tête de groupe : ni choisi, ni cliquable
            group = g;
            auto *header = new QListWidgetItem(g, m_sidebar);
            QFont f = header->font();
            f.setBold(true);
            header->setFont(f);
            header->setFlags(Qt::ItemIsEnabled); // ni choisi, ni grisé
        }
        const QString subtitle = textOf(o.value(QStringLiteral("subtitle")));
        auto *item = new QListWidgetItem(textOf(o.value(QStringLiteral("title")))
                                             + (subtitle.isEmpty() ? QString() : QLatin1Char('\n') + subtitle),
                                         m_sidebar);
        item->setData(IdRole, textOf(o.value(QStringLiteral("id"))));
    }
    // Choisi une fois la liste remplie (sinon, sa hauteur est mal calculée)
    for (int i = 0; i < m_sidebar->count(); ++i)
        if (!selected.isEmpty() && m_sidebar->item(i)->data(IdRole).toString() == selected)
            m_sidebar->setCurrentRow(i);
    m_sidebarButtons->setButtons(sidebar.value(QStringLiteral("buttons")).toArray());
}

void PackageDialog::renderMain(const QJsonArray &blocks)
{
    // Mêmes blocs, la scène mise à part : seule la scène change (les boutons restent sous le pointeur)
    QJsonArray withoutScene;
    QJsonObject scene;
    for (const QJsonValue &v : blocks) {
        if (v.toObject().value(QStringLiteral("scene")).isObject() && scene.isEmpty()) {
            scene = v.toObject().value(QStringLiteral("scene")).toObject();
            withoutScene << QJsonObject{{QStringLiteral("scene"), true}};
        } else {
            withoutScene << v;
        }
    }
    if (m_mainArea && withoutScene == m_mainShown) {
        if (!scene.isEmpty())
            m_scene->setScene(scene);
        return;
    }
    m_mainShown = withoutScene;
    // Tout est refait, sauf la scène (sortie de l'ancien panneau avant qu'il disparaisse)
    m_mainLayout->removeWidget(m_scene);
    m_scene->setParent(m_mainLayout->parentWidget());
    m_scene->hide();
    if (m_mainArea) { // plus tard : un de ses boutons est peut-être en train d'émettre clicked
        m_mainLayout->removeWidget(m_mainArea);
        m_mainArea->hide();
        m_mainArea->deleteLater();
    }
    m_mainArea = new QWidget(m_mainLayout->parentWidget());
    auto *area = new QVBoxLayout(m_mainArea);
    area->setContentsMargins(0, 0, 0, 0);
    m_mainLayout->addWidget(m_mainArea, 1);
    bool stretched = false;
    int count = 0;
    for (const QJsonValue &v : blocks) {
        if (++count > MaxBlocks)
            break;
        const QJsonObject b = v.toObject();
        if (b.contains(QStringLiteral("text"))) {
            auto *label = new QLabel(textOf(b.value(QStringLiteral("text"))), m_mainArea);
            label->setTextFormat(Qt::PlainText);
            label->setWordWrap(true);
            const QString style = b.value(QStringLiteral("style")).toString();
            if (style == QLatin1String("title")) {
                QFont f = label->font();
                f.setBold(true);
                f.setPointSizeF(f.pointSizeF() * 1.15);
                label->setFont(f);
                label->setAlignment(Qt::AlignCenter);
            } else if (style == QLatin1String("hint")) {
                label->setStyleSheet(QStringLiteral("color: %1;").arg(Theme::hex(Theme::colors().muted)));
            } else if (style == QLatin1String("error")) {
                label->setStyleSheet(QStringLiteral("color: %1;").arg(Theme::hex(Theme::colors().error)));
            }
            if (b.value(QStringLiteral("align")).toString() == QLatin1String("center"))
                label->setAlignment(Qt::AlignCenter);
            area->addWidget(label);
        } else if (b.value(QStringLiteral("scene")).isObject() && m_scene->isHidden()) {
            m_scene->setParent(m_mainArea);
            m_scene->setScene(b.value(QStringLiteral("scene")).toObject());
            m_scene->show();
            area->addWidget(m_scene, 1);
            stretched = true;
        } else if (b.value(QStringLiteral("buttons")).isArray()) {
            auto *row = new QHBoxLayout; // compacts, centrés
            row->addStretch(1);
            for (const QJsonValue &bv : b.value(QStringLiteral("buttons")).toArray()) {
                const QJsonObject o = bv.toObject();
                const QString id = textOf(o.value(QStringLiteral("id")));
                const QString confirm = textOf(o.value(QStringLiteral("confirm")));
                auto *button = new QPushButton(textOf(o.value(QStringLiteral("label"))), m_mainArea);
                button->setObjectName(QStringLiteral("button:") + id); // comme ButtonRow
                button->setEnabled(o.value(QStringLiteral("enabled")).toBool(true));
                button->setAutoDefault(false);
                button->setDefault(o.value(QStringLiteral("primary")).toBool());
                connect(button, &QPushButton::clicked, this, [this, id, confirm] {
                    if (!confirm.isEmpty()) {
                        const bool yes = m_confirm ? m_confirm(confirm)
                                                   : PlainBox::question(this, windowTitle(), confirm)
                                                         == QMessageBox::Yes;
                        if (!yes)
                            return;
                    }
                    input({{"click", id}});
                });
                row->addWidget(button);
            }
            row->addStretch(1);
            area->addLayout(row);
        } else if (b.value(QStringLiteral("table")).isObject()) {
            const QJsonObject t = b.value(QStringLiteral("table")).toObject();
            const QJsonArray columns = t.value(QStringLiteral("columns")).toArray();
            const QJsonArray rows = t.value(QStringLiteral("rows")).toArray();
            auto *table = new QTableWidget(int(qMin<qsizetype>(rows.size(), MaxItems)), int(qMin<qsizetype>(columns.size(), 20)),
                                           m_mainArea);
            QStringList headers;
            for (const QJsonValue &c : columns)
                headers << textOf(c);
            table->setHorizontalHeaderLabels(headers);
            table->verticalHeader()->hide();
            table->setEditTriggers(QAbstractItemView::NoEditTriggers);
            table->setSelectionMode(QAbstractItemView::NoSelection);
            const int stretch = t.value(QStringLiteral("stretch")).toInt(-1); // la colonne qui prend la place
            if (stretch >= 0 && stretch < table->columnCount())
                table->horizontalHeader()->setSectionResizeMode(stretch, QHeaderView::Stretch);
            else
                table->horizontalHeader()->setStretchLastSection(true);
            for (int r = 0; r < table->rowCount(); ++r) {
                const QJsonArray cells = rows[r].toArray();
                for (int c = 0; c < table->columnCount() && c < cells.size(); ++c)
                    table->setItem(r, c, new QTableWidgetItem(textOf(cells[c])));
            }
            table->resizeColumnsToContents();
            area->addWidget(table, 1);
            stretched = true;
        } else if (b.value(QStringLiteral("list")).isObject()) {
            auto *list = new QListWidget(m_mainArea);
            list->setWordWrap(true);
            int n = 0;
            for (const QJsonValue &iv : b.value(QStringLiteral("list")).toObject().value(QStringLiteral("items")).toArray()) {
                if (++n > MaxItems)
                    break;
                const QJsonObject o = iv.toObject();
                const QString subtitle = textOf(o.value(QStringLiteral("subtitle")));
                auto *item = new QListWidgetItem(textOf(o.value(QStringLiteral("title")))
                                                     + (subtitle.isEmpty() ? QString() : QStringLiteral(" · ") + subtitle),
                                                 list);
                item->setData(IdRole, textOf(o.value(QStringLiteral("id"))));
            }
            connect(list, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
                if (!item->data(IdRole).toString().isEmpty())
                    QTimer::singleShot(0, this, [this, id = item->data(IdRole).toString()] { input({{"click", id}}); });
            });
            area->addWidget(list, 1);
            stretched = true;
        }
    }
    if (!stretched)
        area->addStretch(1);
    if (isVisible())
        m_mainArea->show(); // tout de suite, pas au tour suivant de la boucle d'événements
}

void PackageDialog::showForm(const QJsonObject &form)
{
    const QString id = textOf(form.value(QStringLiteral("id")));
    const QJsonArray fields = form.value(QStringLiteral("fields")).toArray();
    std::optional<QJsonObject> values;
    if (m_formAnswer) {
        values = m_formAnswer(form);
    } else {
        QDialog dialog(this);
        dialog.setWindowTitle(textOf(form.value(QStringLiteral("title"))));
        auto *layout = new QFormLayout(&dialog);
        QList<std::function<QJsonValue()>> readers;
        for (const QJsonValue &fv : fields) {
            const QJsonObject f = fv.toObject();
            const QString label = textOf(f.value(QStringLiteral("label")));
            if (f.value(QStringLiteral("type")).toString() == QLatin1String("choice")) {
                auto *combo = new QComboBox(&dialog);
                for (const QJsonValue &ov : f.value(QStringLiteral("options")).toArray()) {
                    const QJsonObject o = ov.toObject();
                    combo->addItem(textOf(o.value(QStringLiteral("label"))), o.value(QStringLiteral("value")).toVariant());
                    if (o.value(QStringLiteral("value")) == f.value(QStringLiteral("value")))
                        combo->setCurrentIndex(combo->count() - 1);
                }
                layout->addRow(plainLabel(label, &dialog), combo);
                readers << [combo] { return QJsonValue::fromVariant(combo->currentData()); };
            } else {
                auto *edit = new QLineEdit(textOf(f.value(QStringLiteral("value"))), &dialog);
                edit->setMaxLength(qBound(1, f.value(QStringLiteral("maxLength")).toInt(200), MaxText));
                layout->addRow(plainLabel(label, &dialog), edit);
                readers << [edit] { return QJsonValue(edit->text()); };
            }
        }
        auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        const QString submit = textOf(form.value(QStringLiteral("submit")));
        if (!submit.isEmpty())
            box->button(QDialogButtonBox::Ok)->setText(submit);
        connect(box, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addRow(box);
        if (dialog.exec() == QDialog::Accepted) {
            QJsonObject out;
            for (int i = 0; i < fields.size() && i < readers.size(); ++i)
                out.insert(textOf(fields[i].toObject().value(QStringLiteral("id"))), readers[i]());
            values = out;
        }
    }
    if (values)
        input({{"form", id}, {"values", *values}});
}
