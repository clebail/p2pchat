#include "folderdialog.h"
#include "folderindex.h"
#include "syncengine.h"

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QGroupBox>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QtTest>

#include <functional>
#include <memory>

using namespace FolderSync;

// Les dossiers synchronisés à l'écran : ajouter, accepter ou refuser une offre, état et détail, pause, réglages,
// ne plus synchroniser. Un vrai moteur ; l'autre poste (B) n'est simulé que par ses messages
namespace {

struct SilentTransport : Transport
{
    QString ownDevice() const override { return QStringLiteral("A"); }
    void send(const QString &, const QJsonObject &) override {}
    void sendBinary(const QString &, quint8, const QByteArray &) override {}
    qint64 pendingBytes(const QString &) const override { return 0; }
    bool mayIntroduce(const QString &) const override { return false; }
};

} // namespace

class TestFolderDialog : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_tmp;
    SilentTransport m_transport;
    std::unique_ptr<Engine> m_engine;
    std::unique_ptr<FolderDialog> m_dialog;
    QStringList m_devices;

    template <typename T> T *find(const QString &name, QObject *in = nullptr) const
    {
        T *w = (in ? in : m_dialog.get())->findChild<T *>(name);
        if (!w)
            qWarning("introuvable : %s", qPrintable(name));
        return w;
    }

    // La prochaine fenêtre modale (réglages, question), quand elle s'ouvre
    void whenModal(std::function<void(QWidget *)> act)
    {
        QTimer::singleShot(0, this, [act] {
            QWidget *w = QApplication::activeModalWidget();
            QVERIFY(w);
            act(w);
        });
    }

    static void write(const QString &path, const QByteArray &content)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(content);
    }

    QListWidget *folders() const { return find<QListWidget>("folders"); }

    void open()
    {
        FolderDialog::Hooks hooks;
        hooks.devices = [this] { return m_devices; };
        hooks.deviceName = [](const QString &d) { return QStringLiteral("Portable %1").arg(d); };
        hooks.online = [](const QString &d) { return d == "B"; };
        m_dialog = std::make_unique<FolderDialog>(*m_engine, hooks);
        m_dialog->show();
    }

    // B propose un dossier
    void offer(const QString &id, const QString &label)
    {
        m_engine->onConnected("B");
        m_engine->onMessage("B", {{"t", "self-fs-hello"},
                                  {"f", QJsonArray{QJsonObject{{"id", id},
                                                               {"n", label},
                                                               {"e", QString(16, '1')},
                                                               {"k", "0"},
                                                               {"ke", QString(16, '0')},
                                                               {"ds", QJsonArray{}}}}}});
    }

