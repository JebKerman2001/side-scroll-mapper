#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDBusInterface>
#include <QDBusReply>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

namespace {

constexpr auto SERVICE_NAME = "side-scroll-mapper.service";
constexpr auto BUS_NAME = "org.sidescrollmapper.Daemon";
constexpr auto OBJECT_PATH = "/org/sidescrollmapper/Daemon";
constexpr auto INTERFACE_NAME = "org.sidescrollmapper.Daemon";

QString configPath() {
    return QDir::homePath() + "/.config/side-scroll-mapper/config.json";
}

QString readKdeButtonRebinds() {
    QFile f(QDir::homePath() + "/.config/kcminputrc");
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return "None detected (all side buttons follow app defaults)";
    }
    QTextStream in(&f);
    bool inSection = false;
    QString b1, b2;
    while (!in.atEnd()) {
        QString line = in.readLine().trimmed();
        if (line.startsWith('[')) {
            inSection = (line == "[ButtonRebinds][Mouse]");
            continue;
        }
        if (!inSection || line.isEmpty() || line.startsWith('#')) continue;
        auto eq = line.indexOf('=');
        if (eq <= 0) continue;
        QString key = line.left(eq).trimmed();
        QString val = line.mid(eq + 1).trimmed();
        if (key == "ExtraButton1") b1 = val;
        else if (key == "ExtraButton2") b2 = val;
    }
    QStringList parts;
    if (!b1.isEmpty()) parts << ("Back=" + b1);
    if (!b2.isEmpty()) parts << ("Forward=" + b2);
    if (parts.isEmpty()) return "None detected";
    return parts.join(", ") + " (Passthrough preserves these; overrides suppress raw button)";
}

QStringList splitCommaList(const QString &text) {
    QStringList out;
    for (const QString &part : text.split(',', Qt::SkipEmptyParts)) {
        QString trimmed = part.trimmed();
        if (!trimmed.isEmpty()) out << trimmed;
    }
    return out;
}

QString formatScrollSummary(const QJsonObject &rule) {
    const QString action = rule.value("action").toString("fast_scroll");
    const QString inv = rule.value("invert").toBool(false) ? " (inverted)" : "";
    if (action == "modifier_wheel") {
        QString mod = rule.value("modifier").toString("KEY_LEFTALT");
        mod.remove("KEY_LEFT");
        return mod.at(0).toUpper() + mod.mid(1).toLower() + " + Wheel" + inv;
    }
    if (action == "fast_scroll") {
        return QString::number(rule.value("multiplier").toInt(10)) + "x vertical" + inv;
    }
    if (action == "keys") {
        QString l = rule.value("key_left").toString();
        QString r = rule.value("key_right").toString();
        return (l.isEmpty() ? "-" : l) + " / " + (r.isEmpty() ? "-" : r);
    }
    if (action == "default") {
        return "Default scroll";
    }
    return "Native horizontal";
}

struct ButtonPreset {
    const char *label;
    const char *action;
    const char *key;
};

constexpr ButtonPreset BUTTON_PRESETS[] = {
    {"KDE / App Default", "passthrough", ""},
    {"Copy (Ctrl+C)", "key", "KEY_LEFTCTRL+KEY_C"},
    {"Paste (Ctrl+V)", "key", "KEY_LEFTCTRL+KEY_V"},
    {"Undo (Ctrl+Z)", "key", "KEY_LEFTCTRL+KEY_Z"},
    {"Redo (Ctrl+Shift+Z)", "key", "KEY_LEFTCTRL+KEY_LEFTSHIFT+KEY_Z"},
    {"Browser Back (Alt+Left)", "key", "KEY_LEFTALT+KEY_LEFT"},
    {"Browser Forward (Alt+Right)", "key", "KEY_LEFTALT+KEY_RIGHT"},
    {"Previous Tab (Ctrl+Shift+Tab)", "key", "KEY_LEFTCTRL+KEY_LEFTSHIFT+KEY_TAB"},
    {"Next Tab (Ctrl+Tab)", "key", "KEY_LEFTCTRL+KEY_TAB"},
    {"Mute / Unmute", "key", "KEY_MUTE"},
    {"Play / Pause", "key", "KEY_PLAYPAUSE"},
    {"Custom Key / Combo...", "custom", ""},
    {"Do Nothing (Disable)", "disabled", ""},
};

