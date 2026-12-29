#include "RulesPage.h"

#include "Findings.h"
#include "LengthBox.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextBlock>
#include <QVBoxLayout>

#include <set>

using namespace ctrleda::core;

RulesPage::RulesPage(const Board& board, QWidget* parent) : QWidget(parent), m_board(board) {
    auto* layout = new QVBoxLayout(this);
    auto* note = new QLabel(tr("Rules that hold only for some nets, parts, layers or areas. They stand in place of the limits on the other pages; "
                               "the last rule that fits has the say. The text is that of KiCad's custom rules, so a .kicad_dru file can be taken as it is."), this);
    note->setWordWrap(true);
    layout->addWidget(note);
    m_text = new QPlainTextEdit(QString::fromStdString(board.rules.customRules), this);
    m_text->setObjectName(QStringLiteral("custom_rules"));
    m_text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_text->setPlaceholderText(QStringLiteral("(rule \"mains\"\n  (condition \"A.NetClass == 'HV' && B.NetClass != 'HV'\")\n  (constraint creepage (min 6mm)))"));
    layout->addWidget(m_text, 1);
    m_state = new QLabel(this);
    m_state->setObjectName(QStringLiteral("rules_state"));
    m_state->setWordWrap(true);
    layout->addWidget(m_state);
    auto* row = new QHBoxLayout;
    const auto button = [&](const QString& title, const char* name, const auto& act) {
        auto* made = new QPushButton(title, this);
        made->setObjectName(QString::fromLatin1(name));
        connect(made, &QPushButton::clicked, this, act);
        row->addWidget(made);
    };
    button(tr("Add a Rule..."), "add_rule", [this] { editRule(true); });
    button(tr("Edit the Rule at the Cursor..."), "edit_rule", [this] { editRule(false); });
    button(tr("Import from KiCad..."), "import_rules", [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import from KiCad"), {}, tr("KiCad custom rules (*.kicad_dru);;All files (*)"));
        if (!path.isEmpty()) importFile(path);
    });
    row->addStretch(1);
    layout->addLayout(row);
    connect(m_text, &QPlainTextEdit::textChanged, this, &RulesPage::check);
    check();
}

QString RulesPage::text() const { return m_text->toPlainText(); }

