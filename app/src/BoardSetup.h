#pragma once

#include <QDialog>

#include "ctrleda/core/Board.h"

class QComboBox;
class QDoubleSpinBox;
class QTableWidget;
class RulesPage;

// The rules of the board in one place: clearances and sizes, what the
// manufacturer can make, classes of nets with rules of their own, and how
// much each kind of finding of the rule check weighs.
class BoardSetup : public QDialog {
    Q_OBJECT

public:
    explicit BoardSetup(const ctrleda::core::Board& board, QWidget* parent = nullptr);

    // The rules as the window says them now. `problem` gets what is wrong with them, if anything.
    ctrleda::core::Rules rules(QString* problem = nullptr) const;

    // For the tests.
    QDoubleSpinBox* length(const QString& name) const;
    QTableWidget* classesTable() const { return m_classes; }
    void addClass();
    RulesPage* customRules() const { return m_custom; }
    QComboBox* weightOf(const QString& type) const;

    // What the board is built of as the window says it now: empty for the usual build for its
    // number of layers and thickness. `problem` gets what is wrong with it, if anything.
    std::vector<ctrleda::core::Board::StackLayer> stackup(QString* problem = nullptr) const;
    double signalFrequency() const;   // Hz; 0 = the dielectrics as their datasheet says them
    QTableWidget* stackTable() const { return m_stack; }
    void usualStack();

private:
    QTableWidget* m_classes = nullptr;
    QTableWidget* m_checks = nullptr;
    std::map<std::pair<std::string, std::string>, ctrleda::core::Severity> m_pinPairs;   // Rules::pinPairs
    QTableWidget* m_partClasses = nullptr;
    std::vector<ctrleda::core::NetChain> chains() const;
    void keepProfile();
    void showProfile(int index);
    QTableWidget* m_chains = nullptr;
    std::vector<ctrleda::core::TuningProfile> m_profiles;
    int m_shownProfile = -1;
    QStringList m_layerNames;
    class QComboBox* m_profile = nullptr;
    QTableWidget* m_profileTable = nullptr;
    class QCheckBox* m_profilePair = nullptr;
    class QDoubleSpinBox* m_profileNumbers[3] = {};
    class QLineEdit* m_profileVias = nullptr;
    class QCheckBox* m_sheetClasses = nullptr;
    RulesPage* m_custom = nullptr;
    QTableWidget* m_stack = nullptr;
    QDoubleSpinBox* m_signals = nullptr;
    ctrleda::core::Rules m_before;
    std::vector<ctrleda::core::Board::StackLayer> m_stackBefore;
    int m_copperLayers = 2;
    ctrleda::core::Coord m_thickness = 0;
    void showStack(const std::vector<ctrleda::core::Board::StackLayer>& stack);
};
