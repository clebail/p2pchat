#include "scriptdailydialog.h"
#include "touchmode.h"

#include "chatstyle.h"
#include "conversation.h"
#include "appsession.h"
#include "appview.h"
#include "package.h"
#include "script.h"
#include "scriptrules.h"
#include "spellchecker.h"

#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QTimer>

namespace {

// Un mot sans accents, en capitales (« œuf » -> « OEUF ») : ce que compare known()
QString folded(const QString &word)
{
    QString out;
    for (const QChar c : word.trimmed().normalized(QString::NormalizationForm_D)) {
        if (c.category() == QChar::Mark_NonSpacing)
            continue; // accent détaché par la décomposition
        const QChar u = c.toUpper();
        if (u == QChar(0x152)) // Œ
            out += QLatin1String("OE");
        else if (u == QChar(0xC6)) // Æ
            out += QLatin1String("AE");
        else
            out += u;
    }
    return out;
}

} // namespace

ScriptDailyDialog::ScriptDailyDialog(Conversation &conversation, const QString &game, QWidget *parent)
    : DailyDialog(conversation, game, parent),
      m_session(std::make_unique<AppSession>([this](const QString &error) { showHint(error, true); }))
{
    m_view = new AppView(this);
    setPlayArea(m_view);
    m_buttons = new ButtonRow(this, MaxButtons, [this](const QString &id) { input({{"action", id}}); });
    actionRow()->addLayout(m_buttons);
    m_hint = new QLabel(this);
    m_hint->setTextFormat(Qt::PlainText);
    // Sous la rangée, pas à côté des boutons : une phrase longue y élargirait la fenêtre (hors de l'écran du téléphone)
    m_hint->setWordWrap(true);
    m_hint->setMinimumHeight(m_hint->fontMetrics().height()); // la ligne reste là, vide ou non : le plateau ne saute pas
    addBelowActions(m_hint);
    AppSession::connectView(m_view, this, [this](const QJsonObject &event) { input(event); });
    m_tick = new QTimer(this);
    connect(m_tick, &QTimer::timeout, this, [this] { input({{"tick", true}}); });

    const Apps::Package *package = conversation.dailyPackage(game);
    setWindowTitle(tr("%1 du %2").arg(package ? package->name : game, QLocale().toString(day(), QLocale::LongFormat)));
    if (TouchMode::enabled())
        setWindowState(windowState() | Qt::WindowMaximized); // téléphone : tout l'écran
    else
        resize(420, 700);
    if (!m_session->load(package))
        return;
    if (!package->icon.isEmpty())
        setWindowIcon(ChatStyle::emojiIcon(package->icon));
    if (Daily::Board *b = board())
        m_session->setContext(b->rules().context()); // celui des règles : même seed, même langue
    m_view->setAssets(package->assets);
    // Dictionnaire demandé par le paquet, s'il est installé : chargé une fois pour cette fenêtre
    if (!package->dictionary.isEmpty() && SpellChecker::supported()) {
        const QString dic = SpellChecker::findDictionary(package->dictionary);
        if (!dic.isEmpty()) {
            m_spell = std::make_unique<SpellChecker>();
            if (!m_spell->load(dic))
                m_spell.reset();
        }
    }
    const SpellChecker *spell = m_spell.get();
    m_session->script().setWordCheck([spell](const QString &word) { return known(spell, word); });
    QJsonValue rules;
    if (m_session->has(QStringLiteral("rules")) && call(QStringLiteral("rules"), {}, &rules))
        setRules(rules.toString().left(2000));
    refresh();
}

ScriptDailyDialog::~ScriptDailyDialog() = default;

bool ScriptDailyDialog::known(const SpellChecker *spell, const QString &word)
{
    if (!spell || !spell->isLoaded())
        return true;
    const QString lower = word.toLower();
    if (spell->isCorrect(lower))
        return true;
    // Le dictionnaire veut les accents (« école ») : une suggestion qui redonne le même mot sans eux suffit
    const QString target = folded(word);
    for (const QString &s : spell->suggestions(lower, 10))
        if (folded(s) == target)
            return true;
    return false;
}

QString ScriptDailyDialog::hint() const
{
    return m_hint->text();
}

QJsonValue ScriptDailyDialog::dayData() const
{
    Daily::Board *b = board();
    return b ? b->rules().dayData(day()) : QJsonValue();
}