QString formatButtonSummary(const QJsonObject &rule, const QString &prefix) {
    const QString act = rule.value(prefix + "_action").toString("default");
    if (act == "default") return "Global default";
    if (act == "disabled") return "Do Nothing";
    if (act == "passthrough") return "KDE / App Default";
    if (act == "key") {
        QString k = rule.value(prefix + "_key").toString().trimmed();
        for (const auto &p : BUTTON_PRESETS) {
            if (QString::fromLatin1(p.action) == "key" &&
                k.compare(QString::fromLatin1(p.key), Qt::CaseInsensitive) == 0) {
                return QString::fromLatin1(p.label);
            }
        }
        return k.isEmpty() ? "Custom (?)" : k;
    }
    return "Global default";
}

void selectButtonPreset(QComboBox *combo, QLineEdit *edit, const QString &act, const QString &keyVal) {
    QString targetData = act;
    if (act == "key") {
        QString trimmed = keyVal.trimmed();
        bool matched = false;
        for (const auto &p : BUTTON_PRESETS) {
            if (QString::fromLatin1(p.action) == "key" &&
                trimmed.compare(QString::fromLatin1(p.key), Qt::CaseInsensitive) == 0) {
                targetData = QString("key:") + p.key;
                matched = true;
                break;
            }
        }
        if (!matched) {
            targetData = "custom";
            edit->setText(trimmed);
        }
    }
    int idx = combo->findData(targetData);
    combo->setCurrentIndex(qMax(0, idx));
    edit->setVisible(combo->currentData().toString() == "custom");
}

std::pair<QString, QString> readButtonSelection(const QComboBox *combo, const QLineEdit *edit) {
    QString data = combo->currentData().toString();
    if (data.startsWith("key:")) {
        return {"key", data.mid(4)};
    }
    if (data == "custom") {
        return {"key", edit->text().trimmed()};
    }
    return {data, ""};
}

QWidget *buildSideButtonControls(QWidget *parent, bool allowDefault,
                                 const QString &act, const QString &keyVal,
                                 QComboBox *&comboOut, QLineEdit *&editOut) {
    auto *w = new QWidget(parent);
    auto *hl = new QHBoxLayout(w);
    hl->setContentsMargins(0, 0, 0, 0);

    comboOut = new QComboBox(w);
    if (allowDefault) {
        comboOut->addItem("Inherit Global Default", "default");
    }
    for (const auto &p : BUTTON_PRESETS) {
        QString data = (QString::fromLatin1(p.action) == "key")
                           ? (QString("key:") + p.key)
                           : QString::fromLatin1(p.action);
        comboOut->addItem(QString::fromLatin1(p.label), data);
    }

    editOut = new QLineEdit(w);
    editOut->setPlaceholderText("e.g. KEY_F1 or KEY_LEFTCTRL+KEY_Z");
    QObject::connect(comboOut, QOverload<int>::of(&QComboBox::currentIndexChanged), w,
                     [comboOut, editOut](int) {
                         editOut->setVisible(comboOut->currentData().toString() == "custom");
                     });

    selectButtonPreset(comboOut, editOut, act, keyVal);

    hl->addWidget(comboOut, 1);
    hl->addWidget(editOut, 1);
    return w;
}

} // namespace

class PatternListWidget : public QWidget {
public:
    explicit PatternListWidget(const QString &placeholder, QWidget *parent = nullptr)
        : QWidget(parent) {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);

        list_ = new QListWidget(this);
        list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        layout->addWidget(list_);

        auto *controls = new QHBoxLayout();
        input_ = new QLineEdit(this);
        input_->setPlaceholderText(placeholder);
        connect(input_, &QLineEdit::returnPressed, this, &PatternListWidget::addFromInput);
        controls->addWidget(input_);

        auto *addBtn = new QPushButton("Add", this);
        connect(addBtn, &QPushButton::clicked, this, &PatternListWidget::addFromInput);
        controls->addWidget(addBtn);

        auto *remBtn = new QPushButton("Remove Selected", this);
        connect(remBtn, &QPushButton::clicked, this, &PatternListWidget::removeSelected);
        controls->addWidget(remBtn);

        layout->addLayout(controls);
    }

    void setItems(const QJsonArray &arr) {
        list_->clear();
        QStringList items;
        for (const QJsonValue &v : arr) {
            QString s = v.toString().trimmed();
            if (!s.isEmpty()) items << s;
        }
        items.removeDuplicates();
        items.sort(Qt::CaseInsensitive);
        list_->addItems(items);
    }

    QJsonArray items() const {
        QJsonArray arr;
        for (int i = 0; i < list_->count(); ++i) {
            QString s = list_->item(i)->text().trimmed();
            if (!s.isEmpty()) arr.append(s);
        }
        return arr;
    }

    bool addItem(const QString &value) {
        QString cleaned = value.trimmed();
        if (cleaned.isEmpty()) return false;
        for (int i = 0; i < list_->count(); ++i) {
            if (list_->item(i)->text().compare(cleaned, Qt::CaseInsensitive) == 0) {
                return false;
            }
        }
        list_->addItem(cleaned);
        list_->sortItems(Qt::AscendingOrder);
        return true;
    }

