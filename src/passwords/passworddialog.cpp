#include "passworddialog.h"

#include "passwordstore.h"
#include "passwordtools.h"
#include "plainbox.h"
#include "theme.h"
#include "touchmode.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

namespace Passwords {

namespace {

QLineEdit *secretField(QWidget *parent, const QString &objectName)
{
    auto *edit = new QLineEdit(parent);
    edit->setObjectName(objectName);
    edit->setEchoMode(QLineEdit::Password);
    return edit;
}

QLabel *plainLabel(QWidget *parent, const QString &objectName = {})
{
    auto *label = new QLabel(parent);
    label->setObjectName(objectName);
    label->setTextFormat(Qt::PlainText); // écrit par l'utilisateur, ou venu d'un fichier importé
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setWordWrap(true);
    return label;
}

// Une ligne de texte, coupée par « … » quand la place manque (une longue adresse) : text() reste entier
class ElidedLabel : public QLabel
{
public:
    explicit ElidedLabel(QWidget *parent) : QLabel(parent)
    {
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }
    QSize minimumSizeHint() const override { return {fontMetrics().averageCharWidth() * 6, QLabel::minimumSizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        const QRect r = contentsRect();
        style()->drawItemText(&p, r, int(alignment()) | Qt::TextSingleLine, palette(), isEnabled(),
                              fontMetrics().elidedText(text(), Qt::ElideRight, r.width()), foregroundRole());
    }
};

// Une entrée de la liste : le titre en gras, l'identifiant en dessous, plus discret (le texte de l'élément reste
// « titre\nidentifiant »)
class EntryDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    static constexpr int Pad = 6;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override
    {
        // Mesuré pour le widget (sa résolution) : sans lui, des mesures plus petites que le texte dessiné
        QFont bold = option.font;
        bold.setBold(true);
        const QFontMetrics fmBold(bold, option.widget), fm(option.font, option.widget);
        return {0, fmBold.height() + fm.height() + 2 * Pad + 2};
    }

    // Fond et texte dessinés ici, aux couleurs du thème : confié au style, le fond d'une feuille de style rognait les
    // deux lignes, et le texte choisi (couleur de la palette) disparaissait sur le fond du thème
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        // Le texte du modèle : celui de l'option a ses retours à la ligne changés en QChar::LineSeparator
        // (QStyledItemDelegate::displayText), et se dessinait alors sur une seule ligne de haut, rogné
        const QStringList lines = index.data(Qt::DisplayRole).toString().split(QLatin1Char('\n'));
        const Theme::Colors &c = Theme::colors();
        const bool selected = opt.state & QStyle::State_Selected;
        const bool hovered = opt.state & QStyle::State_MouseOver;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const QRectF back = QRectF(opt.rect).adjusted(2, 1, -2, -1);
        if (selected || hovered) {
            p->setPen(Qt::NoPen);
            p->setBrush(selected ? c.primaryContainer : c.hover);
            p->drawRoundedRect(back, 10, 10);
        }

        const QRect r = opt.rect.adjusted(2 * Pad, Pad, -2 * Pad, -Pad);
        QFont bold = opt.font;
        bold.setBold(true);
        const QFontMetrics fmBold(bold, opt.widget), fm(opt.font, opt.widget);
        const int h = lines.size() > 1 ? fmBold.height() + fm.height() : fmBold.height();
        const int top = r.top() + (r.height() - h) / 2;
        p->setFont(bold);
        p->setPen(selected ? c.onPrimaryContainer : c.onSurface);
        p->drawText(QRect(r.left(), top, r.width(), fmBold.height()), Qt::AlignLeft | Qt::AlignVCenter,
                    fmBold.elidedText(lines.value(0), Qt::ElideRight, r.width()));
        if (lines.size() > 1) {
            p->setFont(opt.font);
            p->setPen(selected ? c.onPrimaryContainer : c.muted);
            p->drawText(QRect(r.left(), top + fmBold.height(), r.width(), fm.height()), Qt::AlignLeft | Qt::AlignVCenter,
                        fm.elidedText(lines.value(1), Qt::ElideRight, r.width()));
        }
        p->restore();
    }
};

} // namespace

