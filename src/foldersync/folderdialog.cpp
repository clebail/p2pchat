#include "folderdialog.h"

#include "folderfiles.h"
#include "plainbox.h"
#include "syncengine.h"
#include "syncpath.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QListWidget>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <optional>

namespace FolderSync {

namespace {

constexpr int MaxListed = 10; // fichiers montrés dans le détail, par rubrique

enum Role { DeviceRole = Qt::UserRole, FolderRole };

QLabel *plainLabel(QWidget *parent)
{
    auto *l = new QLabel(parent);
    l->setTextFormat(Qt::PlainText); // noms de dossiers et chemins venus d'ailleurs
    l->setWordWrap(true);
    return l;
}

// Réglages d'un dossier : à l'ajout, à l'acceptation d'une offre, ou pour un dossier déjà là
struct Choice
{
    QString root, label;
    FolderType type = FolderType::SendReceive;
    QStringList devices;
};

enum class Mode { Add, Accept, Edit };

std::optional<Choice> askSettings(QWidget *parent, Mode mode, const Choice &start, const QStringList &devices,
                                  const std::function<QString(const QString &)> &deviceName)
{
    QDialog dlg(parent);
    dlg.setWindowTitle(mode == Mode::Add      ? FolderDialog::tr("Ajouter un dossier synchronisé")
                       : mode == Mode::Accept ? FolderDialog::tr("Accepter un dossier")
                                              : FolderDialog::tr("Réglages du dossier"));
    auto *lay = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout;
    lay->addLayout(form);

    auto *root = new QLineEdit(start.root, &dlg);
    root->setObjectName("root");
    root->setReadOnly(mode == Mode::Edit);
    auto *rootRow = new QHBoxLayout;
    rootRow->addWidget(root, 1);
    if (mode != Mode::Edit) {
        auto *choose = new QPushButton(FolderDialog::tr("Choisir…"), &dlg);
        rootRow->addWidget(choose);
        QObject::connect(choose, &QPushButton::clicked, &dlg, [&dlg, root] {
            const QString dir = QFileDialog::getExistingDirectory(&dlg, FolderDialog::tr("Dossier"), root->text());
            if (!dir.isEmpty())
                root->setText(QDir::toNativeSeparators(dir));
        });
    }
    form->addRow(FolderDialog::tr("Dossier sur ce poste :"), rootRow);

    auto *label = new QLineEdit(start.label, &dlg);
    label->setObjectName("label");
    label->setMaxLength(MaxLabelLength);
    label->setReadOnly(mode != Mode::Add); // le même nom partout : choisi par le poste qui le propose
    label->setPlaceholderText(FolderDialog::tr("le nom du dossier"));
    form->addRow(FolderDialog::tr("Nom :"), label);

    auto *type = new QComboBox(&dlg);
    type->setObjectName("type");
    for (const FolderType t : {FolderType::SendReceive, FolderType::SendOnly, FolderType::ReceiveOnly})
        type->addItem(FolderDialog::typeName(t), int(t));
    type->setCurrentIndex(type->findData(int(start.type)));
    form->addRow(FolderDialog::tr("Type :"), type);
    auto *typeHelp = plainLabel(&dlg);
    form->addRow(typeHelp);
    const auto explain = [type, typeHelp] {
        switch (FolderType(type->currentData().toInt())) {
        case FolderType::SendReceive:
            typeHelp->setText(FolderDialog::tr("Les changements faits ici partent vers vos autres postes, et les "
                                               "leurs arrivent ici."));
            break;
        case FolderType::SendOnly:
            typeHelp->setText(FolderDialog::tr("Les changements faits ici partent vers vos autres postes ; les "
                                               "leurs ne sont pas appliqués ici."));
            break;
        case FolderType::ReceiveOnly:
            typeHelp->setText(FolderDialog::tr("Les changements de vos autres postes arrivent ici ; ceux faits ici "
                                               "ne sont pas envoyés, et cèdent à la version suivante (l'ancienne "
                                               "est gardée 30 jours)."));
            break;
        }
    };
    explain();
    QObject::connect(type, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg, explain);

    QListWidget *list = nullptr;
    if (mode != Mode::Accept) {
        list = new QListWidget(&dlg);
        list->setObjectName("devices");
        for (const QString &d : devices) {
            auto *item = new QListWidgetItem(deviceName(d), list);
            item->setData(DeviceRole, d);
            const bool already = mode == Mode::Edit && start.devices.contains(d);
            item->setFlags(already ? Qt::ItemIsUserCheckable : Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            item->setCheckState(mode == Mode::Add || start.devices.contains(d) ? Qt::Checked : Qt::Unchecked);
        }
        list->setMaximumHeight(120);
        form->addRow(FolderDialog::tr("Partagé avec :"), list);
    }
    if (mode == Mode::Accept) {
        auto *hint = plainLabel(&dlg);
        hint->setText(FolderDialog::tr("Les fichiers déjà dans ce dossier seront ajoutés à ceux des autres postes ; "
                                       "un fichier du même nom, mais différent, sera gardé sous un autre nom."));
        lay->addWidget(hint);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);
    const auto check = [buttons, root] {
        buttons->button(QDialogButtonBox::Ok)->setEnabled(!root->text().trimmed().isEmpty());
    };
    check();
    QObject::connect(root, &QLineEdit::textChanged, &dlg, check);
    dlg.resize(520, dlg.sizeHint().height());
    if (dlg.exec() != QDialog::Accepted)
        return std::nullopt;

    Choice out;
    out.root = QDir::fromNativeSeparators(root->text().trimmed());
    out.label = label->text().trimmed();
    out.type = FolderType(type->currentData().toInt());
    if (list)
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->checkState() == Qt::Checked)
                out.devices << list->item(i)->data(DeviceRole).toString();
    return out;
}

} // namespace

QString FolderDialog::typeName(FolderType type)
{
    switch (type) {
    case FolderType::SendReceive:
        return tr("Envoi et réception");
    case FolderType::SendOnly:
        return tr("Envoi seul");
    case FolderType::ReceiveOnly:
        return tr("Réception seule");
    }
    return {};
}

FolderDialog::FolderDialog(Engine &engine, const Hooks &hooks, QWidget *parent)
    : QDialog(parent), m_engine(engine), m_hooks(hooks)
{
    setWindowTitle(tr("Dossiers synchronisés"));
    resize(640, 520);
    auto *lay = new QVBoxLayout(this);
    m_intro = plainLabel(this);
    m_intro->setObjectName("intro");
    lay->addWidget(m_intro);

    auto *offerBox = new QGroupBox(tr("Proposés par vos autres postes"), this);
    offerBox->setObjectName("offerBox");
    m_offerBox = offerBox;
    auto *offerLay = new QVBoxLayout(offerBox);
    m_offers = new QListWidget(offerBox);
    m_offers->setObjectName("offers");
    m_offers->setMaximumHeight(100);
    offerLay->addWidget(m_offers);
    auto *offerButtons = new QHBoxLayout;
    auto *accept = new QPushButton(tr("Accepter…"), offerBox);
    accept->setObjectName("accept");
    auto *decline = new QPushButton(tr("Refuser"), offerBox);
    decline->setObjectName("decline");
    offerButtons->addStretch();
    offerButtons->addWidget(accept);
    offerButtons->addWidget(decline);
    offerLay->addLayout(offerButtons);
    lay->addWidget(offerBox);
    connect(accept, &QPushButton::clicked, this, &FolderDialog::acceptOffer);
    connect(decline, &QPushButton::clicked, this, &FolderDialog::declineOffer);
    connect(m_offers, &QListWidget::itemDoubleClicked, this, &FolderDialog::acceptOffer);
    const auto offerSelected = [this, accept, decline] {
        accept->setEnabled(m_offers->currentItem());
        decline->setEnabled(m_offers->currentItem());
    };
    connect(m_offers, &QListWidget::currentItemChanged, this, offerSelected);

    m_folders = new QListWidget(this);
    m_folders->setObjectName("folders");
    m_folders->setWordWrap(true);
    m_folders->setAlternatingRowColors(true);
    lay->addWidget(m_folders, 1);
    m_detail = plainLabel(this);
    m_detail->setObjectName("detail");
    m_detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(m_detail);

    auto *row = new QHBoxLayout;
    auto *add = new QPushButton(tr("Ajouter un dossier…"), this);
    add->setObjectName("add");
    m_edit = new QPushButton(tr("Réglages…"), this);
    m_edit->setObjectName("edit");
    m_open = new QPushButton(tr("Ouvrir"), this);
    m_scan = new QPushButton(tr("Analyser"), this);
    m_scan->setObjectName("scan");
    m_scan->setToolTip(tr("Chercher tout de suite ce qui a changé dans le dossier"));
    m_pause = new QPushButton(tr("Pause"), this);
    m_pause->setObjectName("pause");
    m_remove = new QPushButton(tr("Ne plus synchroniser…"), this);
    m_remove->setObjectName("remove");
    for (QPushButton *b : {add, m_edit, m_open, m_scan, m_pause, m_remove})
        row->addWidget(b);
    row->addStretch();
    lay->addLayout(row);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(buttons);

    connect(add, &QPushButton::clicked, this, &FolderDialog::addFolder);
    connect(m_edit, &QPushButton::clicked, this, &FolderDialog::editFolder);
    connect(m_open, &QPushButton::clicked, this, &FolderDialog::openFolder);
    connect(m_scan, &QPushButton::clicked, this, &FolderDialog::scanNow);
    connect(m_pause, &QPushButton::clicked, this, &FolderDialog::togglePause);
    connect(m_remove, &QPushButton::clicked, this, &FolderDialog::removeFolder);
    connect(m_folders, &QListWidget::currentItemChanged, this, &FolderDialog::showDetail);
    connect(m_folders, &QListWidget::itemDoubleClicked, this, &FolderDialog::openFolder);

    // Les signaux du moteur arrivent par rafales (un par fichier) : regroupés
    m_refresh = new QTimer(this);
    m_refresh->setSingleShot(true);
    m_refresh->setInterval(300);
    connect(m_refresh, &QTimer::timeout, this, &FolderDialog::refresh);
    const auto later = [this] {
        if (!m_refresh->isActive())
            m_refresh->start();
    };
    connect(&m_engine, &Engine::foldersChanged, this, later);
    connect(&m_engine, &Engine::offersChanged, this, later);
    connect(&m_engine, &Engine::pullStateChanged, this, later);
    connect(&m_engine, &Engine::fileApplied, this, later);
    refresh();
    offerSelected();
}

QString FolderDialog::deviceName(const QString &device) const
{
    const QString name = m_hooks.deviceName ? m_hooks.deviceName(device) : QString();
    return name.isEmpty() ? tr("Poste %1…").arg(device.left(8)) : name;
}

QStringList FolderDialog::conflictCopies(const QString &folderId) const
{
    QStringList out;
    if (const Index *local = m_engine.localIndex(folderId))
        for (const FileEntry &e : local->entries())
            if (!e.deleted && e.path.section(QLatin1Char('/'), -1).contains(QLatin1String(".sync-conflict-")))
                out << e.path;
    return out;
}

QString FolderDialog::currentFolder() const
{
    const QListWidgetItem *item = m_folders->currentItem();
    return item ? item->data(FolderRole).toString() : QString();
}

void FolderDialog::refresh()
{
    const bool alone = !m_hooks.devices || m_hooks.devices().isEmpty();
    m_intro->setText(
        alone && m_engine.folders().isEmpty()
            ? tr("Aucun autre poste n'est lié à votre compte. Pour synchroniser des dossiers, liez-en un : ⋮ → Mes "
                 "postes → Lier un autre poste…")
            : tr("Un dossier synchronisé reste le même sur vos postes : ce qui change sur l'un gagne les autres, par "
                 "Tor, de poste à poste. Un fichier supprimé ou remplacé est gardé 30 jours dans %1 ; en cas de "
                 "conflit, les deux versions sont gardées.")
                  .arg(QLatin1String(VersionsDirName)));
    fillOffers();
    fillFolders();
}

void FolderDialog::fillOffers()
{
    const QString device = m_offers->currentItem() ? m_offers->currentItem()->data(DeviceRole).toString() : QString();
    const QString folder = m_offers->currentItem() ? m_offers->currentItem()->data(FolderRole).toString() : QString();
    m_offers->clear();
    for (const Offer &o : m_engine.offers()) {
        auto *item = new QListWidgetItem(tr("« %1 », proposé par %2").arg(o.label, deviceName(o.device)), m_offers);
        item->setData(DeviceRole, o.device);
        item->setData(FolderRole, o.folderId);
        if (o.device == device && o.folderId == folder)
            m_offers->setCurrentItem(item);
    }
    if (!m_offers->currentItem() && m_offers->count())
        m_offers->setCurrentRow(0);
    m_offerBox->setVisible(m_offers->count() > 0);
}

QString FolderDialog::statusOf(const Folder &folder) const
{
    QString status;
    const ScanResult *scan = m_engine.lastScan(folder.id);
    const PullState pull = m_engine.pullState(folder.id);
    int online = 0;
    for (const QString &d : folder.devices)
        online += m_hooks.online && m_hooks.online(d) ? 1 : 0;
    if (folder.paused)
        status = tr("en pause");
    else if (scan && !scan->error.isEmpty())
        status = tr("⚠ %1").arg(scan->error);
    else if (m_engine.scanning(folder.id) && !scan)
        status = tr("analyse en cours…"); // premier parcours : rien d'autre à dire encore
    else if (!pull.problems.isEmpty())
        status = tr("⚠ %n fichier(s) en échec", nullptr, int(pull.problems.size()));
    else if (pull.needed > 0)
        status = tr("%n fichier(s) à récupérer", nullptr, pull.needed) +
                 (online == 0 ? QStringLiteral(" (") + tr("aucun poste en ligne") + QLatin1Char(')') : QString());
    else if (m_engine.scanning(folder.id))
        status = tr("analyse en cours…");
    else
        status = tr("à jour");
    const int conflicts = int(conflictCopies(folder.id).size());
    if (conflicts > 0)
        status += QStringLiteral(" · ") + tr("%n conflit(s)", nullptr, conflicts);
    return tr("%1 · %2 · %n poste(s) en ligne sur %3", nullptr, online)
        .arg(typeName(folder.type), status)
        .arg(folder.devices.size());
}

void FolderDialog::fillFolders()
{
    const QString current = currentFolder();
    m_folders->clear();
    QList<Folder> list = m_engine.folders();
    std::sort(list.begin(), list.end(), [](const Folder &a, const Folder &b) {
        return QString::localeAwareCompare(a.label, b.label) < 0;
    });
    for (const Folder &f : list) {
        auto *item = new QListWidgetItem(
            QStringLiteral("%1\n%2\n%3").arg(f.label, QDir::toNativeSeparators(f.root), statusOf(f)), m_folders);
        item->setData(FolderRole, f.id);
        if (f.id == current)
            m_folders->setCurrentItem(item);
    }
    if (!m_folders->currentItem() && m_folders->count())
        m_folders->setCurrentRow(0);
    showDetail();
}

void FolderDialog::showDetail()
{
    const auto folder = m_engine.folder(currentFolder());
    for (QPushButton *b : {m_edit, m_open, m_scan, m_pause, m_remove})
        b->setEnabled(folder.has_value());
    if (!folder) {
        m_detail->clear();
        m_pause->setText(tr("Pause"));
        return;
    }
    m_pause->setText(folder->paused ? tr("Reprendre") : tr("Pause"));
    QStringList lines;
    const PullState pull = m_engine.pullState(folder->id);
    if (pull.needed > 0)
        lines << tr("À récupérer : %n fichier(s), %1 Mo", nullptr, pull.needed)
                     .arg(QLocale().toString(double(pull.neededBytes) / (1024 * 1024), 'f', 1));
    const auto listed = [&lines](const QString &title, const QList<Refusal> &items) {
        if (items.isEmpty())
            return;
        lines << title;
        for (int i = 0; i < items.size() && i < MaxListed; ++i)
            lines << QStringLiteral("  %1 — %2").arg(items.at(i).path, items.at(i).reason);
        if (items.size() > MaxListed)
            lines << QStringLiteral("  ") + tr("… et %n autre(s)", nullptr, int(items.size()) - MaxListed);
    };
    listed(tr("Pas appliqués (réessayés plus tard) :"), pull.problems);
    QList<Refusal> conflicts;
    for (const QString &path : conflictCopies(folder->id))
        conflicts << Refusal{path, tr("à comparer avec l'original, puis à supprimer")};
    listed(tr("Copies en conflit (modifiés sur deux postes à la fois) :"), conflicts);
    if (const ScanResult *scan = m_engine.lastScan(folder->id)) {
        listed(tr("Laissés de côté ici :"), scan->refused);
        if (!scan->busy.isEmpty())
            lines << tr("En cours d'écriture : %n fichier(s), vus au prochain passage", nullptr,
                        int(scan->busy.size()));
    }
    m_detail->setText(lines.join(QLatin1Char('\n')));
}

// ---------------------------------------------------------------- Actions

void FolderDialog::addFolder()
{
    const QStringList devices = m_hooks.devices ? m_hooks.devices() : QStringList();
    if (devices.isEmpty()) {
        PlainBox::information(this, windowTitle(),
                              tr("Aucun autre poste n'est lié à votre compte. Liez-en un d'abord : ⋮ → Mes postes "
                                 "→ Lier un autre poste…"));
        return;
    }
    Choice start;
    start.root = QDir::toNativeSeparators(QDir::homePath());
    const auto choice = askSettings(this, Mode::Add, start, devices, [this](const QString &d) { return deviceName(d); });
    if (!choice)
        return;
    QString error;
    const QString id = m_engine.addFolder(choice->root, choice->label, choice->type, choice->devices, &error);
    if (id.isEmpty()) {
        PlainBox::warning(this, windowTitle(), tr("Le dossier n'a pas pu être ajouté : %1").arg(error));
        return;
    }
    refresh();
    for (int i = 0; i < m_folders->count(); ++i)
        if (m_folders->item(i)->data(FolderRole).toString() == id)
            m_folders->setCurrentRow(i);
}

void FolderDialog::acceptOffer()
{
    const QListWidgetItem *item = m_offers->currentItem();
    if (!item)
        return;
    const QString device = item->data(DeviceRole).toString(), id = item->data(FolderRole).toString();
    QString label;
    for (const Offer &o : m_engine.offers())
        if (o.device == device && o.folderId == id)
            label = o.label;
    Choice start;
    start.label = label;
    // Un nom venu d'un autre poste : seulement s'il fait un nom de dossier valable, sinon « Dossier synchronisé »
    const QString name = checkPath(label) == label && !label.contains(QLatin1Char('/')) ? label
                                                                                      : tr("Dossier synchronisé");
    start.root = QDir::toNativeSeparators(QDir(QDir::homePath()).filePath(name));
    const auto choice = askSettings(this, Mode::Accept, start, {}, {});
    if (!choice)
        return;
    QString error;
    if (!m_engine.acceptOffer(device, id, choice->root, choice->type, &error)) {
        PlainBox::warning(this, windowTitle(), tr("Le dossier n'a pas pu être accepté : %1").arg(error));
        return;
    }
    refresh();
}

void FolderDialog::declineOffer()
{
    const QListWidgetItem *item = m_offers->currentItem();
    if (item)
        m_engine.declineOffer(item->data(DeviceRole).toString(), item->data(FolderRole).toString());
    refresh();
}

void FolderDialog::editFolder()
{
    const auto folder = m_engine.folder(currentFolder());
    if (!folder)
        return;
    QStringList devices = m_hooks.devices ? m_hooks.devices() : QStringList();
    for (const QString &d : folder->devices)
        if (!devices.contains(d))
            devices << d; // délié depuis, mais encore du dossier
    Choice start{QDir::toNativeSeparators(folder->root), folder->label, folder->type, folder->devices};
    const auto choice =
        askSettings(this, Mode::Edit, start, devices, [this](const QString &d) { return deviceName(d); });
    if (!choice || !m_engine.folder(folder->id))
        return;
    m_engine.setType(folder->id, choice->type);
    for (const QString &d : choice->devices)
        if (!folder->devices.contains(d))
            m_engine.shareWith(folder->id, d);
    refresh();
}

void FolderDialog::openFolder()
{
    if (const auto folder = m_engine.folder(currentFolder()))
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder->root));
}

void FolderDialog::scanNow()
{
    const QString id = currentFolder();
    if (!id.isEmpty())
        m_engine.rescan(id);
    refresh();
}

void FolderDialog::togglePause()
{
    if (const auto folder = m_engine.folder(currentFolder()))
        m_engine.setPaused(folder->id, !folder->paused);
    refresh();
}

void FolderDialog::removeFolder()
{
    const auto folder = m_engine.folder(currentFolder());
    if (!folder)
        return;
    if (PlainBox::question(this, tr("Ne plus synchroniser"),
                           tr("Ne plus synchroniser « %1 » ?\n\nLes fichiers restent dans le dossier, sur ce poste "
                              "comme sur les autres ; ils ne sont simplement plus échangés depuis ce poste.")
                               .arg(folder->label)) != QMessageBox::Yes)
        return;
    m_engine.removeFolder(folder->id);
    refresh();
}

} // namespace FolderSync