private:
    void addFromInput() {
        if (addItem(input_->text())) input_->clear();
    }

    void removeSelected() {
        for (QListWidgetItem *item : list_->selectedItems()) {
            delete list_->takeItem(list_->row(item));
        }
    }

    QListWidget *list_ = nullptr;
    QLineEdit *input_ = nullptr;
};

class RuleEditorDialog : public QDialog {
public:
    explicit RuleEditorDialog(const QJsonObject &rule = {}, QWidget *parent = nullptr)
        : QDialog(parent) {
        setWindowTitle("App Profile");
        resize(780, 420);

        auto *layout = new QVBoxLayout(this);
        auto *topForm = new QFormLayout();

        nameEdit_ = new QLineEdit(rule.value("name").toString(), this);
        nameEdit_->setPlaceholderText("e.g. Satisfactory, Firefox, Blender");
        topForm->addRow("Profile Name:", nameEdit_);

        QStringList clsList, titleList;
        for (const QJsonValue &v : rule.value("classes").toArray()) clsList << v.toString();
        for (const QJsonValue &v : rule.value("titles").toArray()) titleList << v.toString();

        classesEdit_ = new QLineEdit(clsList.join(", "), this);
        classesEdit_->setPlaceholderText("Comma-separated classes (e.g. steam_app_526870)");
        topForm->addRow("Window Classes:", classesEdit_);

        titlesEdit_ = new QLineEdit(titleList.join(", "), this);
        titlesEdit_->setPlaceholderText("Comma-separated title substrings (optional)");
        topForm->addRow("Window Titles:", titlesEdit_);
        layout->addLayout(topForm);

        // Two equal side-by-side panels: Side Scroll Wheel & Side Buttons
        auto *panels = new QHBoxLayout();

        auto *scrollGroup = new QGroupBox("Side Scroll Wheel", this);
        auto *scrollLayout = new QVBoxLayout(scrollGroup);
        auto *scrollForm = new QFormLayout();

        actionCombo_ = new QComboBox(scrollGroup);
        actionCombo_->addItem("Modifier + Mouse Wheel", "modifier_wheel");
        actionCombo_->addItem("Fast Vertical Scroll", "fast_scroll");
        actionCombo_->addItem("Key Press (Left / Right)", "keys");
        actionCombo_->addItem("Native Side Scroll", "passthrough");
        actionCombo_->addItem("Default (Keep normal scroll)", "default");
        int aIdx = actionCombo_->findData(rule.value("action").toString("modifier_wheel"));
        actionCombo_->setCurrentIndex(qMax(0, aIdx));
        scrollForm->addRow("Action:", actionCombo_);
        scrollLayout->addLayout(scrollForm);

        stack_ = new QStackedWidget(scrollGroup);
        scrollLayout->addWidget(stack_);
        panels->addWidget(scrollGroup, 1);

        // Page 0: modifier_wheel
        auto *modPage = new QWidget(this);
        auto *modForm = new QFormLayout(modPage);
        modCombo_ = new QComboBox(modPage);
        modCombo_->addItem("Alt (Left)", "KEY_LEFTALT");
        modCombo_->addItem("Ctrl (Left)", "KEY_LEFTCTRL");
        modCombo_->addItem("Shift (Left)", "KEY_LEFTSHIFT");
        modCombo_->addItem("Super / Meta (Left)", "KEY_LEFTMETA");
        int mIdx = modCombo_->findData(rule.value("modifier").toString("KEY_LEFTALT"));
        modCombo_->setCurrentIndex(qMax(0, mIdx));
        modForm->addRow("Modifier Key:", modCombo_);

        modDelaySpin_ = new QSpinBox(modPage);
        modDelaySpin_->setRange(0, 200);
        modDelaySpin_->setSuffix(" ms");
        modDelaySpin_->setValue(rule.value("delay_ms").toInt(20));
        modForm->addRow("Press Delay:", modDelaySpin_);

        modHoldSpin_ = new QSpinBox(modPage);
        modHoldSpin_->setRange(20, 500);
        modHoldSpin_->setSuffix(" ms");
        modHoldSpin_->setValue(rule.value("hold_ms").toInt(80));
        modForm->addRow("Release Hold:", modHoldSpin_);

        modInvertCb_ = new QCheckBox("Invert wheel direction", modPage);
        modInvertCb_->setChecked(rule.value("invert").toBool(false));
        modForm->addRow("", modInvertCb_);
        stack_->addWidget(modPage);

        // Page 1: fast_scroll
        auto *fastPage = new QWidget(this);
        auto *fastForm = new QFormLayout(fastPage);
        fastMultSpin_ = new QSpinBox(fastPage);
        fastMultSpin_->setRange(1, 50);
        fastMultSpin_->setValue(rule.value("multiplier").toInt(10));
        fastForm->addRow("Scroll Multiplier:", fastMultSpin_);

        fastInvertCb_ = new QCheckBox("Invert scroll direction", fastPage);
        fastInvertCb_->setChecked(rule.value("invert").toBool(false));
        fastForm->addRow("", fastInvertCb_);
        stack_->addWidget(fastPage);

        // Page 2: keys
        auto *keysPage = new QWidget(this);
        auto *keysForm = new QFormLayout(keysPage);
        keyLeftEdit_ = new QLineEdit(rule.value("key_left").toString(), keysPage);
        keyLeftEdit_->setPlaceholderText("e.g. KEY_PAGEUP or KEY_LEFTCTRL+KEY_TAB");
        keysForm->addRow("Scroll Left Key:", keyLeftEdit_);

        keyRightEdit_ = new QLineEdit(rule.value("key_right").toString(), keysPage);
        keyRightEdit_->setPlaceholderText("e.g. KEY_PAGEDOWN or KEY_LEFTCTRL+KEY_LEFTSHIFT+KEY_TAB");
        keysForm->addRow("Scroll Right Key:", keyRightEdit_);
        stack_->addWidget(keysPage);

        // Page 3: passthrough
        auto *passPage = new QWidget(this);
        auto *passLayout = new QVBoxLayout(passPage);
        passLayout->addWidget(new QLabel("Forwards native horizontal scroll events unchanged.", passPage));
        passLayout->addStretch();
        stack_->addWidget(passPage);

        // Page 4: default
        auto *defPage = new QWidget(this);
        auto *defLayout = new QVBoxLayout(defPage);
        defLayout->addWidget(new QLabel(
            "Uses normal default/passthrough side-scroll behavior (ideal for side-button-only profiles).",
            defPage));
        defLayout->addStretch();
        stack_->addWidget(defPage);

        connect(actionCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
                stack_, &QStackedWidget::setCurrentIndex);
        stack_->setCurrentIndex(actionCombo_->currentIndex());

        // Side Buttons (right panel)
        auto *btnGroup = new QGroupBox("Side Buttons", this);
        auto *btnForm = new QFormLayout(btnGroup);
        btnForm->addRow("Back (BTN_SIDE):",
                        buildSideButtonControls(btnGroup, true,
                                                rule.value("btn_side_action").toString("default"),
                                                rule.value("btn_side_key").toString(),
                                                btnSideCombo_, btnSideEdit_));
        btnForm->addRow("Forward (BTN_EXTRA):",
                        buildSideButtonControls(btnGroup, true,
                                                rule.value("btn_extra_action").toString("default"),
                                                rule.value("btn_extra_key").toString(),
                                                btnExtraCombo_, btnExtraEdit_));
        panels->addWidget(btnGroup, 1);
        layout->addLayout(panels);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        connect(buttons, &QDialogButtonBox::accepted, this, &RuleEditorDialog::onAccept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        layout->addWidget(buttons);
    }

    QJsonObject getRule() const {
        QString action = actionCombo_->currentData().toString();
        bool invert = (action == "modifier_wheel") ? modInvertCb_->isChecked() : fastInvertCb_->isChecked();
        auto [sideAct, sideKey] = readButtonSelection(btnSideCombo_, btnSideEdit_);
        auto [extraAct, extraKey] = readButtonSelection(btnExtraCombo_, btnExtraEdit_);
        return QJsonObject{
            {"name", nameEdit_->text().trimmed()},
            {"classes", QJsonArray::fromStringList(splitCommaList(classesEdit_->text()))},
            {"titles", QJsonArray::fromStringList(splitCommaList(titlesEdit_->text()))},
            {"action", action},
            {"modifier", modCombo_->currentData().toString()},
            {"invert", invert},
            {"multiplier", fastMultSpin_->value()},
            {"delay_ms", modDelaySpin_->value()},
            {"hold_ms", modHoldSpin_->value()},
            {"key_left", keyLeftEdit_->text().trimmed()},
            {"key_right", keyRightEdit_->text().trimmed()},
            {"btn_side_action", sideAct},
            {"btn_side_key", sideKey},
            {"btn_extra_action", extraAct},
            {"btn_extra_key", extraKey},
        };
    }

private:
    void onAccept() {
        if (nameEdit_->text().trimmed().isEmpty()) {
            QMessageBox::warning(this, "Validation", "Profile Name cannot be empty.");
            return;
        }
        if (classesEdit_->text().trimmed().isEmpty() && titlesEdit_->text().trimmed().isEmpty()) {
            QMessageBox::warning(this, "Validation", "Enter at least one Window Class or Window Title.");
            return;
        }
        accept();
    }

    QLineEdit *nameEdit_ = nullptr;
    QLineEdit *classesEdit_ = nullptr;
    QLineEdit *titlesEdit_ = nullptr;
    QComboBox *actionCombo_ = nullptr;
    QStackedWidget *stack_ = nullptr;
    QComboBox *modCombo_ = nullptr;
    QSpinBox *modDelaySpin_ = nullptr;
    QSpinBox *modHoldSpin_ = nullptr;
    QCheckBox *modInvertCb_ = nullptr;
    QSpinBox *fastMultSpin_ = nullptr;
    QCheckBox *fastInvertCb_ = nullptr;
    QLineEdit *keyLeftEdit_ = nullptr;
    QLineEdit *keyRightEdit_ = nullptr;
    QComboBox *btnSideCombo_ = nullptr;
    QLineEdit *btnSideEdit_ = nullptr;
    QComboBox *btnExtraCombo_ = nullptr;
    QLineEdit *btnExtraEdit_ = nullptr;
};

class SideScrollWindow : public QMainWindow {
public:
    SideScrollWindow() {
        setWindowTitle("Side Scroll Mapper");
        resize(880, 780);

        auto *central = new QWidget(this);
        setCentralWidget(central);
        auto *root = new QVBoxLayout(central);
        root->setSpacing(10);

        root->addWidget(buildStatusGroup());
        root->addWidget(buildDefaultGroup());
        root->addWidget(buildTabs(), 1);
        root->addLayout(buildActionBar());

        loadConfig();
        refreshStatus();

        auto *timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, &SideScrollWindow::refreshStatus);
        timer->start(1000);
    }

private:
    QGroupBox *buildStatusGroup() {
        auto *group = new QGroupBox("Live Status & Service", this);
        auto *layout = new QVBoxLayout(group);
        layout->setSpacing(8);

        auto *topRow = new QHBoxLayout();
        serviceLabel_ = new QLabel("unknown", group);
        modeLabel_ = new QLabel("unknown", group);
        deviceLabel_ = new QLabel("unknown", group);
        topRow->addWidget(new QLabel("<b>Service:</b>", group));
        topRow->addWidget(serviceLabel_);
        topRow->addSpacing(18);
        topRow->addWidget(new QLabel("<b>Active Mode:</b>", group));
        topRow->addWidget(modeLabel_);
        topRow->addSpacing(18);
        topRow->addWidget(new QLabel("<b>Mouse:</b>", group));
        topRow->addWidget(deviceLabel_);
        topRow->addStretch();
        layout->addLayout(topRow);

        auto *form = new QFormLayout();
        form->setSpacing(6);
        windowLabel_ = new QLabel("-", group);
        windowLabel_->setWordWrap(true);
        kdeLabel_ = new QLabel(readKdeButtonRebinds(), group);
        kdeLabel_->setWordWrap(true);
        form->addRow("Active Window:", windowLabel_);
        form->addRow("KDE Settings:", kdeLabel_);
        layout->addLayout(form);

        auto *btnRow = new QHBoxLayout();
        for (const auto &[label, act] :
             {std::pair{"Start", "start"}, std::pair{"Stop", "stop"}, std::pair{"Restart", "restart"}}) {
            auto *btn = new QPushButton(label, group);
            connect(btn, &QPushButton::clicked, this, [this, act]() { runSystemctl(act); });
            btnRow->addWidget(btn);
        }
        btnRow->addStretch();

        addLastProfileBtn_ = new QPushButton("Add Last App Profile...", group);
        addLastProfileBtn_->setEnabled(false);
        connect(addLastProfileBtn_, &QPushButton::clicked, this, &SideScrollWindow::addLastAppProfile);
        btnRow->addWidget(addLastProfileBtn_);

        addLastPassBtn_ = new QPushButton("Add Last App to Passthrough", group);
        addLastPassBtn_->setEnabled(false);
        connect(addLastPassBtn_, &QPushButton::clicked, this, &SideScrollWindow::addLastAppPassthrough);
        btnRow->addWidget(addLastPassBtn_);

        layout->addLayout(btnRow);
        return group;
    }