PasswordDialog::PasswordDialog(Store &store, QWidget *parent) : QDialog(parent), m_store(store)
{
    setWindowTitle(tr("Mots de passe"));
    resize(760, 500);
    m_idle = new QTimer(this);
    m_idle->setSingleShot(true);
    m_idle->setInterval(IdleLockMs);
    connect(m_idle, &QTimer::timeout, this, [this] { m_store.lock(); });
    qApp->installEventFilter(this); // l'activité dans ce dialogue retarde le verrouillage

    auto *lay = new QVBoxLayout(this);
    m_pages = new QStackedWidget(this);
    m_setupPage = buildSetupPage();
    m_unlockPage = buildUnlockPage();
    m_vaultPage = buildVaultPage();
    m_pages->addWidget(m_setupPage);
    m_pages->addWidget(m_unlockPage);
    m_pages->addWidget(m_vaultPage);
    lay->addWidget(m_pages, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(buttons);

    connect(&m_store, &Store::changed, this, &PasswordDialog::refresh);
    refresh();
}

void PasswordDialog::setDelays(int clipboardMs, int idleLockMs)
{
    m_clipboardMs = clipboardMs;
    m_idle->setInterval(idleLockMs);
    if (m_store.isUnlocked())
        m_idle->start();
}

bool PasswordDialog::eventFilter(QObject *watched, QEvent *event)
{
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::MouseButtonPress:
    case QEvent::Wheel:
    case QEvent::TouchBegin:
        if (auto *w = qobject_cast<QWidget *>(watched); w && (w == this || isAncestorOf(w)) && m_idle->isActive())
            m_idle->start();
        break;
    default:
        break;
    }
    return QDialog::eventFilter(watched, event);
}

// ---------------------------------------------------------------- Pages

QWidget *PasswordDialog::buildSetupPage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    m_setupIntro = plainLabel(page, "setupIntro");
    lay->addWidget(m_setupIntro);
    auto *form = new QFormLayout;
    m_newMaster = secretField(page, "newMaster");
    m_newMasterAgain = secretField(page, "newMasterAgain");
    form->addRow(tr("Mot de passe maître :"), m_newMaster);
    form->addRow(tr("Encore une fois :"), m_newMasterAgain);
    lay->addLayout(form);
    auto *error = plainLabel(page, "setupError");
    error->setStyleSheet(QStringLiteral("color: #c5221f;"));
    lay->addWidget(error);
    auto *row = new QHBoxLayout;
    row->addStretch();
    auto *create = new QPushButton(tr("Créer le mot de passe maître"), page);
    create->setObjectName("createMaster");
    create->setDefault(true);
    row->addWidget(create);
    lay->addLayout(row);
    lay->addStretch();
    connect(create, &QPushButton::clicked, this, &PasswordDialog::createMaster);
    connect(m_newMasterAgain, &QLineEdit::returnPressed, this, &PasswordDialog::createMaster);
    return page;
}

QWidget *PasswordDialog::buildUnlockPage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    lay->addStretch();
    auto *intro = plainLabel(page);
    intro->setText(tr("Le coffre est verrouillé. Entrez votre mot de passe maître."));
    lay->addWidget(intro);
    m_master = secretField(page, "master");
    lay->addWidget(m_master);
    m_unlockError = plainLabel(page, "unlockError");
    m_unlockError->setStyleSheet(QStringLiteral("color: #c5221f;"));
    lay->addWidget(m_unlockError);
    auto *row = new QHBoxLayout;
    auto *forgot = new QPushButton(tr("Mot de passe maître oublié…"), page);
    forgot->setObjectName("forgotten");
    forgot->setFlat(true);
    row->addWidget(forgot);
    row->addStretch();
    auto *open = new QPushButton(tr("Déverrouiller"), page);
    open->setObjectName("unlock");
    row->addWidget(open);
    lay->addLayout(row);
    lay->addStretch();
    connect(open, &QPushButton::clicked, this, &PasswordDialog::unlock);
    connect(m_master, &QLineEdit::returnPressed, this, &PasswordDialog::unlock);
    connect(forgot, &QPushButton::clicked, this, &PasswordDialog::forgotten);
    return page;
}