bool ScriptDailyDialog::call(const QString &function, const QJsonArray &args, QJsonValue *result) const
{
    return m_session->call(function, args, result); // l'erreur est montrée (cf. showHint)
}

QString ScriptDailyDialog::scoreText(const Daily::Score &score) const
{
    QJsonValue text;
    if (m_session->has(QStringLiteral("score"))
        && call(QStringLiteral("score"),
                {QJsonObject{{"solved", score.solved},
                             {"rank", score.rank},
                             {"ms", double(score.ms)},
                             {"time", Conversation::formatDuration(score.ms)}}},
                &text)
        && text.isString())
        return text.toString().left(100);
    return DailyDialog::scoreText(score);
}

void ScriptDailyDialog::render()
{
    QJsonValue scene;
    const bool drawn = call(QStringLiteral("render"), {dayData(), m_state}, &scene);
    if (drawn)
        m_view->setScene(scene.toObject());
    // Une animation : un {tick} au rythme demandé, tant que la scène le demande (une app en erreur n'en a plus)
    const QJsonValue tick = scene.toObject().value(QStringLiteral("tick"));
    if (drawn && tick.isDouble() && tick.toDouble() > 0) {
        const int ms = int(qBound(double(MinTickMs), tick.toDouble(), 60.0 * 1000));
        if (!m_tick->isActive() || m_tick->interval() != ms)
            m_tick->start(ms);
    } else {
        m_tick->stop();
    }
    renderButtons();
}

void ScriptDailyDialog::renderButtons()
{
    QJsonValue buttons;
    if (!m_session->has(QStringLiteral("buttons")) || !call(QStringLiteral("buttons"), {dayData(), m_state}, &buttons))
        buttons = QJsonArray();
    m_buttons->setButtons(buttons.toArray());
}

void ScriptDailyDialog::ended()
{
    QJsonValue text;
    if (m_session->has(QStringLiteral("ended"))
        && call(QStringLiteral("ended"), {dayData(), m_state}, &text) && text.isString())
        showHint(text.toString().left(200), true);
}

void ScriptDailyDialog::start()
{
    QJsonValue view;
    const QString saved = conversation()->dailyProgress(game(), day());
    if (call(QStringLiteral("start"), {dayData(), saved}, &view))
        m_state = view.toObject();
    render();
}

void ScriptDailyDialog::showPlayed(const QString &payload)
{
    QJsonValue view;
    if (call(QStringLiteral("played"), {dayData(), payload}, &view))
        m_state = view.toObject();
    render();
    ended();
}

void ScriptDailyDialog::input(const QJsonObject &event)
{
    QJsonValue answer;
    if (m_state.isEmpty() || !call(QStringLiteral("input"), {dayData(), m_state, event}, &answer))
        return;
    const QJsonObject r = answer.toObject();
    if (r.value(QStringLiteral("view")).isObject())
        m_state = r.value(QStringLiteral("view")).toObject();
    render();
    // L'indication ne remplace ni la partie gardée ni la fin de partie : une app peut renvoyer les trois (Filo)
    const QString hint = r.value(QStringLiteral("hint")).toString();
    if (!hint.isEmpty())
        showHint(hint.left(200));
    Conversation *c = conversation();
    const bool done = r.value(QStringLiteral("done")).toBool();
    // Partie en cours : gardée si on ferme la fenêtre ; finie, elle ne s'efface qu'une fois le résultat publié
    if (r.contains(QStringLiteral("save")) && c && !done) {
        if (hint.isEmpty())
            m_hint->clear();
        c->setDailyProgress(game(), day(), r.value(QStringLiteral("save")).toString().left(1000));
    }
    if (done) {
        const QJsonValue data = dayData(), state = m_state;
        const bool published = finish([this, data, state](qint64 ms) -> std::optional<QString> {
            QJsonValue payload;
            if (!call(QStringLiteral("result"), {data, state, double(ms)}, &payload))
                return std::nullopt; // l'erreur est affichée (cf. call)
            return payload.isString() ? std::optional<QString>(payload.toString()) : std::nullopt;
        });
        if (published)
            ended();
    }
}

void ScriptDailyDialog::showHint(const QString &hint, bool lasting)
{
    m_hint->setText(hint);
    if (!lasting)
        QTimer::singleShot(2500, m_hint, [this, hint] {
            if (m_hint->text() == hint)
                m_hint->clear();
        });
}