    QGroupBox *buildDefaultGroup() {
        auto *group = new QGroupBox("Global Defaults (All Other Apps)", this);
        auto *form = new QFormLayout(group);

        auto *scrollRow = new QWidget(group);
        auto *scrollHl = new QHBoxLayout(scrollRow);
        scrollHl->setContentsMargins(0, 0, 0, 0);
        multiplierSpin_ = new QSpinBox(scrollRow);
        multiplierSpin_->setRange(1, 50);
        multiplierSpin_->setSuffix("x vertical");
        invertFastCb_ = new QCheckBox("Invert direction", scrollRow);
        scrollHl->addWidget(multiplierSpin_);
        scrollHl->addWidget(invertFastCb_);
        scrollHl->addStretch();
        form->addRow("Side Scroll:", scrollRow);

        form->addRow("Back (BTN_SIDE):",
                     buildSideButtonControls(group, false, "passthrough", "",
                                             defBtnSideCombo_, defBtnSideEdit_));
        form->addRow("Forward (BTN_EXTRA):",
                     buildSideButtonControls(group, false, "passthrough", "",
                                             defBtnExtraCombo_, defBtnExtraEdit_));
        return group;
    }

    QTabWidget *buildTabs() {
        auto *tabs = new QTabWidget(this);

        auto *profilesTab = new QWidget(tabs);
        auto *pLayout = new QVBoxLayout(profilesTab);
        rulesTable_ = new QTableWidget(0, 5, profilesTab);
        rulesTable_->setHorizontalHeaderLabels(
            {"Profile", "Match", "Side Scroll", "Back (BTN_SIDE)", "Forward (BTN_EXTRA)"});
        rulesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
        rulesTable_->setSelectionMode(QAbstractItemView::SingleSelection);
        rulesTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        rulesTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        connect(rulesTable_, &QTableWidget::doubleClicked, this, &SideScrollWindow::editSelectedRule);
        pLayout->addWidget(rulesTable_);

        auto *pBtns = new QHBoxLayout();
        auto addBtn = [&](const QString &text, auto fn) {
            auto *b = new QPushButton(text, profilesTab);
            connect(b, &QPushButton::clicked, this, fn);
            pBtns->addWidget(b);
        };
        addBtn("Add Profile", [this]() { addRule(); });
        addBtn("Edit Profile", [this]() { editSelectedRule(); });
        addBtn("Remove Profile", [this]() { removeSelectedRule(); });
        addBtn("Move Up", [this]() { moveSelectedRule(-1); });
        addBtn("Move Down", [this]() { moveSelectedRule(1); });
        pLayout->addLayout(pBtns);
        tabs->addTab(profilesTab, "App Profiles");

        auto *passTab = new QWidget(tabs);
        auto *passLayout = new QVBoxLayout(passTab);
        passLayout->addWidget(new QLabel("Window Classes (native horizontal scroll):", passTab));
        passClasses_ = new PatternListWidget("Window class (e.g. kdenlive, code)", passTab);
        passLayout->addWidget(passClasses_);
        passLayout->addWidget(new QLabel("Window Titles / Web Apps (native horizontal scroll):", passTab));
        passTitles_ = new PatternListWidget("Title substring (e.g. google sheets)", passTab);
        passLayout->addWidget(passTitles_);
        tabs->addTab(passTab, "Passthrough Apps");

        return tabs;
    }