QWidget *PasswordDialog::buildVaultPage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    auto *top = new QHBoxLayout;
    m_vault = new QComboBox(page);
    m_vault->setObjectName("vault");
    top->addWidget(m_vault);
    m_search = new QLineEdit(page);
    m_search->setObjectName("search");
    m_search->setPlaceholderText(tr("Rechercher"));
    m_search->setClearButtonEnabled(true);
    top->addWidget(m_search, 1);
    auto *add = new QPushButton(tr("Ajouter…"), page);
    add->setObjectName("add");
    top->addWidget(add);
    auto *more = new QToolButton(page);
    more->setObjectName("more");
    more->setText(QStringLiteral("⋯"));
    more->setPopupMode(QToolButton::InstantPopup);
    more->setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; }"));
    auto *menu = new QMenu(more);
    menu->addAction(tr("Créer un coffre partagé…"), this, &PasswordDialog::createShared);
    menu->addAction(tr("Importer un fichier CSV (RoboForm…)…"), this, &PasswordDialog::importCsv);
    m_browserAction = menu->addAction(tr("Extension pour Chrome…"), this, [this] {
        if (m_hooks.browserExtension)
            m_hooks.browserExtension();
    });
    m_browserAction->setVisible(false); // seulement si l'application sait l'installer (setHooks)
    menu->addAction(tr("Changer le mot de passe maître…"), this, &PasswordDialog::changeMaster);
    menu->addSeparator();
    menu->addAction(tr("Verrouiller"), this, [this] { m_store.lock(); });
    more->setMenu(menu);
    top->addWidget(more);
    lay->addLayout(top);

    m_status = plainLabel(page, "status");
    m_status->setTextInteractionFlags(Qt::NoTextInteraction);
    lay->addWidget(m_status);

    auto *splitter = new QSplitter(TouchMode::enabled() ? Qt::Vertical : Qt::Horizontal, page);
    m_list = new QListWidget(splitter);
    m_list->setObjectName("entries");
    m_list->setItemDelegate(new EntryDelegate(m_list));
    m_list->setUniformItemSizes(true);
    m_detail = new QWidget(splitter);
    auto *detail = new QVBoxLayout(m_detail);
    detail->setContentsMargins(12, 0, 0, 0);
    m_title = plainLabel(m_detail, "title");
    QFont big = m_title->font();
    big.setBold(true);
    big.setPointSizeF(big.pointSizeF() * 1.2);
    m_title->setFont(big);
    detail->addWidget(m_title);
    detail->addSpacing(4);
    // Les valeurs prennent toute la largeur, les boutons « Copier » alignés à droite (macOS centrerait le formulaire)
    auto *form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setRowWrapPolicy(QFormLayout::DontWrapRows);
    auto copyButton = [this](const QString &name) {
        auto *b = new QToolButton(m_detail);
        b->setObjectName(name);
        b->setText(tr("Copier"));
        return b;
    };
    m_login = new ElidedLabel(m_detail);
    m_login->setObjectName("login");
    auto *loginRow = new QHBoxLayout;
    loginRow->addWidget(m_login, 1);
    QToolButton *copyLogin = copyButton("copyLogin");
    loginRow->addWidget(copyLogin);
    form->addRow(tr("Identifiant :"), loginRow);
    m_password = plainLabel(m_detail, "password");
    m_password->setTextInteractionFlags(Qt::NoTextInteraction);
    auto *passwordRow = new QHBoxLayout;
    passwordRow->addWidget(m_password, 1);
    m_showPassword = new QToolButton(m_detail);
    m_showPassword->setObjectName("showPassword");
    m_showPassword->setText(tr("Afficher"));
    m_showPassword->setCheckable(true);
    passwordRow->addWidget(m_showPassword);
    QToolButton *copyPassword = copyButton("copyPassword");
    passwordRow->addWidget(copyPassword);
    form->addRow(tr("Mot de passe :"), passwordRow);
    m_url = new ElidedLabel(m_detail);
    m_url->setObjectName("url");
    auto *urlRow = new QHBoxLayout;
    urlRow->addWidget(m_url, 1);
    QToolButton *copyUrl = copyButton("copyUrl");
    urlRow->addWidget(copyUrl);
    form->addRow(tr("Site :"), urlRow);
    detail->addLayout(form);
    m_notes = new QPlainTextEdit(m_detail);
    m_notes->setObjectName("notes");
    m_notes->setReadOnly(true);
    detail->addSpacing(4);
    detail->addWidget(m_notes, 1); // caché sans notes : la place va à l'espace ci-dessous
    detail->addStretch(0);
    m_edited = plainLabel(m_detail, "edited");
    m_edited->setForegroundRole(QPalette::PlaceholderText);
    detail->addWidget(m_edited);
    auto *actions = new QHBoxLayout;
    m_editButton = new QPushButton(tr("Modifier…"), m_detail);
    m_editButton->setObjectName("edit");
    m_removeButton = new QPushButton(tr("Supprimer…"), m_detail);
    m_removeButton->setObjectName("remove"); // en couleur d'erreur (cf. AppStyle)
    m_moveButton = new QPushButton(tr("Déplacer vers…"), m_detail);
    m_moveButton->setObjectName("move");
    actions->addWidget(m_removeButton); // à l'écart des autres
    actions->addStretch();
    actions->addWidget(m_moveButton);
    actions->addWidget(m_editButton);
    detail->addLayout(actions);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);
    lay->addWidget(splitter, 1);

    connect(m_search, &QLineEdit::textChanged, this, &PasswordDialog::fillList);
    connect(m_vault, qOverload<int>(&QComboBox::currentIndexChanged), this, &PasswordDialog::refresh);
    connect(m_moveButton, &QPushButton::clicked, this, &PasswordDialog::moveEntry);
    connect(m_list, &QListWidget::currentRowChanged, this, [this] {
        m_showPassword->setChecked(false);
        showDetail();
    });
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this] { editEntry(false); });
    connect(add, &QPushButton::clicked, this, [this] { editEntry(true); });
    connect(m_editButton, &QPushButton::clicked, this, [this] { editEntry(false); });
    connect(m_removeButton, &QPushButton::clicked, this, &PasswordDialog::removeEntry);
    connect(m_showPassword, &QToolButton::toggled, this, &PasswordDialog::showDetail);
    const auto current = [this]() -> Entry {
        for (const Entry &e : m_store.entries(vault()))
            if (e.id == currentId())
                return e;
        return {};
    };
    connect(copyLogin, &QToolButton::clicked, this, [this, current] { copy(current().login, tr("identifiant")); });
    connect(copyPassword, &QToolButton::clicked, this,
            [this, current] { copy(current().password, tr("mot de passe")); });
    connect(copyUrl, &QToolButton::clicked, this, [this, current] { copy(current().url, tr("adresse du site")); });
    return page;
}

