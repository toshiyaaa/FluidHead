#include "ui/DeckDialog.h"

#include "core/Lang.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace fh {

DeckDialog::DeckDialog(deck::Controller *controller, QWidget *parent)
    : QDialog(parent), m_controller(controller), m_settings(deck::Settings::load())
{
    setWindowTitle(QStringLiteral("Stream Deck"));
    auto *lay = new QVBoxLayout(this);
    lay->setSizeConstraint(QLayout::SetFixedSize);  // follows the number of keys
    m_on = new QCheckBox(L("Use a Stream Deck with FluidHead", "Stream Deck を FluidHead で使う"), this);
    m_on->setChecked(m_settings.enabled);
    connect(m_on, &QCheckBox::toggled, this, [this](bool on) {
        m_settings.enabled = on;
        apply();
    });
    lay->addWidget(m_on);
    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    m_status->setMinimumWidth(480);
    m_status->setProperty("role", QStringLiteral("note"));
    lay->addWidget(m_status);

    auto *row = new QHBoxLayout;
    row->addWidget(new QLabel(L("Brightness", "明るさ"), this));
    m_brightness = new QSlider(Qt::Horizontal, this);
    m_brightness->setRange(5, 100);
    m_brightness->setValue(m_settings.brightness);
    connect(m_brightness, &QSlider::valueChanged, this, [this](int v) {
        m_settings.brightness = v;
        apply();
    });
    row->addWidget(m_brightness, 1);
    row->addSpacing(16);
    row->addWidget(new QLabel(L("Model", "機種"), this));
    m_model = new QComboBox(this);
    for (deck::ModelKind k : deck::allModels()) m_model->addItem(QString::fromLatin1(deck::modelInfo(k).name), int(k));
    if (const auto c = controller->connected(); !c.isEmpty()) m_model->setCurrentIndex(m_model->findData(int(c.first().kind)));
    connect(m_model, &QComboBox::currentIndexChanged, this, &DeckDialog::rebuild);
    row->addWidget(m_model);
    lay->addLayout(row);

    auto *pages = new QHBoxLayout;
    const auto button = [&](const QString &text, const QString &tip, auto f) {
        auto *b = new QPushButton(text, this);
        b->setAutoDefault(false);
        b->setToolTip(tip);
        connect(b, &QPushButton::clicked, this, f);
        pages->addWidget(b);
        return b;
    };
    button(QStringLiteral("◀"), L("Previous page", "前のページ"), [this] {
        --m_page;
        refresh();
    });
    m_pageText = new QLabel(this);
    pages->addWidget(m_pageText);
    button(QStringLiteral("▶"), L("Next page", "次のページ"), [this] {
        ++m_page;
        refresh();
    });
    m_addPage = button(L("Add page", "ページを追加"), L("An empty page after this one", "このページの後ろに空のページを足します"), [this] {
        change([this](deck::Layout &l) { l.pages.insert(++m_page, QStringList(deck::modelInfo(kind()).keyCount, deck::noAction())); });
    });
    m_removePage = button(L("Delete page", "ページを削除"), L("Deletes the page shown", "表示しているページを削除します"), [this] {
        change([this](deck::Layout &l) { l.pages.removeAt(m_page); });
    });
    pages->addStretch();
    button(L("Default keys", "既定の割り当てに戻す"), L("Brings back the original keys of this model", "この機種の割り当てを最初の状態に戻します"), [this] {
        m_settings.layouts.remove(int(kind()));
        apply();
        rebuild();
    });
    lay->addLayout(pages);
    m_keysPlace = new QVBoxLayout;
    lay->addLayout(m_keysPlace, 1);
    auto *hint = new QLabel(L("Click a key to choose what it does.", "キーをクリックすると、はたらきを選べます。"), this);
    hint->setProperty("role", QStringLiteral("note"));
    lay->addWidget(hint);
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(bb);

    connect(controller, &deck::Controller::statusChanged, this, &DeckDialog::refresh);
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &DeckDialog::refresh);
    timer->start(300);
    rebuild();
}

deck::ModelKind DeckDialog::kind() const { return deck::ModelKind(m_model->currentData().toInt()); }

void DeckDialog::change(const std::function<void(deck::Layout &)> &f)
{
    deck::Layout l = m_settings.layout(kind());
    f(l);
    m_settings.layouts.insert(int(kind()), l);
    apply();
}