    QHBoxLayout *buildActionBar() {
        auto *row = new QHBoxLayout();
        row->addStretch();
        auto *revertBtn = new QPushButton("Revert", this);
        connect(revertBtn, &QPushButton::clicked, this, &SideScrollWindow::loadConfig);
        row->addWidget(revertBtn);

        auto *saveBtn = new QPushButton("Save & Apply", this);
        saveBtn->setDefault(true);
        connect(saveBtn, &QPushButton::clicked, this, &SideScrollWindow::saveAndApply);
        row->addWidget(saveBtn);
        return row;
    }

    void refreshRulesTable() {
        rulesTable_->setRowCount(appRules_.size());
        for (int row = 0; row < appRules_.size(); ++row) {
            QJsonObject rule = appRules_[row].toObject();
            QStringList matches;
            for (const QJsonValue &v : rule.value("classes").toArray()) matches << v.toString();
            for (const QJsonValue &v : rule.value("titles").toArray()) matches << v.toString();

            rulesTable_->setItem(row, 0, new QTableWidgetItem(rule.value("name").toString()));
            rulesTable_->setItem(row, 1, new QTableWidgetItem(matches.join(", ")));
            rulesTable_->setItem(row, 2, new QTableWidgetItem(formatScrollSummary(rule)));
            rulesTable_->setItem(row, 3, new QTableWidgetItem(formatButtonSummary(rule, "btn_side")));
            rulesTable_->setItem(row, 4, new QTableWidgetItem(formatButtonSummary(rule, "btn_extra")));
        }
    }