// ---------------------------------------------------------------- État

void PasswordDialog::refresh()
{
    QWidget *page = !m_store.hasMasterPassword() || m_forgotten ? m_setupPage
                    : !m_store.isUnlocked()                     ? m_unlockPage
                                                                : m_vaultPage;
    if (page != m_vaultPage) {
        m_idle->stop();
        m_list->clear(); // rien de lisible ne reste à l'écran
        showDetail();
    } else if (!m_idle->isActive()) {
        m_idle->start();
    }
    if (page == m_setupPage)
        m_setupIntro->setText(
            m_forgotten
                ? tr("Choisissez un nouveau mot de passe maître. Les coffres de ce poste vous seront remis par un autre "
                     "de vos postes, la prochaine fois qu'il sera déverrouillé et connecté.")
                : tr("Vos mots de passe sont chiffrés sur ce poste par un mot de passe maître, et synchronisés avec vos "
                     "autres postes liés, sans serveur. Choisissez-le long et facile à retenir (une phrase, par "
                     "exemple) : sans lui, le coffre ne peut être rouvert que depuis un autre de vos postes."));
    if (m_pages->currentWidget() != page) {
        m_pages->setCurrentWidget(page);
        if (page == m_unlockPage)
            m_master->setFocus();
        else if (page == m_setupPage)
            m_newMaster->setFocus();
        else
            m_search->setFocus();
    }
    if (page != m_vaultPage)
        return;
    fillVaults();
    QStringList status;
    const bool shared = vault() != personal();
    if (shared)
        status << tr("Coffre partagé : visible par tous les membres de « %1 », sur tous leurs postes.")
                      .arg(vaultName(vault()));
    if (!m_store.canRead(vault()))
        status << (shared ? tr("La clé de ce coffre vous sera remise par un membre de la conversation, déverrouillé et "
                               "connecté.")
                          : tr("La clé de votre coffre est sur un autre de vos postes : elle vous sera remise dès que "
                               "ce poste sera déverrouillé et connecté."));
    else if (const int n = m_store.unreadable(vault()))
        status << tr("%n entrée(s) pas encore lisible(s) ici : un autre poste, déverrouillé, vous en remettra la clé.",
                     nullptr, n);
    m_status->setText(status.join(QLatin1Char('\n')));
    m_status->setVisible(!status.isEmpty());
    fillList();
}