QString RulesPage::problem() const {
    try {
        (void)CustomRules(text().toStdString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

void RulesPage::check() {
    const QString wrong = problem();
    m_state->setText(wrong.isEmpty() ? tr("Rules: %1").arg(CustomRules(text().toStdString()).rules().size()) : tr("The rules cannot be read: %1").arg(wrong));
    m_state->setStyleSheet(wrong.isEmpty() ? QString() : QStringLiteral("color: #c0392b"));
}

void RulesPage::append(const QString& rule) {
    const QString before = text().trimmed();
    m_text->setPlainText(before.isEmpty() ? QStringLiteral("(version 1)\n\n") + rule : before + QStringLiteral("\n\n") + rule);
    m_text->moveCursor(QTextCursor::End);
}

bool RulesPage::importFile(const QString& path) {
    QFile file(path);
    QString read;
    if (file.open(QIODevice::ReadOnly) && file.size() < 10'000'000) read = QString::fromUtf8(file.readAll());
    try {
        if (CustomRules(read.toStdString()).empty()) throw std::runtime_error(tr("the file has no rules").toStdString());
    } catch (const std::exception& error) {
        QMessageBox::warning(this, tr("Import from KiCad"), QString::fromUtf8(error.what()));
        return false;
    }
    const QString before = text().trimmed();
    m_text->setPlainText(before.isEmpty() ? read : before + QStringLiteral("\n\n") + read);
    return true;
}

void RulesPage::editRule(bool fresh) {
    if (!problem().isEmpty()) {
        QMessageBox::warning(this, tr("Rules with Conditions"), problem());
        return;
    }
    // The rule the cursor is in: from its bracket to the one that closes it.
    const std::string all = text().toStdString();
    std::size_t from = std::string::npos, to = 0;
    if (!fresh) {
        const std::size_t cursor = m_text->toPlainText().left(m_text->textCursor().position()).toStdString().size();
        int depth = 0;
        bool quoted = false, remark = false;
        std::size_t start = 0;
        for (std::size_t i = 0; i < all.size(); ++i) {
            const char c = all[i];
            if (remark) { remark = c != '\n'; continue; }
            if (quoted) { if (c == '\\') ++i; else quoted = c != '"'; continue; }
            if (c == '#') remark = true;
            else if (c == '"') quoted = true;
            else if (c == '(' && depth++ == 0) start = i;
            else if (c == ')' && --depth == 0 && all.compare(start, 5, "(rule") == 0) {
                from = start, to = i + 1;
                if (to >= cursor) break;
            }
        }
        if (from == std::string::npos) return;
    }
    const CustomRules parsed(fresh ? std::string() : all.substr(from, to - from));
    RuleDialog dialog(m_board, parsed.rules().empty() ? nullptr : &parsed.rules().front(), this);
    if (dialog.exec() != QDialog::Accepted) return;
    const std::string made = customRuleText(dialog.rule());
    if (fresh) append(QString::fromStdString(made));
    else m_text->setPlainText(QString::fromStdString(all.substr(0, from) + made.substr(0, made.size() - 1) + all.substr(to)));
}

// ---- one rule --------------------------------------------------------------------------------------------------------

namespace {
const char* const kDisallowed[] = {"track", "via", "through_via", "blind_via", "buried_via", "micro_via", "pad", "zone", "footprint", "hole", "text", "graphic"};
const char* const kConnections[] = {"solid", "thermal_reliefs", "none"};
}  // namespace

RuleDialog::RuleDialog(const Board& board, const CustomRules::Rule* rule, QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("ruleDialog"));
    setWindowTitle(tr("Rule"));
    resize(620, 0);
    for (const NetClass& netClass : board.rules.classes) m_classes.push_back(netClass.name);
    for (std::size_t n = 1; n < board.nets.size(); ++n) m_nets.push_back(board.nets[n].name);
    std::set<std::string> areas;
    for (const RuleArea& area : board.ruleAreas) areas.insert(area.name);
    for (const Zone& zone : board.zones) areas.insert(zone.name);
    areas.erase(std::string());
    m_areas.assign(areas.begin(), areas.end());
    for (const Footprint& footprint : board.footprints) m_parts.push_back(footprint.reference);

    m_form = new QFormLayout(this);
    m_name = new QLineEdit(rule ? QString::fromStdString(rule->name) : tr("Rule"), this);
    m_name->setObjectName(QStringLiteral("name"));
    m_form->addRow(tr("Name"), m_name);
    m_type = new QComboBox(this);
    m_type->setObjectName(QStringLiteral("type"));
    for (const ConstraintType& known : constraintTypes()) m_type->addItem(findings::inLanguage(known.meaning), QString::fromLatin1(known.type));
    m_form->addRow(tr("What it limits"), m_type);
    const QString titles[] = {tr("At least"), tr("Best"), tr("At most")};
    const char* const names[] = {"min", "opt", "max"};
    for (int i = 0; i < 3; ++i) {
        m_length[i] = new LengthBox(this);
        m_length[i]->setObjectName(QStringLiteral("length_") + QLatin1String(names[i]));
        m_length[i]->setRange(-20, 2000);
        m_form->addRow(titles[i], m_length[i]);
        m_number[i] = new QDoubleSpinBox(this);
        m_number[i]->setObjectName(QStringLiteral("number_") + QLatin1String(names[i]));
        m_number[i]->setRange(-1, 100000);
        m_number[i]->setDecimals(2);
        m_form->addRow(titles[i], m_number[i]);
    }
    m_items = new QWidget(this);
    auto* grid = new QGridLayout(m_items);
    grid->setContentsMargins(0, 0, 0, 0);
    const QString words[] = {tr("Tracks"), tr("Vias"), tr("Through vias"), tr("Blind vias"), tr("Buried vias"), tr("Micro vias"), tr("Pads"), tr("Copper pours"), tr("Footprints"), tr("Holes"), tr("Texts"), tr("Drawings")};
    for (int i = 0; i < 12; ++i) {
        auto* box = new QCheckBox(words[i], m_items);
        box->setObjectName(QStringLiteral("no_") + QLatin1String(kDisallowed[i]));
        grid->addWidget(box, i / 4, i % 4);
    }
    m_form->addRow(tr("Not allowed"), m_items);
    m_under = new QLineEdit(this);
    m_under->setObjectName(QStringLiteral("under"));
    m_under->setPlaceholderText(QStringLiteral("B.Cu"));
    m_form->addRow(tr("Copper on the layer"), m_under);
    m_underNet = new QLineEdit(this);
    m_underNet->setObjectName(QStringLiteral("underNet"));
    m_underNet->setPlaceholderText(QStringLiteral("GND"));
    m_form->addRow(tr("Of the net"), m_underNet);
    m_connection = new QComboBox(this);
    m_connection->addItems({tr("Solid"), tr("Thermal relief"), tr("Not joined")});
    m_form->addRow(tr("Joined"), m_connection);
    m_test = new QLineEdit(this);
    m_test->setObjectName(QStringLiteral("test"));
    m_test->setPlaceholderText(QStringLiteral("A.Orientation == 0 deg"));
    m_form->addRow(tr("Must be true"), m_test);
    m_layer = new QComboBox(this);
    m_layer->setObjectName(QStringLiteral("layer"));
    m_layer->addItem(tr("Every layer"), QString());
    m_layer->addItem(tr("Outer layers"), QStringLiteral("outer"));
    m_layer->addItem(tr("Inner layers"), QStringLiteral("inner"));
    for (int layer = 0; layer < board.copperLayers; ++layer) m_layer->addItem(QString::fromStdString(board.layerName(layer)), QString::fromStdString(board.layerName(layer)));
    m_form->addRow(tr("Layer"), m_layer);
    for (int side = 0; side < 2; ++side) {
        auto* row = new QWidget(this);
        auto* line = new QHBoxLayout(row);
        line->setContentsMargins(0, 0, 0, 0);
        m_kind[side] = new QComboBox(row);
        m_kind[side]->setObjectName(side == 0 ? QStringLiteral("kind_a") : QStringLiteral("kind_b"));
        m_kind[side]->addItems({tr("Anything"), tr("Net class"), tr("Net"), tr("Not of the net class"), tr("Inside the area"), tr("Part"), tr("In the courtyard of")});
        m_which[side] = new QComboBox(row);
        m_which[side]->setObjectName(side == 0 ? QStringLiteral("which_a") : QStringLiteral("which_b"));
        m_which[side]->setEditable(true);
        line->addWidget(m_kind[side]);
        line->addWidget(m_which[side], 1);
        m_form->addRow(side == 0 ? tr("For") : tr("And the other side"), row);
        connect(m_kind[side], &QComboBox::activated, this, [this, side] { sideChanged(side); compose(); });
        connect(m_which[side], &QComboBox::currentTextChanged, this, [this] { compose(); });
        sideChanged(side);
    }
    m_condition = new QLineEdit(this);
    m_condition->setObjectName(QStringLiteral("condition"));
    m_condition->setToolTip(tr("The condition as it is kept. It is put together from the two rows over it, and can say more: "
                               "A.Type, A.NetName, A.NetClass, A.Width, A.Reference, A.insideArea('name'), A.inDiffPair('*'), && || ! == != < >."));
    m_form->addRow(tr("Condition"), m_condition);
    m_severity = new QComboBox(this);
    m_severity->addItems({tr("As usual"), tr("Error"), tr("Warning"), tr("Ignore")});
    m_form->addRow(tr("Counts as"), m_severity);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        try {
            const CustomRules::Rule made = this->rule();
            const RuleConstraint& c = made.constraints.front();
            const ConstraintType::Value kind = type().value;
            if ((kind == ConstraintType::Value::Length || kind == ConstraintType::Value::LengthOrTime || kind == ConstraintType::Value::Count || kind == ConstraintType::Value::Angle) && !c.min && !c.opt && !c.max) {
                throw std::runtime_error(tr("Give the rule a value.").toStdString());
            }
            (void)CustomRules(customRuleText(made));
            accept();
        } catch (const std::exception& error) {
            QMessageBox::warning(this, tr("Rule"), QString::fromUtf8(error.what()));
        }
    });
    connect(m_type, &QComboBox::currentIndexChanged, this, [this] { typeChanged(); });

    if (rule && !rule->constraints.empty()) {
        const RuleConstraint& c = rule->constraints.front();
        m_others.assign(rule->constraints.begin() + 1, rule->constraints.end());
        m_type->setCurrentIndex(std::max(0, m_type->findData(QString::fromStdString(c.type))));
        const bool plain = type().value == ConstraintType::Value::Count || type().value == ConstraintType::Value::Angle || c.time;
        const std::optional<double> values[] = {c.min, c.opt, c.max};
        for (int i = 0; i < 3; ++i) {
            if (!values[i]) continue;
            if (plain) m_number[i]->setValue(*values[i]);
            else m_length[i]->setValue(*values[i] / 1e6);
        }
        for (const std::string& item : c.items) {
            if (c.type == "return_path") (item.rfind("layer=", 0) == 0 ? m_under : m_underNet)->setText(QString::fromStdString(item.substr(item.find('=') + 1)));
            if (auto* box = m_items->findChild<QCheckBox*>(QStringLiteral("no_") + QString::fromStdString(item))) box->setChecked(true);
            for (int i = 0; i < 3; ++i) if (item == kConnections[i]) m_connection->setCurrentIndex(i);
        }
        m_test->setText(QString::fromStdString(c.test));
        const int layer = m_layer->findData(QString::fromStdString(rule->layer));
        if (layer < 0) m_layer->addItem(QString::fromStdString(rule->layer), QString::fromStdString(rule->layer));
        m_layer->setCurrentIndex(layer < 0 ? m_layer->count() - 1 : layer);
        if (rule->severity) m_severity->setCurrentIndex(1 + static_cast<int>(*rule->severity));
        m_condition->setText(QString::fromStdString(rule->condition));
    }
    typeChanged();
}