    void addRule(const QJsonObject &preset = {}) {
        RuleEditorDialog dlg(preset, this);
        if (dlg.exec() == QDialog::Accepted) {
            appRules_.append(dlg.getRule());
            refreshRulesTable();
            statusBar()->showMessage("Profile added - click Save & Apply to activate", 4000);
        }
    }

    void editSelectedRule() {
        int row = rulesTable_->currentRow();
        if (row < 0 || row >= appRules_.size()) return;
        RuleEditorDialog dlg(appRules_[row].toObject(), this);
        if (dlg.exec() == QDialog::Accepted) {
            appRules_[row] = dlg.getRule();
            refreshRulesTable();
            rulesTable_->selectRow(row);
            statusBar()->showMessage("Profile updated - click Save & Apply to activate", 4000);
        }
    }

    void removeSelectedRule() {
        int row = rulesTable_->currentRow();
        if (row < 0 || row >= appRules_.size()) return;
        appRules_.removeAt(row);
        refreshRulesTable();
    }

    void moveSelectedRule(int delta) {
        int row = rulesTable_->currentRow();
        int target = row + delta;
        if (row < 0 || target < 0 || target >= appRules_.size()) return;
        QJsonValue tmp = appRules_[row];
        appRules_[row] = appRules_[target];
        appRules_[target] = tmp;
        refreshRulesTable();
        rulesTable_->selectRow(target);
    }