QString PasswordDialog::currentId() const
{
    const QListWidgetItem *item = m_list->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void PasswordDialog::fillList()
{
    const QString selected = currentId();
    const QString needle = m_search->text().trimmed();
    m_list->blockSignals(true);
    m_list->clear();
    for (const Entry &e : m_store.entries(vault())) {
        if (!needle.isEmpty() && !e.title.contains(needle, Qt::CaseInsensitive)
            && !e.url.contains(needle, Qt::CaseInsensitive) && !e.login.contains(needle, Qt::CaseInsensitive))
            continue;
        auto *item = new QListWidgetItem(e.login.isEmpty() ? e.title : e.title + QLatin1Char('\n') + e.login, m_list);
        item->setData(Qt::UserRole, e.id);
        if (e.id == selected)
            m_list->setCurrentItem(item);
    }
    if (!m_list->currentItem() && m_list->count() > 0)
        m_list->setCurrentRow(0);
    m_list->blockSignals(false);
    showDetail();
}

QString PasswordDialog::deviceName(const QString &onion) const
{
    if (onion == m_store.ownDevice())
        return tr("ce poste");
    const QString name = m_hooks.deviceName ? m_hooks.deviceName(onion) : QString();
    return name.isEmpty() ? tr("le poste %1…").arg(onion.left(8)) : name;
}

QString PasswordDialog::vaultName(const QString &vault) const
{
    if (vault == personal())
        return tr("Personnel");
    const QString name = m_hooks.vaultName ? m_hooks.vaultName(vault) : QString();
    return name.isEmpty() ? vault.left(8) : name;
}

QString PasswordDialog::vault() const
{
    const QString v = m_vault->currentData().toString();
    return v.isEmpty() ? personal() : v;
}

void PasswordDialog::setHooks(const Hooks &hooks)
{
    m_hooks = hooks;
    m_browserAction->setVisible(bool(m_hooks.browserExtension));
    refresh();
}

void PasswordDialog::fillVaults()
{
    const QString current = vault();
    QStringList vaults = m_store.existingVaults();
    if (!vaults.contains(personal()))
        vaults.prepend(personal());
    m_vault->blockSignals(true);
    m_vault->clear();
    for (const QString &v : vaults)
        m_vault->addItem(v == personal() ? tr("Personnel") : tr("Partagé : %1").arg(vaultName(v)), v);
    m_vault->setCurrentIndex(std::max(0, m_vault->findData(current)));
    m_vault->blockSignals(false);
    m_vault->setVisible(m_vault->count() > 1);
}

void PasswordDialog::selectVault(const QString &v)
{
    fillVaults();
    m_vault->setCurrentIndex(std::max(0, m_vault->findData(v)));
    refresh();
}

void PasswordDialog::createShared()
{
    QList<QPair<QString, QString>> candidates;
    if (m_hooks.conversations)
        for (const auto &c : m_hooks.conversations())
            if (!m_store.exists(c.first))
                candidates << c;
    if (candidates.isEmpty()) {
        PlainBox::information(this, windowTitle(),
                              tr("Chacune de vos conversations a déjà son coffre partagé (ou vous n'en avez aucune)."));
        return;
    }
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Créer un coffre partagé"));
    auto *lay = new QVBoxLayout(&dlg);
    auto *intro = plainLabel(&dlg);
    intro->setText(tr("Les entrées d'un coffre partagé sont visibles par tous les membres de la conversation, sur tous "
                      "leurs postes. Un membre qui part ou qui est exclu ne voit plus ce qui est ajouté ou modifié "
                      "ensuite ; ce qu'il a déjà vu, il peut l'avoir gardé."));
    lay->addWidget(intro);
    auto *choice = new QComboBox(&dlg);
    choice->setObjectName("conversation");
    for (const auto &c : candidates)
        choice->addItem(c.second, c.first);
    lay->addWidget(choice);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    lay->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted)
        return;
    const QString v = choice->currentData().toString();
    if (!m_store.createVault(v)) {
        PlainBox::warning(this, windowTitle(), tr("Le coffre partagé n'a pas pu être créé."));
        return;
    }
    selectVault(v);
}

