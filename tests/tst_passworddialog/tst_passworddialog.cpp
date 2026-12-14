#include "crypto.h"
#include "passworddialog.h"
#include "passwordstore.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QtTest>

#include <memory>

using Passwords::Entry;
using Passwords::PasswordDialog;
using Passwords::Store;

// Le gestionnaire de mots de passe à l'écran : première fois, ajout, recherche, copie, verrouillage
class TestPasswordDialog : public QObject
{
    Q_OBJECT

private:
    class Dir : public Passwords::Directory
    {
    public:
        QByteArray seed = Ed25519::generateSeed();
        QString ownDevice() const override { return QString(56, QLatin1Char('a')) + ".onion"; }
        QByteArray ownSigningSeed() const override { return seed; }
        QByteArray signingKey(const QString &) const override { return {}; }
        bool allowed(const QString &vault, const QString &device) const override
        {
            return vaults().contains(vault) && device == ownDevice();
        }
        QStringList vaults() const override { return {Passwords::personal(), "famille"}; }
    };

    std::unique_ptr<QTemporaryDir> m_tmp;
    Dir m_dir;
    std::unique_ptr<Store> m_store;
    std::unique_ptr<PasswordDialog> m_dialog;

    template <typename T> T *find(const QString &name) const
    {
        T *w = m_dialog->findChild<T *>(name);
        if (!w)
            qWarning("introuvable : %s", qPrintable(name));
        return w;
    }

    QWidget *page() const { return m_dialog->findChild<QStackedWidget *>()->currentWidget(); }

    // La prochaine fenêtre modale (dialogue d'entrée, question), quand elle s'ouvre
    void whenModal(std::function<void(QWidget *)> act)
    {
        QTimer::singleShot(0, this, [act] {
            QWidget *w = QApplication::activeModalWidget();
            QVERIFY(w);
            act(w);
        });
    }