const ConstraintType& RuleDialog::type() const { return constraintTypes()[static_cast<std::size_t>(std::max(0, m_type->currentIndex()))]; }

void RuleDialog::typeChanged() {
    using Value = ConstraintType::Value;
    const ConstraintType& now = type();
    const bool wanted[] = {now.min, now.opt, now.max};
    const bool length = now.value == Value::Length || now.value == Value::LengthOrTime;
    for (int i = 0; i < 3; ++i) {
        m_form->setRowVisible(m_length[i], wanted[i] && length);
        m_form->setRowVisible(m_number[i], wanted[i] && !length);
    }
    m_form->setRowVisible(m_items, now.value == Value::Items && std::string(now.type) == "disallow");
    for (QLineEdit* line : {m_under, m_underNet}) m_form->setRowVisible(line, std::string(now.type) == "return_path");
    m_form->setRowVisible(m_connection, now.value == Value::Connection);
    m_form->setRowVisible(m_test, now.value == Value::Test);
    m_form->setRowVisible(m_kind[1]->parentWidget(), now.pair);
    adjustSize();
}

void RuleDialog::sideChanged(int side) {
    const int kind = m_kind[side]->currentIndex();
    const QSignalBlocker quiet(m_which[side]);
    m_which[side]->clear();
    m_which[side]->setEnabled(kind > 0);
    for (const std::string& name : kind == 1 || kind == 3 ? m_classes : kind == 2 ? m_nets : kind == 4 ? m_areas : kind > 4 ? m_parts : std::vector<std::string>{}) m_which[side]->addItem(QString::fromStdString(name));
}