void PasswordDialog::moveEntry()
{
    const QString id = currentId();
    QMenu menu(this);
    for (const QString &v : m_store.existingVaults())
        if (v != vault() && m_store.canRead(v))
            menu.addAction(v == personal() ? tr("Personnel") : tr("Partagé : %1").arg(vaultName(v)))->setData(v);
    if (id.isEmpty() || menu.isEmpty()) {
        PlainBox::information(this, windowTitle(), tr("Aucun autre coffre lisible ici : créez d'abord un coffre partagé."));
        return;
    }
    QString target;
    connect(&menu, &QMenu::triggered, this, [&target](QAction *a) { target = a->data().toString(); });
    menu.exec(m_moveButton->mapToGlobal(QPoint(0, m_moveButton->height())));
    if (target.isEmpty())
        return;
    if (!m_store.move(vault(), target, id)) {
        PlainBox::warning(this, windowTitle(), tr("L'entrée n'a pas pu être déplacée."));
        return;
    }
    selectVault(target);
}

void PasswordDialog::showDetail()
{
    Entry entry;
    const QString id = currentId();
    if (!id.isEmpty() && m_store.isUnlocked())
        for (const Entry &e : m_store.entries(vault()))
            if (e.id == id)
                entry = e;
    const bool any = !entry.id.isEmpty();
    m_detail->setEnabled(any);
    m_title->setText(entry.title);
    m_login->setText(entry.login);
    m_password->setText(!any || entry.password.isEmpty() ? QString()
                        : m_showPassword->isChecked() ? entry.password
                                                      : QString(10, QChar(0x2022)));
    // Écrits peut-être par un autre membre : jamais interprétés comme du HTML (une image, au besoin
    // sur un partage réseau, serait chargée au survol)
    const auto plain = [](const QString &s) {
        return s.isEmpty() ? QString() : QStringLiteral("<span>%1</span>").arg(s.toHtmlEscaped());
    };
    m_login->setToolTip(plain(entry.login));
    m_url->setText(entry.url);
    m_url->setToolTip(plain(entry.url));
    m_notes->setPlainText(entry.notes);
    m_notes->setVisible(!entry.notes.isEmpty());
    QString edited;
    if (any && entry.editedAt > 0) {
        const QString when =
            QLocale().toString(QDateTime::fromMSecsSinceEpoch(entry.editedAt), QLocale::ShortFormat);
        // Le poste annoncé n'est pas celui qui a signé : rechiffrée depuis, ou attribuée à un autre par un membre
        edited = entry.savedBy.isEmpty() || entry.savedBy == entry.editedBy
                     ? tr("Modifié le %1 sur %2").arg(when, deviceName(entry.editedBy))
                     : tr("Modifié le %1 sur %2, enregistré par %3")
                           .arg(when, deviceName(entry.editedBy), deviceName(entry.savedBy));
    }
    m_edited->setText(edited);
}

// ---------------------------------------------------------------- Mot de passe maître

void PasswordDialog::createMaster()
{
    auto *error = m_setupPage->findChild<QLabel *>("setupError");
    const QString password = m_newMaster->text();
    if (password.size() < MinMasterLength) {
        error->setText(tr("Au moins %1 caractères.").arg(MinMasterLength));
        return;
    }
    if (password != m_newMasterAgain->text()) {
        error->setText(tr("Les deux saisies sont différentes."));
        return;
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = m_store.setMasterPassword(password);
    QApplication::restoreOverrideCursor();
    if (!ok) {
        error->setText(tr("Le mot de passe maître n'a pas pu être enregistré."));
        return;
    }
    error->clear();
    m_newMaster->clear();
    m_newMasterAgain->clear();
    m_forgotten = false;
    refresh();
}

void PasswordDialog::unlock()
{
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = m_store.unlock(m_master->text());
    QApplication::restoreOverrideCursor();
    m_master->clear();
    m_unlockError->setText(ok ? QString() : tr("Mot de passe incorrect."));
    if (ok)
        refresh();
}

void PasswordDialog::forgotten()
{
    if (PlainBox::question(this, tr("Mot de passe maître oublié"),
                           tr("Un nouveau mot de passe maître remplacera l'ancien. Vos entrées vous seront remises par "
                              "un autre de vos postes, la prochaine fois qu'il sera déverrouillé et connecté.\n\nSans "
                              "autre poste, elles sont perdues. Continuer ?"))
        != QMessageBox::Yes)
        return;
    m_forgotten = true;
    refresh();
}

void PasswordDialog::changeMaster()
{
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Changer le mot de passe maître"));
    auto *form = new QFormLayout(&dlg);
    QLineEdit *current = secretField(&dlg, "current");
    QLineEdit *fresh = secretField(&dlg, "fresh");
    QLineEdit *again = secretField(&dlg, "again");
    form->addRow(tr("Mot de passe actuel :"), current);
    form->addRow(tr("Nouveau :"), fresh);
    form->addRow(tr("Encore une fois :"), again);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
        if (fresh->text().size() < MinMasterLength) {
            PlainBox::warning(&dlg, windowTitle(), tr("Au moins %1 caractères.").arg(MinMasterLength));
            return;
        }
        if (fresh->text() != again->text()) {
            PlainBox::warning(&dlg, windowTitle(), tr("Les deux saisies sont différentes."));
            return;
        }
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const bool ok = m_store.changeMasterPassword(current->text(), fresh->text());
        QApplication::restoreOverrideCursor();
        if (!ok) {
            PlainBox::warning(&dlg, windowTitle(), tr("Mot de passe actuel incorrect."));
            return;
        }
        dlg.accept();
    });
    if (dlg.exec() == QDialog::Accepted)
        PlainBox::information(this, windowTitle(),
                              tr("Mot de passe maître changé sur ce poste. Vos autres postes gardent le leur."));
}

