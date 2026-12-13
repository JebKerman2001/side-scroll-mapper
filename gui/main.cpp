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
#include <QKeySequence>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSizePolicy>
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

QString readKdeButtonRebind(const QString &keyName) {
    QProcess proc;
    proc.start("kreadconfig6",
               {"--file", "kcminputrc", "--group", "ButtonRebinds", "--group", "Mouse", "--key", keyName});
    proc.waitForFinished(1500);
    QString val = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    if (val.startsWith("Key,", Qt::CaseInsensitive)) {
        val = val.mid(4);
    }
    return val;
}

void writeKdeButtonRebind(const QString &keyName, const QString &shortcut) {
    QProcess proc;
    if (shortcut.isEmpty()) {
        proc.start("kwriteconfig6",
                   {"--file", "kcminputrc", "--group", "ButtonRebinds", "--group", "Mouse",
                    "--key", keyName, "--delete"});
    } else {
        proc.start("kwriteconfig6",
                   {"--file", "kcminputrc", "--group", "ButtonRebinds", "--group", "Mouse",
                    "--key", keyName, "Key," + shortcut});
    }
    proc.waitForFinished(1500);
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

const QStringList SHORTCUT_PRESETS = {
    "Shift+Ins",
    "Ctrl+Ins",
    "Ctrl+C",
    "Ctrl+V",
    "Ctrl+Z",
    "Ctrl+Shift+Z",
    "Alt+Left",
    "Alt+Right",
    "Ctrl+Shift+Tab",
    "Ctrl+Tab",
    "Volume Mute",
    "Media Play",
};

QString formatButtonSummary(const QJsonObject &rule, const QString &prefix) {
    const QString act = rule.value(prefix + "_action").toString("default");
    if (act == "default") return "Global default";
    if (act == "disabled") return "Disabled";
    if (act == "passthrough") return "KDE / App default";
    if (act == "key") {
        QString k = rule.value(prefix + "_key").toString().trimmed();
        return k.isEmpty() ? "Global default" : k;
    }
    return "Global default";
}

} // namespace

class ShortcutRecorderWidget : public QWidget {
public:
    explicit ShortcutRecorderWidget(bool allowDisable, QWidget *parent = nullptr)
        : QWidget(parent), allowDisable_(allowDisable) {
        auto *hl = new QHBoxLayout(this);
        hl->setContentsMargins(0, 0, 0, 0);
        hl->setSpacing(6);

        edit_ = new QKeySequenceEdit(this);
        edit_->setMaximumSequenceLength(1);
        edit_->setClearButtonEnabled(true);
        hl->addWidget(edit_, 1);

        auto *presetBtn = new QPushButton("Presets", this);
        auto *menu = new QMenu(presetBtn);
        for (const QString &p : SHORTCUT_PRESETS) {
            menu->addAction(p, this, [this, p]() {
                if (disableCb_) disableCb_->setChecked(false);
                edit_->setKeySequence(QKeySequence::fromString(p, QKeySequence::PortableText));
            });
        }
        menu->addSeparator();
        menu->addAction("Clear", this, [this]() {
            if (disableCb_) disableCb_->setChecked(false);
            edit_->clear();
        });
        presetBtn->setMenu(menu);
        hl->addWidget(presetBtn);

        if (allowDisable_) {
            disableCb_ = new QCheckBox("Disable", this);
            connect(disableCb_, &QCheckBox::toggled, edit_, &QWidget::setDisabled);
            connect(disableCb_, &QCheckBox::toggled, presetBtn, &QWidget::setDisabled);
            hl->addWidget(disableCb_);
        }
    }

    void setValue(const QString &action, const QString &key) {
        if (disableCb_) {
            disableCb_->setChecked(action == "disabled");
        }
        if (action == "disabled" || key.trimmed().isEmpty()) {
            edit_->clear();
        } else {
            edit_->setKeySequence(QKeySequence::fromString(key.trimmed(), QKeySequence::PortableText));
        }
    }

    QString shortcutText() const {
        return edit_->keySequence().toString(QKeySequence::PortableText).trimmed();
    }