    void runSystemctl(const QString &action) {
        QProcess proc;
        proc.start("systemctl", {"--user", action, SERVICE_NAME});
        proc.waitForFinished(5000);
        if (proc.exitCode() != 0) {
            QMessageBox::warning(this, "Service Error",
                                 "systemctl --user " + action + " failed:\n" +
                                     QString::fromUtf8(proc.readAllStandardError()).trimmed());
        } else {
            statusBar()->showMessage("Service " + action + " completed", 3000);
        }
        refreshStatus();
    }

    void addLastAppProfile() {
        if (lastExternalClass_.isEmpty()) return;
        QJsonObject preset{
            {"name", lastExternalClass_},
            {"classes", QJsonArray{lastExternalClass_}},
            {"titles", QJsonArray{}},
            {"action", "default"},
            {"modifier", "KEY_LEFTALT"},
            {"invert", false},
            {"multiplier", 10},
            {"delay_ms", 20},
            {"hold_ms", 80},
            {"key_left", ""},
            {"key_right", ""},
            {"btn_side_action", "passthrough"},
            {"btn_side_key", ""},
            {"btn_extra_action", "passthrough"},
            {"btn_extra_key", ""},
        };
        addRule(preset);
    }

    void addLastAppPassthrough() {
        if (lastExternalClass_.isEmpty()) return;
        if (passClasses_->addItem(lastExternalClass_)) {
            statusBar()->showMessage(
                "Added '" + lastExternalClass_ + "' - click Save & Apply to activate", 4000);
        } else {
            statusBar()->showMessage(
                "'" + lastExternalClass_ + "' is already in Passthrough Apps", 3000);
        }
    }

    void refreshStatus() {
        QProcess proc;
        proc.start("systemctl", {"--user", "is-active", SERVICE_NAME});
        proc.waitForFinished(2000);
        QString svc = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        if (svc.isEmpty()) svc = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        serviceLabel_->setText(svc.isEmpty() ? "unknown" : svc);

        QDBusInterface iface(BUS_NAME, OBJECT_PATH, INTERFACE_NAME, QDBusConnection::sessionBus());
        QDBusReply<QString> reply = iface.call("GetStatusJson");
        if (!reply.isValid()) {
            modeLabel_->setText("unavailable");
            deviceLabel_->setText("-");
            windowLabel_->setText("-");
            return;
        }
        QJsonObject obj = QJsonDocument::fromJson(reply.value().toUtf8()).object();
        modeLabel_->setText(obj.value("mode").toString("unknown"));
        deviceLabel_->setText(obj.value("device").toString("disconnected"));
        QString cls = obj.value("class").toString();
        QString cap = obj.value("caption").toString();
        windowLabel_->setText((cls.isEmpty() ? "-" : cls) + "  |  " + (cap.isEmpty() ? "-" : cap));

        QString low = cls.toLower();
        if (!cls.isEmpty() && !low.contains("side-scroll-gui") && !low.contains("side-scroll-mapper")) {
            lastExternalClass_ = cls;
            addLastProfileBtn_->setText("Add '" + cls + "' Profile...");
            addLastProfileBtn_->setEnabled(true);
            addLastPassBtn_->setText("Add '" + cls + "' to Passthrough");
            addLastPassBtn_->setEnabled(true);
        }
    }