// ---------------------------------------------------------------- Entrées

void PasswordDialog::editEntry(bool fresh)
{
    Entry entry;
    if (!fresh) {
        const QString id = currentId();
        for (const Entry &e : m_store.entries(vault()))
            if (e.id == id)
                entry = e;
        if (entry.id.isEmpty())
            return;
    }
    QDialog dlg(this);
    dlg.setObjectName("entryDialog");
    dlg.setWindowTitle(fresh ? tr("Nouvelle entrée") : tr("Modifier l'entrée"));
    dlg.resize(460, 380);
    auto *form = new QFormLayout(&dlg);
    auto *title = new QLineEdit(entry.title, &dlg);
    title->setObjectName("title");
    auto *url = new QLineEdit(entry.url, &dlg);
    url->setObjectName("url");
    url->setPlaceholderText(QStringLiteral("https://"));
    auto *login = new QLineEdit(entry.login, &dlg);
    login->setObjectName("login");
    QLineEdit *password = secretField(&dlg, "password");
    password->setText(entry.password);
    auto *passwordRow = new QHBoxLayout;
    passwordRow->addWidget(password, 1);
    auto *show = new QCheckBox(tr("Afficher"), &dlg);
    passwordRow->addWidget(show);
    auto *generateButton = new QPushButton(tr("Générer"), &dlg);
    generateButton->setObjectName("generate");
    passwordRow->addWidget(generateButton);
    auto *notes = new QPlainTextEdit(entry.notes, &dlg);
    notes->setObjectName("notes");
    form->addRow(tr("Titre :"), title);
    form->addRow(tr("Site :"), url);
    form->addRow(tr("Identifiant :"), login);
    form->addRow(tr("Mot de passe :"), passwordRow);
    form->addRow(tr("Notes :"), notes);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);
    connect(show, &QCheckBox::toggled, password,
            [password](bool on) { password->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password); });
    connect(generateButton, &QPushButton::clicked, password, [password, show] {
        password->setText(Passwords::generate());
        show->setChecked(true);
    });
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
        if (title->text().trimmed().isEmpty() && url->text().trimmed().isEmpty()) {
            PlainBox::warning(&dlg, dlg.windowTitle(), tr("Donnez au moins un titre ou un site."));
            return;
        }
        dlg.accept();
    });
    if (dlg.exec() != QDialog::Accepted)
        return;
    entry.title = title->text().trimmed();
    entry.url = url->text().trimmed();
    entry.login = login->text().trimmed();
    entry.password = password->text();
    entry.notes = notes->toPlainText();
    if (entry.title.isEmpty()) {
        const QUrl u = QUrl::fromUserInput(entry.url);
        entry.title = u.host().isEmpty() ? entry.url : u.host();
    }
    if (!m_store.put(vault(), entry)) {
        PlainBox::warning(this, windowTitle(),
                          tr("L'entrée n'a pas pu être enregistrée (coffre verrouillé, ou connexion pas encore prête "
                             "au premier lancement)."));
        return;
    }
    m_search->clear();
    fillList();
    for (int i = 0; i < m_list->count(); ++i)
        if (m_list->item(i)->data(Qt::UserRole).toString() == entry.id)
            m_list->setCurrentRow(i);
}