void DeckDialog::apply()
{
    m_settings.save();
    m_controller->apply(m_settings);
    refresh();
}

void DeckDialog::rebuild()
{
    const deck::ModelInfo &m = deck::modelInfo(kind());
    m_page = 0;
    m_keys.clear();
    delete m_keysBox;
    m_keysBox = new QWidget(this);
    m_keysPlace->addWidget(m_keysBox, 1, Qt::AlignCenter);
    auto *grid = new QGridLayout(m_keysBox);
    grid->setSpacing(8);
    for (int i = 0; i < m.keyCount; ++i) {
        auto *b = new QPushButton(m_keysBox);
        b->setAutoDefault(false);
        b->setStyleSheet(QStringLiteral("padding: 0"));
        b->setIconSize({72, 72});
        b->setFixedSize(82, 82);
        connect(b, &QPushButton::clicked, this, [this, i] { chooseAction(i); });
        grid->addWidget(b, i / m.columns, i % m.columns);
        m_keys << b;
    }
    const QStringList now = m_settings.layout(kind()).dials;
    for (int i = 0; i < m.dialCount; ++i) {
        auto *c = new QComboBox(m_keysBox);
        for (const auto &a : deck::dialActions()) c->addItem(a.name, a.id);
        c->setCurrentIndex(c->findData(now.value(i)));
        c->setToolTip(L("What dial %1 does", "ダイヤル %1 のはたらき").arg(i + 1));
        connect(c, &QComboBox::activated, this, [this, c, i] {
            change([&](deck::Layout &l) { l.dials[i] = c->currentData().toString(); });
        });
        grid->addWidget(c, m.rows, i);
    }
    refresh();
}

void DeckDialog::chooseAction(int key)
{
    QMenu menu(this);
    QMenu *sub = nullptr;
    QString group;
    const QString now = m_settings.layout(kind()).pages[m_page].value(key);
    const auto add = [&](QMenu *to, const QString &id, const QString &name) {
        QAction *a = to->addAction(name);
        a->setData(id);
        a->setCheckable(true);
        a->setChecked(id == now);
    };
    add(&menu, deck::noAction(), L("Nothing", "なし"));
    for (const auto &a : deck::keyActions()) {
        if (!sub || a.group != group) {
            group = a.group;
            sub = menu.addMenu(group);
        }
        add(sub, a.id, a.name);
    }
    const QAction *a = menu.exec(m_keys[key]->mapToGlobal(QPoint(0, m_keys[key]->height())));
    if (!a || a->data().toString().isEmpty()) return;
    const QString id = a->data().toString();
    change([&](deck::Layout &l) { l.pages[m_page][key] = id; });
}

void DeckDialog::refresh()
{
    const deck::Layout l = m_settings.layout(kind());
    m_page = std::clamp(m_page, 0, int(l.pages.size()) - 1);
    m_pageText->setText(L("Page %1 of %2", "ページ %1／%2").arg(m_page + 1).arg(l.pages.size()));
    m_addPage->setEnabled(l.pages.size() < deck::kMaxPages);
    m_removePage->setEnabled(l.pages.size() > 1);
    for (int i = 0; i < m_keys.size(); ++i) {
        const QString id = l.pages[m_page].value(i);
        m_keys[i]->setIcon(QPixmap::fromImage(deck::renderKey(m_controller->look(id, m_page, int(l.pages.size())), 72)));
        m_keys[i]->setToolTip(deck::actionName(id));
    }
    QStringList text;
    if (!m_settings.enabled) {
        text << L("Off. Switch it on to use a Stream Deck connected by USB.", "オフです。USB でつないだ Stream Deck を使うには、オンにしてください。");
    } else {
        for (const auto &d : m_controller->connected()) text << L("Connected: %1", "つながっています：%1").arg(d.productName);
        for (const QString &f : m_controller->failures()) text << L("Cannot open %1", "開けません：%1").arg(f);
        if (text.isEmpty()) text << L("No Stream Deck found. Connect it by USB.", "Stream Deck が見つかりません。USB でつないでください。");
        if (m_controller->elgatoRunning())
            text << L("Elgato's Stream Deck software is running. Quit it, or both will use the keys.", "Elgato の Stream Deck ソフトが動いています。両方がキーを使ってしまうので、終了してください。");
    }
    m_status->setText(text.join(QLatin1Char('\n')));
}

} // namespace fh