private slots:
    void init()
    {
        m_tmp = std::make_unique<QTemporaryDir>();
        m_engine = std::make_unique<Engine>(m_tmp->filePath("donnees"), QByteArray(), m_transport);
        m_devices = QStringList{"B"};
    }

    void cleanup()
    {
        m_dialog.reset();
        m_engine.reset();
        m_tmp.reset();
    }

    void aloneThereIsNothingToShareWith()
    {
        m_devices.clear();
        open();
        QVERIFY(find<QLabel>("intro")->text().contains("Lier un autre poste"));
        QVERIFY(!find<QGroupBox>("offerBox")->isVisible()); // pas d'offre
        bool told = false;
        whenModal([&told](QWidget *w) {
            auto *box = qobject_cast<QMessageBox *>(w);
            QVERIFY(box);
            told = box->text().contains("Lier un autre poste");
            box->accept();
        });
        find<QPushButton>("add")->click();
        QVERIFY(told);
        QVERIFY(m_engine->folders().isEmpty());
        QCOMPARE(folders()->count(), 0);
        QVERIFY(!find<QPushButton>("remove")->isEnabled());
    }

    void addFolder()
    {
        m_devices = QStringList{"B", "C"};
        open();
        const QString root = m_tmp->filePath("Documents");
        write(root + "/a.txt", "a");
        whenModal([root](QWidget *w) {
            QCOMPARE(w->findChild<QLineEdit *>("label")->isReadOnly(), false);
            w->findChild<QLineEdit *>("root")->setText(root);
            w->findChild<QLineEdit *>("label")->setText("Mes documents");
            auto *type = w->findChild<QComboBox *>("type");
            type->setCurrentIndex(type->findData(int(FolderType::SendOnly)));
            auto *devices = w->findChild<QListWidget *>("devices");
            QCOMPARE(devices->count(), 2);
            QCOMPARE(devices->item(0)->text(), QString("Portable B"));
            devices->item(1)->setCheckState(Qt::Unchecked); // pas C
            w->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        find<QPushButton>("add")->click();
        QCOMPARE(m_engine->folders().size(), 1);
        const Folder f = m_engine->folders().constFirst();
        QCOMPARE(f.label, QString("Mes documents"));
        QCOMPARE(f.type, FolderType::SendOnly);
        QCOMPARE(f.devices, QStringList{"B"});
        QCOMPARE(m_engine->localIndex(f.id)->size(), 1); // parcouru
        QCOMPARE(folders()->count(), 1);
        const QString text = folders()->item(0)->text();
        QVERIFY(text.startsWith("Mes documents\n"));
        QVERIFY(text.contains(FolderDialog::typeName(FolderType::SendOnly)));
        QVERIFY(text.contains("à jour"));
        QVERIFY(find<QPushButton>("remove")->isEnabled());

        // Annulé : rien de plus
        whenModal([](QWidget *w) { w->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Cancel)->click(); });
        find<QPushButton>("add")->click();
        QCOMPARE(m_engine->folders().size(), 1);
    }

    void offersAreAcceptedOrDeclined()
    {
        open();
        const QString photos = Index::newFolderId(), other = Index::newFolderId();
        offer(photos, "Photos");
        offer(other, "<b>Autre</b>");
        auto *offers = find<QListWidget>("offers");
        QTRY_COMPARE(offers->count(), 2);
        QVERIFY(find<QGroupBox>("offerBox")->isVisible());
        QCOMPARE(offers->item(0)->text(), QString("« Photos », proposé par Portable B"));

        // Accepté : rangé où l'on veut, au type choisi ; le nom est celui de l'autre poste
        const QString root = m_tmp->filePath("ici/Photos");
        offers->setCurrentRow(0);
        whenModal([root](QWidget *w) {
            QVERIFY(w->findChild<QLineEdit *>("root")->text().endsWith("Photos"));
            QVERIFY(w->findChild<QLineEdit *>("label")->isReadOnly());
            QVERIFY(!w->findChild<QListWidget *>("devices"));
            w->findChild<QLineEdit *>("root")->setText(root);
            auto *type = w->findChild<QComboBox *>("type");
            type->setCurrentIndex(type->findData(int(FolderType::ReceiveOnly)));
            w->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        find<QPushButton>("accept")->click();
        QVERIFY(m_engine->folder(photos));
        QCOMPARE(m_engine->folder(photos)->root, root);
        QCOMPARE(m_engine->folder(photos)->type, FolderType::ReceiveOnly);
        QVERIFY(QFileInfo(root).isDir());
        QCOMPARE(offers->count(), 1);
        QCOMPARE(folders()->count(), 1);
        QVERIFY(folders()->item(0)->text().contains("1 poste(s) en ligne sur 1"));

        // Un nom qui ne fait pas un nom de dossier : un autre est proposé
        whenModal([](QWidget *w) {
            QVERIFY(w->findChild<QLineEdit *>("root")->text().endsWith("Dossier synchronisé"));
            w->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Cancel)->click();
        });
        find<QPushButton>("accept")->click();
        // Refusé : plus proposé
        find<QPushButton>("decline")->click();
        QVERIFY(m_engine->offers().isEmpty());
        QVERIFY(!find<QGroupBox>("offerBox")->isVisible());
        offer(other, "<b>Autre</b>");
        QTest::qWait(400);
        QVERIFY(m_engine->offers().isEmpty());
    }

    void scanningAndConflictsAreShown()
    {
        m_engine->setBackgroundScans(true);
        const QString root = m_tmp->filePath("Notes");
        write(root + "/notes.txt", QByteArray(4 * BlockBytes, 'n'));
        write(root + "/notes.sync-conflict-20261218-100000-b.txt", "l'autre version");
        const QString id = m_engine->addFolder(root, "Notes", FolderType::SendReceive, {"B"});
        QVERIFY(!id.isEmpty());
        QVERIFY(m_engine->scanning(id)); // le résultat attend la boucle d'événements
        open();
        QCOMPARE(folders()->count(), 1);
        QVERIFY2(folders()->item(0)->text().contains("analyse en cours"), qPrintable(folders()->item(0)->text()));
        QTRY_VERIFY(folders()->item(0)->text().contains("à jour"));
        QVERIFY(folders()->item(0)->text().contains("1 conflit(s)"));
        const QString detail = find<QLabel>("detail")->text();
        QVERIFY2(detail.contains("Copies en conflit") && detail.contains("notes.sync-conflict-20261218-100000-b.txt"),
                 qPrintable(detail));
    }

    void stateDetailPauseSettingsAndRemoval()
    {
        const QString root = m_tmp->filePath("Partage");
        write(root + "/bon.txt", "b");
#ifdef Q_OS_WIN
        // « : » ferait un flux secondaire de « mauvais » ; un nom trop long pour les autres systèmes, lui, s'écrit
        const QString bad = "mauvais" + QString(130, QChar(0xE9)) + ".txt"; // plus de 255 octets en UTF-8
#else
        const QString bad = "mauvais:nom.txt"; // interdit sous Windows
#endif
        write(root + "/" + bad, "m"); // refusé
        const QString id = m_engine->addFolder(root, "Partage", FolderType::SendReceive, {"B"});
        QVERIFY(!id.isEmpty());
        open();
        QCOMPARE(folders()->currentRow(), 0);
        const QString detail = find<QLabel>("detail")->text();
        QVERIFY2(detail.contains("Laissés de côté ici") && detail.contains(bad), qPrintable(detail));

        // Pause, reprise
        auto *pause = find<QPushButton>("pause");
        pause->click();
        QVERIFY(m_engine->folder(id)->paused);
        QCOMPARE(pause->text(), QString("Reprendre"));
        QVERIFY(folders()->item(0)->text().contains("en pause"));
        pause->click();
        QVERIFY(!m_engine->folder(id)->paused);

        // Réglages : le type, et un poste de plus (B reste coché, sans pouvoir être retiré)
        m_devices = QStringList{"B", "C"};
        whenModal([](QWidget *w) {
            QVERIFY(w->findChild<QLineEdit *>("root")->isReadOnly());
            auto *devices = w->findChild<QListWidget *>("devices");
            QCOMPARE(devices->item(0)->checkState(), Qt::Checked);
            QVERIFY(!(devices->item(0)->flags() & Qt::ItemIsEnabled));
            devices->item(1)->setCheckState(Qt::Checked);
            auto *type = w->findChild<QComboBox *>("type");
            type->setCurrentIndex(type->findData(int(FolderType::ReceiveOnly)));
            w->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        find<QPushButton>("edit")->click();
        QCOMPARE(m_engine->folder(id)->type, FolderType::ReceiveOnly);
        QCOMPARE(m_engine->folder(id)->devices, QStringList({"B", "C"}));

        // Ne plus synchroniser : demandé d'abord ; les fichiers restent
        whenModal([](QWidget *w) { qobject_cast<QMessageBox *>(w)->button(QMessageBox::No)->click(); });
        find<QPushButton>("remove")->click();
        QVERIFY(m_engine->folder(id));
        whenModal([](QWidget *w) { qobject_cast<QMessageBox *>(w)->button(QMessageBox::Yes)->click(); });
        find<QPushButton>("remove")->click();
        QVERIFY(!m_engine->folder(id));
        QCOMPARE(folders()->count(), 0);
        QVERIFY(QFile::exists(root + "/bon.txt"));
    }
};

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
#ifdef Q_OS_WIN
    // Qt 5 sous Windows : QMessageBox::showEvent demande le menu système de la fenêtre à l'interface native de la
    // plateforme, absente en « offscreen » (pointeur nul, plantage ; cf. tst_mainwindow). Inutile ici.
    struct SkipMessageBoxShow : QObject
    {
        bool eventFilter(QObject *o, QEvent *e) override
        {
            return e->type() == QEvent::Show && qobject_cast<QMessageBox *>(o);
        }
    } skipShow;
    if (QGuiApplication::platformName() == QLatin1String("offscreen"))
        app.installEventFilter(&skipShow);
#endif
    TestFolderDialog test;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&test, argc, argv);
}
#include "tst_folderdialog.moc"