    std::pair<QString, QString> appRuleValue() const {
        if (disableCb_ && disableCb_->isChecked()) {
            return {"disabled", ""};
        }
        QString s = shortcutText();
        if (s.isEmpty()) {
            return {"default", ""};
        }
        return {"key", s};
    }

private:
    bool allowDisable_ = false;
    QKeySequenceEdit *edit_ = nullptr;
    QCheckBox *disableCb_ = nullptr;
};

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
        auto *btnGroup = new QGroupBox("Side Buttons (Click Box & Press Keys)", this);
        auto *btnForm = new QFormLayout(btnGroup);
        btnSideRec_ = new ShortcutRecorderWidget(true, btnGroup);
        btnSideRec_->setValue(rule.value("btn_side_action").toString("default"),
                              rule.value("btn_side_key").toString());
        btnForm->addRow("Back (BTN_SIDE):", btnSideRec_);

        btnExtraRec_ = new ShortcutRecorderWidget(true, btnGroup);
        btnExtraRec_->setValue(rule.value("btn_extra_action").toString("default"),
                               rule.value("btn_extra_key").toString());
        btnForm->addRow("Forward (BTN_EXTRA):", btnExtraRec_);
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
        auto [sideAct, sideKey] = btnSideRec_->appRuleValue();
        auto [extraAct, extraKey] = btnExtraRec_->appRuleValue();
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
    ShortcutRecorderWidget *btnSideRec_ = nullptr;
    ShortcutRecorderWidget *btnExtraRec_ = nullptr;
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
        group->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *layout = new QVBoxLayout(group);
        layout->setContentsMargins(12, 14, 12, 12);
        layout->setSpacing(10);

        auto *topRow = new QHBoxLayout();
        topRow->setSpacing(8);
        serviceLabel_ = new QLabel("unknown", group);
        modeLabel_ = new QLabel("unknown", group);
        deviceLabel_ = new QLabel("unknown", group);
        topRow->addWidget(new QLabel("<b>Service:</b>", group));
        topRow->addWidget(serviceLabel_);
        topRow->addSpacing(16);
        topRow->addWidget(new QLabel("<b>Mode:</b>", group));
        topRow->addWidget(modeLabel_);
        topRow->addSpacing(16);
        topRow->addWidget(new QLabel("<b>Mouse:</b>", group));
        topRow->addWidget(deviceLabel_);
        topRow->addStretch();
        layout->addLayout(topRow);

        auto *winRow = new QHBoxLayout();
        winRow->setSpacing(8);
        winRow->addWidget(new QLabel("<b>Active Window:</b>", group));
        windowLabel_ = new QLabel("-", group);
        windowLabel_->setWordWrap(false);
        winRow->addWidget(windowLabel_, 1);
        layout->addLayout(winRow);

        auto *btnRow = new QHBoxLayout();
        btnRow->setSpacing(8);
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
        auto *group = new QGroupBox("Global Defaults (Synced with KDE Settings — Click Box & Press Keys)", this);
        group->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *form = new QFormLayout(group);
        form->setContentsMargins(12, 14, 12, 12);
        form->setSpacing(8);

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

        defBtnSideRec_ = new ShortcutRecorderWidget(false, group);
        form->addRow("Back (BTN_SIDE):", defBtnSideRec_);

        defBtnExtraRec_ = new ShortcutRecorderWidget(false, group);
        form->addRow("Forward (BTN_EXTRA):", defBtnExtraRec_);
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
        QString fullWin = (cls.isEmpty() ? "-" : cls) + "  |  " + (cap.isEmpty() ? "-" : cap);
        windowLabel_->setToolTip(fullWin);
        if (fullWin.length() > 75) {
            windowLabel_->setText(fullWin.left(72) + "...");
        } else {
            windowLabel_->setText(fullWin);
        }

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

        defBtnSideRec_->setValue("key", readKdeButtonRebind("ExtraButton1"));
        defBtnExtraRec_->setValue("key", readKdeButtonRebind("ExtraButton2"));

        appRules_ = configData_.value("app_rules").toArray();
        refreshRulesTable();
        passClasses_->setItems(configData_.value("passthrough_classes").toArray());
        passTitles_->setItems(configData_.value("passthrough_titles").toArray());
        statusBar()->showMessage("Loaded configuration", 2500);
    }

    void saveAndApply() {
        writeKdeButtonRebind("ExtraButton1", defBtnSideRec_->shortcutText());
        writeKdeButtonRebind("ExtraButton2", defBtnExtraRec_->shortcutText());
        QDBusInterface kwin("org.kde.KWin", "/KWin", "org.kde.KWin", QDBusConnection::sessionBus());
        kwin.call("reconfigure");

        QJsonObject updated{
            {"device_vendor", configData_.value("device_vendor").toString("")},
            {"device_product", configData_.value("device_product").toString("")},
            {"fast_scroll_multiplier", multiplierSpin_->value()},
            {"invert_fast_scroll", invertFastCb_->isChecked()},
            {"default_btn_side_action", "passthrough"},
            {"default_btn_side_key", ""},
            {"default_btn_extra_action", "passthrough"},
            {"default_btn_extra_key", ""},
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
    QPushButton *addLastProfileBtn_ = nullptr;
    QPushButton *addLastPassBtn_ = nullptr;

    QSpinBox *multiplierSpin_ = nullptr;
    QCheckBox *invertFastCb_ = nullptr;
    ShortcutRecorderWidget *defBtnSideRec_ = nullptr;
    ShortcutRecorderWidget *defBtnExtraRec_ = nullptr;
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
