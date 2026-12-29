#pragma once

#include <QDialog>
#include <QWidget>

#include "ctrleda/core/CustomRules.h"

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class LengthBox;
class QDoubleSpinBox;

// The rules with conditions of a board: a list to choose from, their text as KiCad writes it, and a window that puts
// one together.
class RulesPage : public QWidget {
    Q_OBJECT

public:
    RulesPage(const ctrleda::core::Board& board, QWidget* parent);
    QString text() const;
    // What is wrong with the text, with the line; empty when it can be read.
    QString problem() const;
    void append(const QString& rule);
    bool importFile(const QString& path);

private:
    const ctrleda::core::Board& m_board;
    QPlainTextEdit* m_text = nullptr;
    QLabel* m_state = nullptr;
    void check();
    void editRule(bool fresh);
};

// One rule: what is limited, by how much, and for what.
class RuleDialog : public QDialog {
    Q_OBJECT

public:
    RuleDialog(const ctrleda::core::Board& board, const ctrleda::core::CustomRules::Rule* rule, QWidget* parent);
    ctrleda::core::CustomRules::Rule rule() const;

private:
    QLineEdit* m_name = nullptr;
    QComboBox* m_type = nullptr;
    QLabel* m_meaning = nullptr;
    QFormLayout* m_form = nullptr;
    LengthBox* m_length[3] = {};
    QDoubleSpinBox* m_number[3] = {};
    QWidget* m_items = nullptr;
    QLineEdit *m_under = nullptr, *m_underNet = nullptr;   // of return_path
    QComboBox* m_connection = nullptr;
    QLineEdit* m_test = nullptr;
    QComboBox* m_layer = nullptr;
    QComboBox* m_severity = nullptr;
    QComboBox* m_kind[2] = {};
    QComboBox* m_which[2] = {};
    QLineEdit* m_condition = nullptr;
    std::vector<ctrleda::core::RuleConstraint> m_others;   // further constraints of the rule: kept as they are
    std::vector<std::string> m_classes, m_nets, m_areas, m_parts;
    const ctrleda::core::ConstraintType& type() const;
    void typeChanged();
    void sideChanged(int side);
    void compose();
};