void PasswordDialog::removeEntry()
{
    const QString id = currentId();
    QString title;
    for (const Entry &e : m_store.entries(vault()))
        if (e.id == id)
            title = e.title;
    if (id.isEmpty()
        || PlainBox::question(this, windowTitle(),
                              vault() == personal()
                                  ? tr("Supprimer « %1 » ? Elle le sera aussi sur vos autres postes.").arg(title)
                                  : tr("Supprimer « %1 » ? Elle le sera pour tous les membres de la conversation.")
                                        .arg(title))
               != QMessageBox::Yes)
        return;
    m_store.remove(vault(), id);
}

void PasswordDialog::importCsv()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("Importer des mots de passe"), QString(),
                                                      tr("Fichiers CSV (*.csv);;Tous les fichiers (*)"));
    if (path.isEmpty())
        return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > 20 * 1024 * 1024) {
        PlainBox::warning(this, windowTitle(), tr("Impossible de lire ce fichier."));
        return;
    }
    QString error;
    QList<Entry> found = parseCsv(f.readAll(), &error);
    f.close();
    if (found.isEmpty()) {
        PlainBox::warning(this, windowTitle(), error);
        return;
    }
    // Déjà là (même titre, identifiant et mot de passe) : pas en double
    const QList<Entry> existing = m_store.entries(vault());
    QList<Entry> fresh;
    for (const Entry &e : std::as_const(found)) {
        bool known = false;
        for (const Entry &x : existing)
            known = known || (x.title == e.title && x.login == e.login && x.password == e.password);
        if (!known)
            fresh << e;
    }
    const int skipped = int(found.size() - fresh.size());
    if (fresh.isEmpty()) {
        PlainBox::information(this, windowTitle(), tr("Toutes les entrées de ce fichier sont déjà dans le coffre."));
        return;
    }
    QString question = tr("%n entrée(s) à importer.", nullptr, int(fresh.size()));
    if (skipped > 0)
        question += QLatin1Char(' ') + tr("%n déjà présente(s), ignorée(s).", nullptr, skipped);
    if (PlainBox::question(this, windowTitle(), question + QLatin1Char('\n') + tr("Importer ?")) != QMessageBox::Yes)
        return;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const int imported = m_store.putAll(vault(), fresh);
    QApplication::restoreOverrideCursor();
    if (imported == 0) {
        PlainBox::warning(this, windowTitle(), tr("Rien n'a pu être importé."));
        return;
    }
    if (PlainBox::question(this, windowTitle(),
                           tr("%n entrée(s) importée(s).", nullptr, imported) + QLatin1String("\n\n")
                               + tr("Le fichier exporté contient vos mots de passe en clair. Le supprimer maintenant ?"))
        == QMessageBox::Yes
        && !QFile::remove(path))
        PlainBox::warning(this, windowTitle(), tr("Le fichier n'a pas pu être supprimé : faites-le vous-même."));
}

// ---------------------------------------------------------------- Presse-papiers

void PasswordDialog::copySecret(const QString &text, int ms)
{
    auto *mime = new QMimeData;
    mime->setText(text);
    // Pas dans l'historique du presse-papiers : KDE (Klipper), Windows (historique Win+V)
    mime->setData(QStringLiteral("x-kde-passwordManagerHint"), QByteArrayLiteral("secret"));
    mime->setData(QStringLiteral("application/x-qt-windows-mime;value=\"ExcludeClipboardContentFromMonitorProcessing\""),
                  QByteArray(4, '\0'));
    QGuiApplication::clipboard()->setMimeData(mime);
    QTimer::singleShot(ms, qApp, [text] {
        QClipboard *clipboard = QGuiApplication::clipboard();
        if (clipboard->text() == text)
            clipboard->clear();
    });
}

void PasswordDialog::copy(const QString &text, const QString &what)
{
    if (text.isEmpty())
        return;
    copySecret(text, m_clipboardMs);
    m_status->setText(tr("Copié (%1) : effacé du presse-papiers dans %2 secondes.").arg(what).arg(m_clipboardMs / 1000));
    m_status->setVisible(true);
}

} // namespace Passwords