void RuleDialog::compose() {
    if (!m_condition) return;
    QStringList parts;
    for (int side = 0; side < 2; ++side) {
        const QString item = side == 0 ? QStringLiteral("A") : QStringLiteral("B"), name = m_which[side]->currentText();
        if (side == 1 && !type().pair) continue;
        switch (m_kind[side]->currentIndex()) {
            case 1: parts << QStringLiteral("%1.NetClass == '%2'").arg(item, name); break;
            case 2: parts << QStringLiteral("%1.NetName == '%2'").arg(item, name); break;
            case 3: parts << QStringLiteral("%1.NetClass != '%2'").arg(item, name); break;
            case 4: parts << QStringLiteral("%1.insideArea('%2')").arg(item, name); break;
            case 5: parts << QStringLiteral("%1.memberOfFootprint('%2')").arg(item, name); break;
            case 6: parts << QStringLiteral("%1.insideCourtyard('%2')").arg(item, name); break;
            default: break;
        }
    }
    m_condition->setText(parts.join(QStringLiteral(" && ")));
}

CustomRules::Rule RuleDialog::rule() const {
    using Value = ConstraintType::Value;
    CustomRules::Rule made;
    made.name = m_name->text().trimmed().isEmpty() ? std::string("Rule") : m_name->text().trimmed().toStdString();
    made.condition = m_condition->text().trimmed().toStdString();
    made.layer = m_layer->currentData().toString().toStdString();
    if (m_severity->currentIndex() > 0) made.severity = static_cast<Severity>(m_severity->currentIndex() - 1);
    RuleConstraint c;
    const ConstraintType& now = type();
    c.type = now.type;
    const bool length = now.value == Value::Length || now.value == Value::LengthOrTime;
    std::optional<double>* const values[] = {&c.min, &c.opt, &c.max};
    const bool wanted[] = {now.min, now.opt, now.max};
    for (int i = 0; i < 3; ++i) {
        const double value = length ? m_length[i]->value() * 1e6 : m_number[i]->value();
        if (wanted[i] && value != 0) *values[i] = value;
    }
    if (c.type == "disallow") {
        for (const char* item : kDisallowed) {
            const auto* box = m_items->findChild<QCheckBox*>(QStringLiteral("no_") + QLatin1String(item));
            if (box && box->isChecked()) c.items.push_back(item);
        }
    }
    if (c.type == "return_path") {
        if (const QString layer = m_under->text().trimmed(); !layer.isEmpty()) c.items.push_back("layer=" + layer.toStdString());
        if (const QString net = m_underNet->text().trimmed(); !net.isEmpty()) c.items.push_back("net=" + net.toStdString());
    }
    if (now.value == Value::Connection) c.items.push_back(kConnections[m_connection->currentIndex()]);
    if (now.value == Value::Test) c.test = m_test->text().trimmed().toStdString();
    made.constraints.push_back(c);
    made.constraints.insert(made.constraints.end(), m_others.begin(), m_others.end());
    return made;
}