    void addEntry(const QString &title, const QString &login, const QString &password)
    {
        whenModal([=](QWidget *dlg) {
            dlg->findChild<QLineEdit *>("title")->setText(title);
            dlg->findChild<QLineEdit *>("url")->setText("https://" + title.toLower() + ".example");
            dlg->findChild<QLineEdit *>("login")->setText(login);
            dlg->findChild<QLineEdit *>("password")->setText(password);
            dlg->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        find<QPushButton>("add")->click();
    }

    QStringList listed() const
    {
        QStringList out;
        auto *list = m_dialog->findChild<QListWidget *>("entries");
        for (int i = 0; i < list->count(); ++i)
            out << list->item(i)->text();
        return out;
    }

    void select(const QString &title)
    {
        auto *list = m_dialog->findChild<QListWidget *>("entries");
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->text().startsWith(title))
                list->setCurrentRow(i);
    }

private slots:
    void init()
    {
        m_tmp = std::make_unique<QTemporaryDir>();
        m_store = std::make_unique<Store>(m_tmp->filePath("passwords.json"), m_dir, 10);
        m_dialog = std::make_unique<PasswordDialog>(*m_store);
        m_dialog->show();
    }

    void cleanup()
    {
        m_dialog.reset();
        m_store.reset();
    }

    void sharedVaultIsCreatedAndFilled()
    {
        QVERIFY(m_store->setMasterPassword("une longue phrase"));
        PasswordDialog::Hooks hooks;
        hooks.vaultName = [](const QString &v) { return v == "famille" ? QString("Famille") : QString(); };
        hooks.conversations = [] { return QList<QPair<QString, QString>>{{"famille", "Famille"}}; };
        m_dialog->setHooks(hooks);
        auto *vault = find<QComboBox>("vault");
        QVERIFY(vault->isHidden()); // un seul coffre : pas de choix
        addEntry("Netflix", "moi", "film");

        // ⋯ → Créer un coffre partagé… : la conversation choisie
        whenModal([](QWidget *dlg) {
            QCOMPARE(dlg->findChild<QComboBox *>("conversation")->currentText(), QString("Famille"));
            dlg->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        QAction *create = nullptr;
        for (QAction *a : m_dialog->findChildren<QAction *>())
            if (a->text().startsWith("Créer un coffre partagé"))
                create = a;
        QVERIFY(create);
        create->trigger();
        QVERIFY(m_store->exists("famille"));
        QVERIFY(!vault->isHidden());
        QCOMPARE(vault->currentData().toString(), QString("famille"));
        QVERIFY(listed().isEmpty());

        // L'entrée personnelle déplacée dans le coffre partagé
        vault->setCurrentIndex(vault->findData(Passwords::personal()));
        select("Netflix");
        QTimer::singleShot(0, this, [] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QVERIFY(menu);
            menu->actions().first()->trigger();
            menu->close();
        });
        find<QPushButton>("move")->click();
        QCOMPARE(vault->currentData().toString(), QString("famille"));
        QCOMPARE(listed().size(), 1);
        QVERIFY(m_store->entries(Passwords::personal()).isEmpty());
        QCOMPARE(m_store->entries("famille").first().password, QString("film"));
    }

    void firstTimeAsksForAMasterPassword()
    {
        QCOMPARE(page()->findChild<QLineEdit *>("newMaster"), find<QLineEdit>("newMaster"));
        auto *error = find<QLabel>("setupError");
        find<QLineEdit>("newMaster")->setText("court");
        find<QLineEdit>("newMasterAgain")->setText("court");
        find<QPushButton>("createMaster")->click();
        QVERIFY(!error->text().isEmpty());
        QVERIFY(!m_store->hasMasterPassword());
        find<QLineEdit>("newMaster")->setText("une longue phrase");
        find<QLineEdit>("newMasterAgain")->setText("une autre phrase");
        find<QPushButton>("createMaster")->click();
        QVERIFY(!m_store->hasMasterPassword());
        find<QLineEdit>("newMasterAgain")->setText("une longue phrase");
        find<QPushButton>("createMaster")->click();
        QVERIFY(m_store->hasMasterPassword());
        QVERIFY(m_store->isUnlocked());
        QCOMPARE(page()->findChild<QListWidget *>("entries"), find<QListWidget>("entries"));
        QVERIFY(find<QLineEdit>("newMaster")->text().isEmpty()); // rien ne reste dans les champs
    }

    void entriesAreAddedFoundAndShown()
    {
        QVERIFY(m_store->setMasterPassword("une longue phrase"));
        addEntry("Banque", "moi", "s3cret");
        addEntry("Mail", "moi@mail.example", "autre");
        QCOMPARE(listed(), (QStringList{"Banque\nmoi", "Mail\nmoi@mail.example"}));
        QCOMPARE(m_store->entries(Passwords::personal()).size(), 2);

        find<QLineEdit>("search")->setText("mail");
        QCOMPARE(listed(), QStringList{"Mail\nmoi@mail.example"});
        find<QLineEdit>("search")->setText("banque.example"); // dans l'adresse du site aussi
        QCOMPARE(listed(), QStringList{"Banque\nmoi"});
        find<QLineEdit>("search")->clear();

        select("Banque");
        QCOMPARE(find<QLabel>("title")->text(), QString("Banque"));
        QCOMPARE(find<QLabel>("login")->text(), QString("moi"));
        QVERIFY(!find<QLabel>("password")->text().contains("s3cret")); // masqué
        find<QToolButton>("showPassword")->click();
        QCOMPARE(find<QLabel>("password")->text(), QString("s3cret"));
        select("Mail");
        QVERIFY(!find<QLabel>("password")->text().contains("autre")); // de nouveau masqué
        QVERIFY(find<QLabel>("edited")->text().contains("ce poste"));
    }

    void entriesAreEditedAndRemoved()
    {
        QVERIFY(m_store->setMasterPassword("une longue phrase"));
        addEntry("Banque", "moi", "un");
        select("Banque");
        whenModal([](QWidget *dlg) {
            QCOMPARE(dlg->findChild<QLineEdit *>("password")->text(), QString("un"));
            dlg->findChild<QPushButton *>("generate")->click();
            QCOMPARE(dlg->findChild<QLineEdit *>("password")->text().size(), 20);
            dlg->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        find<QPushButton>("edit")->click();
        const QList<Entry> entries = m_store->entries(Passwords::personal());
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.first().password.size(), 20);

        whenModal([](QWidget *box) { qobject_cast<QMessageBox *>(box)->button(QMessageBox::Yes)->click(); });
        find<QPushButton>("remove")->click();
        QVERIFY(m_store->entries(Passwords::personal()).isEmpty());
        QVERIFY(listed().isEmpty());
    }

    void copiedSecretsLeaveTheClipboard()
    {
        QVERIFY(m_store->setMasterPassword("une longue phrase"));
        m_dialog->setDelays(150, PasswordDialog::IdleLockMs);
        addEntry("Banque", "moi", "s3cret");
        select("Banque");
        QClipboard *clipboard = QGuiApplication::clipboard();
        find<QToolButton>("copyPassword")->click();
        QCOMPARE(clipboard->text(), QString("s3cret"));
        QCOMPARE(clipboard->mimeData()->data("x-kde-passwordManagerHint"), QByteArray("secret"));
        QTRY_VERIFY(clipboard->text().isEmpty());

        // Remplacé entre-temps par autre chose : laissé tel quel
        find<QToolButton>("copyLogin")->click();
        QCOMPARE(clipboard->text(), QString("moi"));
        clipboard->setText("copié ailleurs");
        QTest::qWait(300);
        QCOMPARE(clipboard->text(), QString("copié ailleurs"));
    }

    void idleVaultLocksItself()
    {
        QVERIFY(m_store->setMasterPassword("une longue phrase"));
        addEntry("Banque", "moi", "s3cret");
        m_dialog->setDelays(PasswordDialog::ClipboardMs, 200);
        QTRY_VERIFY(!m_store->isUnlocked());
        QCOMPARE(page()->findChild<QLineEdit *>("master"), find<QLineEdit>("master"));
        QVERIFY(listed().isEmpty());
        QVERIFY(find<QLabel>("title")->text().isEmpty()); // plus rien à l'écran

        find<QLineEdit>("master")->setText("mauvais");
        find<QPushButton>("unlock")->click();
        QVERIFY(!m_store->isUnlocked());
        QVERIFY(!find<QLabel>("unlockError")->text().isEmpty());
        QVERIFY(find<QLineEdit>("master")->text().isEmpty());
        find<QLineEdit>("master")->setText("une longue phrase");
        find<QPushButton>("unlock")->click();
        QVERIFY(m_store->isUnlocked());
        QCOMPARE(listed(), QStringList{"Banque\nmoi"});
    }
};

int main(int argc, char *argv[])
{
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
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
    TestPasswordDialog test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_passworddialog.moc"
