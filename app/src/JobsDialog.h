#pragma once

#include <QDialog>
#include <QString>

#include <functional>
#include <string>

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Jobs.h"

class QFormLayout;
class QListWidget;
class QPlainTextEdit;
class QTableWidget;

// Draws the jobs only the window can draw: the schematic and the board as PDF.
bool paintJob(const ctrleda::core::Board& board, const ctrleda::core::Job& job, std::string& content, std::string& problem);
// Runs the outputs of a board without a window to look at (ctrlEDA --jobs): what it did goes to standard output.
// 0 when all was good.
int runJobsQuietly(const ctrleda::core::Board& board, const QString& boardFile, const QString& output, bool commands);

// The jobs of a board: what is written and checked, with which options, where the files go; run one output or all.
class JobsDialog : public QDialog {
    Q_OBJECT
public:
    // `boardFile`: the outputs lie beside it; empty for a board never saved, then the folder is asked for.
    JobsDialog(const ctrleda::core::Board& board, QString boardFile, QWidget* parent = nullptr);
    const ctrleda::core::JobSet& jobs() const { return m_set; }
    // Answers whether commands may run, in place of asking.
    std::function<bool(const QStringList& commands)> allowCommands;

private:
    void showJobs(int row);
    void showOptions();
    void showOutputs(int row);
    void addJob(const std::string& kind);
    void moveJob(int by);
    void run(bool all);
    QString nameOf(const ctrleda::core::Job& job) const;

    const ctrleda::core::Board& m_board;
    QString m_boardFile;
    ctrleda::core::JobSet m_set;
    bool m_filling = false;
    QListWidget* m_jobs = nullptr;
    QWidget* m_optionsPlace = nullptr;
    QWidget* m_options = nullptr;
    QTableWidget* m_outputs = nullptr;
    QPlainTextEdit* m_log = nullptr;
};