    void loadConfig() {
        QFile f(configPath());
        if (!f.open(QIODevice::ReadOnly)) {
            QMessageBox::critical(this, "Load Error", "Failed to read " + configPath());
            return;
        }
        configData_ = QJsonDocument::fromJson(f.readAll()).object();
        multiplierSpin_->setValue(configData_.value("fast_scroll_multiplier").toInt(10));
        invertFastCb_->setChecked(configData_.value("invert_fast_scroll").toBool(false));

        selectButtonPreset(defBtnSideCombo_, defBtnSideEdit_,
                           configData_.value("default_btn_side_action").toString("passthrough"),
                           configData_.value("default_btn_side_key").toString());
        selectButtonPreset(defBtnExtraCombo_, defBtnExtraEdit_,
                           configData_.value("default_btn_extra_action").toString("passthrough"),
                           configData_.value("default_btn_extra_key").toString());

        appRules_ = configData_.value("app_rules").toArray();
        refreshRulesTable();
        passClasses_->setItems(configData_.value("passthrough_classes").toArray());
        passTitles_->setItems(configData_.value("passthrough_titles").toArray());
        statusBar()->showMessage("Loaded configuration", 2500);
    }

    void saveAndApply() {
        auto [defSideAct, defSideKey] = readButtonSelection(defBtnSideCombo_, defBtnSideEdit_);
        auto [defExtraAct, defExtraKey] = readButtonSelection(defBtnExtraCombo_, defBtnExtraEdit_);
        QJsonObject updated{
            {"device_vendor", configData_.value("device_vendor").toString("")},
            {"device_product", configData_.value("device_product").toString("")},
            {"fast_scroll_multiplier", multiplierSpin_->value()},
            {"invert_fast_scroll", invertFastCb_->isChecked()},
            {"default_btn_side_action", defSideAct},
            {"default_btn_side_key", defSideKey},
            {"default_btn_extra_action", defExtraAct},
            {"default_btn_extra_key", defExtraKey},
            {"app_rules", appRules_},
            {"passthrough_classes", passClasses_->items()},
            {"passthrough_titles", passTitles_->items()},
        };

        QFileInfo fi(configPath());
        QDir().mkpath(fi.absolutePath());
        QFile f(configPath());
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QMessageBox::critical(this, "Save Error", "Failed to write " + configPath());
            return;
        }
        f.write(QJsonDocument(updated).toJson(QJsonDocument::Indented));
        f.close();
        configData_ = updated;

        QDBusInterface iface(BUS_NAME, OBJECT_PATH, INTERFACE_NAME, QDBusConnection::sessionBus());
        QDBusReply<QString> reply = iface.call("ReloadConfig");
        if (reply.isValid()) {
            statusBar()->showMessage("Saved and applied (mode: " + reply.value() + ")", 4000);
        } else {
            statusBar()->showMessage("Saved config (daemon not running)", 4000);
        }
        refreshStatus();
    }

    QJsonObject configData_;
    QJsonArray appRules_;
    QString lastExternalClass_;

    QLabel *serviceLabel_ = nullptr;
    QLabel *modeLabel_ = nullptr;
    QLabel *deviceLabel_ = nullptr;
    QLabel *windowLabel_ = nullptr;
    QLabel *kdeLabel_ = nullptr;
    QPushButton *addLastProfileBtn_ = nullptr;
    QPushButton *addLastPassBtn_ = nullptr;

    QSpinBox *multiplierSpin_ = nullptr;
    QCheckBox *invertFastCb_ = nullptr;
    QComboBox *defBtnSideCombo_ = nullptr;
    QLineEdit *defBtnSideEdit_ = nullptr;
    QComboBox *defBtnExtraCombo_ = nullptr;
    QLineEdit *defBtnExtraEdit_ = nullptr;
    QTableWidget *rulesTable_ = nullptr;
    PatternListWidget *passClasses_ = nullptr;
    PatternListWidget *passTitles_ = nullptr;
};

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("side-scroll-gui");
    app.setDesktopFileName("side-scroll-mapper");

    SideScrollWindow win;
    win.show();
    return app.exec();
}
