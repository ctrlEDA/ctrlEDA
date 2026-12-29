#include "JobsDialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include <algorithm>
#include <cstdio>

#include "Findings.h"
#include "Paper.h"

#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/Jobs.h"
#include "ctrleda/jobs/Run.h"

using namespace ctrleda;
using namespace ctrleda::core;

bool paintJob(const Board& board, const Job& job, std::string& content, std::string& problem) {
    PaperOptions options;
    const std::string colours = jobOption(job, "colours");
    options.colours = colours == "black" ? PaperOptions::Colours::Black : colours == "screen" ? PaperOptions::Colours::Screen : PaperOptions::Colours::White;
    options.sheets = job.kind == "schematic_pdf";
    options.board.clear();
    if (job.kind == "board_pdf") {
        const auto known = Paper::boardPages(board);
        for (QString page : QString::fromStdString(jobOption(job, "pages")).split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            page = page.trimmed().replace(QLatin1Char('.'), QLatin1Char('_'));
            if (std::any_of(known.begin(), known.end(), [&](const auto& one) { return one.first == page; })) options.board << page;
        }
        options.mirrorBack = jobSwitch(job, "mirror");
    }
    const QTemporaryDir folder;
    const QString file = folder.filePath(QStringLiteral("drawing.pdf"));
    QString error;
    if (!Paper(board, options).writePdf(file, &error)) {
        problem = error.toStdString();
        return false;
    }
    QFile written(file);
    if (!written.open(QIODevice::ReadOnly)) {
        problem = written.errorString().toStdString();
        return false;
    }
    content = written.readAll().toStdString();
    return true;
}

namespace {

QString kindName(const std::string& kind) {
    const JobKind* known = jobKind(kind);
    return known ? findings::inLanguage(known->meaning) : QString::fromStdString(kind);
}

QString jobName(const Job& job) { return job.name.empty() ? kindName(job.kind) : QString::fromStdString(job.name); }

// What came of an output, line by line.
QStringList told(const JobSet& set, const JobOutput& output, const jobs::OutputResult& result) {
    QStringList lines{output.name.empty() ? QString::fromStdString(output.path) : QString::fromStdString(output.name)};
    const std::vector<const Job*> ran = jobsOf(set, output);
    for (std::size_t i = 0; i < result.jobs.size(); ++i) {
        const jobs::JobResult& one = result.jobs[i];
        QString line = QStringLiteral("  ") + (one.good ? JobsDialog::tr("done") : JobsDialog::tr("failed")) + QStringLiteral("  ") + jobName(*ran[i]);
        if (!one.message.empty()) line += QStringLiteral(": ") + findings::inLanguage(one.message);
        lines << line;
    }
    lines << QStringLiteral("  ") + (result.written ? JobsDialog::tr("Written to %1").arg(QDir::toNativeSeparators(QString::fromStdString(result.where))) : findings::inLanguage(result.message));
    return lines;
}

}  // namespace

int runJobsQuietly(const Board& board, const QString& boardFile, const QString& wanted, bool commands) {
    jobs::Around around;
    around.boardFile = boardFile.toStdString(), around.commands = commands, around.paint = paintJob;
    bool any = false, good = true;
    for (const JobOutput& output : board.jobs.outputs) {
        const std::string one = wanted.toStdString();
        if (!one.empty() && output.name != one && output.path != one && output.id != one) continue;
        any = true;
        const jobs::OutputResult result = jobs::run(board, board.jobs, output, around);
        good = good && result.good;
        std::printf("%s\n", told(board.jobs, output, result).join(QLatin1Char('\n')).toUtf8().constData());
    }
    if (!any) std::fprintf(stderr, "The board has no such output for its jobs\n");
    return !any ? 2 : good ? 0 : 1;
}

JobsDialog::JobsDialog(const Board& board, QString boardFile, QWidget* parent) : QDialog(parent), m_board(board), m_boardFile(std::move(boardFile)), m_set(board.jobs) {
    setObjectName(QStringLiteral("jobs"));
    setWindowTitle(tr("Jobs"));
    resize(1000, 720);
    auto* outer = new QVBoxLayout(this);
    auto* note = new QLabel(tr("A job checks or writes one thing. An output runs some of the jobs, or all, and puts their files into a folder or a ZIP file beside the board. "
                               "They are kept with the board and run on the command line too: ctrlEDA --jobs board.ctrlboard."), this);
    note->setWordWrap(true);
    outer->addWidget(note);

    auto* top = new QHBoxLayout;
    outer->addLayout(top, 3);
    auto* left = new QVBoxLayout;
    top->addLayout(left, 2);
    m_jobs = new QListWidget(this);
    m_jobs->setObjectName(QStringLiteral("jobList"));
    left->addWidget(m_jobs, 1);
    const auto button = [this](QBoxLayout* row, const char* name, const QString& text) {
        auto* made = new QPushButton(text, this);
        made->setObjectName(QLatin1String(name));
        made->setAutoDefault(false);
        row->addWidget(made);
        return made;
    };
    auto* row = new QHBoxLayout;
    left->addLayout(row);
    auto* add = button(row, "addJob", tr("Add a Job"));
    auto* kinds = new QMenu(add);
    for (const JobKind& kind : jobKinds()) {
        const std::string id = kind.kind;
        QAction* action = kinds->addAction(findings::inLanguage(kind.meaning), this, [this, id] { addJob(id); });
        action->setData(QString::fromStdString(id));
    }
    add->setMenu(kinds);
    connect(button(row, "removeJob", tr("Remove")), &QPushButton::clicked, this, [this] {
        const int at = m_jobs->currentRow();
        if (at < 0) return;
        const std::string gone = m_set.jobs[static_cast<std::size_t>(at)].id;
        m_set.jobs.erase(m_set.jobs.begin() + at);
        for (std::size_t i = m_set.outputs.size(); i-- > 0;) {
            auto& ids = m_set.outputs[i].jobs;
            const bool some = !ids.empty();
            std::erase(ids, gone);
            // An output of this job alone would become one of all jobs.
            if (some && ids.empty()) m_set.outputs.erase(m_set.outputs.begin() + static_cast<std::ptrdiff_t>(i));
        }
        showJobs(std::min(at, static_cast<int>(m_set.jobs.size()) - 1));
        showOutputs(0);
    });
    connect(button(row, "jobUp", tr("Up")), &QPushButton::clicked, this, [this] { moveJob(-1); });
    connect(button(row, "jobDown", tr("Down")), &QPushButton::clicked, this, [this] { moveJob(1); });
    m_optionsPlace = new QWidget(this);
    (new QVBoxLayout(m_optionsPlace))->setContentsMargins(0, 0, 0, 0);
    top->addWidget(m_optionsPlace, 3);
    connect(m_jobs, &QListWidget::currentRowChanged, this, [this] { if (!m_filling) showOptions(); });

    m_outputs = new QTableWidget(0, 4, this);
    m_outputs->setObjectName(QStringLiteral("outputs"));
    m_outputs->setHorizontalHeaderLabels({tr("Output"), tr("Into"), tr("Where"), tr("Jobs")});
    m_outputs->horizontalHeaderItem(2)->setToolTip(tr("Beside the board unless it is a full path. ${PROJECTNAME}, ${REVISION}, ${DATE} and ${TITLE} are filled in."));
    m_outputs->horizontalHeaderItem(3)->setToolTip(tr("The numbers of the jobs in the order they run, such as 1, 3, 4; empty = all"));
    m_outputs->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_outputs->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_outputs->verticalHeader()->hide();
    m_outputs->setSelectionBehavior(QAbstractItemView::SelectRows);
    outer->addWidget(m_outputs, 1);
    connect(m_outputs, &QTableWidget::cellChanged, this, [this](int at, int column) {
        if (m_filling || at >= static_cast<int>(m_set.outputs.size())) return;
        JobOutput& output = m_set.outputs[static_cast<std::size_t>(at)];
        const QString text = m_outputs->item(at, column)->text().trimmed();
        if (column == 0) output.name = text.toStdString();
        if (column == 2) output.path = text.toStdString();
        if (column == 3) {
            output.jobs.clear();
            for (const QString& number : text.split(QRegularExpression(QStringLiteral("[^0-9]+")), Qt::SkipEmptyParts)) {
                const int n = number.toInt();
                if (n >= 1 && n <= static_cast<int>(m_set.jobs.size())) output.jobs.push_back(m_set.jobs[static_cast<std::size_t>(n) - 1].id);
            }
            QMetaObject::invokeMethod(this, [this, at] { showOutputs(at); }, Qt::QueuedConnection);
        }
    });
    row = new QHBoxLayout;
    outer->addLayout(row);
    connect(button(row, "addOutput", tr("Add an Output")), &QPushButton::clicked, this, [this] {
        m_set.outputs.push_back({freshJobId(m_set), {}, false, "output", {}});
        showOutputs(static_cast<int>(m_set.outputs.size()) - 1);
    });
    connect(button(row, "removeOutput", tr("Remove")), &QPushButton::clicked, this, [this] {
        const int at = m_outputs->currentRow();
        if (at < 0) return;
        m_set.outputs.erase(m_set.outputs.begin() + at);
        showOutputs(std::min(at, static_cast<int>(m_set.outputs.size()) - 1));
    });
    row->addStretch(1);
    connect(button(row, "usualJobs", tr("Usual Set")), &QPushButton::clicked, this, [this] {
        if (!m_set.empty() && QMessageBox::question(this, tr("Jobs"), tr("Put the usual set in place of these jobs?")) != QMessageBox::Yes) return;
        m_set = usualJobs();
        showJobs(0), showOutputs(0);
    });
    connect(button(row, "loadJobs", tr("From a File...")), &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Jobs from a File"), QFileInfo(m_boardFile).path(), tr("Jobs of ctrlEDA and of KiCad (*.ctrljobs *.kicad_jobset)"));
        if (path.isEmpty()) return;
        try {
            std::vector<std::string> notes;
            m_set = io::readJobs(io::readTextFile(path.toStdString()), &notes);
            showJobs(0), showOutputs(0);
            for (const std::string& one : notes) m_log->appendPlainText(findings::inLanguage(one));
        } catch (const std::exception& error) {
            QMessageBox::warning(this, tr("Jobs"), findings::inLanguage(error.what()));
        }
    });
    connect(button(row, "saveJobs", tr("To a File...")), &QPushButton::clicked, this, [this] {
        QString path = QFileDialog::getSaveFileName(this, tr("Jobs into a File"), QFileInfo(m_boardFile).path() + QStringLiteral("/jobs.ctrljobs"), tr("Jobs (*.ctrljobs)"));
        if (path.isEmpty()) return;
        if (QFileInfo(path).suffix().isEmpty()) path += QStringLiteral(".ctrljobs");
        try {
            io::writeTextFile(path.toStdString(), io::writeJobs(m_set));
        } catch (const std::exception& error) {
            QMessageBox::warning(this, tr("Jobs"), findings::inLanguage(error.what()));
        }
    });

    m_log = new QPlainTextEdit(this);
    m_log->setObjectName(QStringLiteral("log"));
    m_log->setReadOnly(true);
    m_log->setPlaceholderText(tr("What the jobs did is told here."));
    outer->addWidget(m_log, 1);
    row = new QHBoxLayout;
    outer->addLayout(row);
    connect(button(row, "runOutput", tr("Run the Output")), &QPushButton::clicked, this, [this] { run(false); });
    connect(button(row, "runAll", tr("Run All")), &QPushButton::clicked, this, [this] { run(true); });
    row->addStretch(1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    row->addWidget(buttons);

    allowCommands = [this](const QStringList& commands) {
        QMessageBox box(QMessageBox::Warning, tr("Jobs"), tr("These jobs run commands on this computer. Let them run only when you know what they do:"), QMessageBox::Yes | QMessageBox::No, this);
        box.setInformativeText(commands.join(QStringLiteral("\n")));
        box.setTextFormat(Qt::PlainText);
        box.setDefaultButton(QMessageBox::No);
        return box.exec() == QMessageBox::Yes;
    };
    showJobs(0), showOutputs(0);
}

QString JobsDialog::nameOf(const Job& job) const { return jobName(job); }

void JobsDialog::showJobs(int row) {
    m_filling = true;
    m_jobs->clear();
    for (std::size_t i = 0; i < m_set.jobs.size(); ++i) m_jobs->addItem(QStringLiteral("%1. %2").arg(i + 1).arg(nameOf(m_set.jobs[i])));
    m_jobs->setCurrentRow(m_set.jobs.empty() ? -1 : std::clamp(row, 0, static_cast<int>(m_set.jobs.size()) - 1));
    m_filling = false;
    showOptions();
}

void JobsDialog::showOptions() {
    delete m_options;
    m_options = new QWidget(m_optionsPlace);
    m_options->setObjectName(QStringLiteral("options"));
    m_optionsPlace->layout()->addWidget(m_options);
    auto* form = new QFormLayout(m_options);
    const int at = m_jobs->currentRow();
    if (at < 0) {
        form->addRow(new QLabel(tr("No job yet. Add one, or take the usual set."), m_options));
        return;
    }
    Job& job = m_set.jobs[static_cast<std::size_t>(at)];
    auto* name = new QLineEdit(QString::fromStdString(job.name), m_options);
    name->setObjectName(QStringLiteral("name"));
    name->setPlaceholderText(kindName(job.kind));
    form->addRow(tr("Name"), name);
    // The options are kept by the place of the job in the list: it does not change while they are shown.
    const auto job_ = [this, at]() -> Job& { return m_set.jobs[static_cast<std::size_t>(at)]; };
    connect(name, &QLineEdit::textChanged, this, [this, at, job_](const QString& text) {
        job_().name = text.trimmed().toStdString();
        m_jobs->item(at)->setText(QStringLiteral("%1. %2").arg(at + 1).arg(nameOf(job_())));
    });
    const JobKind* kind = jobKind(job.kind);
    if (!kind) {
        auto* words = new QLabel(tr("This job came from another program, and nothing here does it. It is kept as it is; outputs with it write nothing."), m_options);
        words->setWordWrap(true);
        form->addRow(words);
        return;
    }
    for (const JobOption& option : kind->options) {
        const std::string key = option.key, usual = option.usual;
        const auto keep = [job_, key, usual](const std::string& value) { if (value == usual) job_().options.erase(key); else job_().options[key] = value; };
        const QString meaning = findings::inLanguage(option.meaning), value = QString::fromStdString(jobOption(job, key));
        if (option.kind == JobOption::Kind::Switch) {
            auto* box = new QCheckBox(meaning, m_options);
            box->setObjectName(QString::fromStdString(key));
            box->setChecked(value == QLatin1String("yes"));
            connect(box, &QCheckBox::toggled, this, [keep](bool on) { keep(on ? "yes" : "no"); });
            form->addRow(box);
        } else if (option.kind == JobOption::Kind::Choice || key == "variant") {
            auto* box = new QComboBox(m_options);
            box->setObjectName(QString::fromStdString(key));
            for (const auto& [id, words] : option.choices) box->addItem(findings::inLanguage(words), QString::fromLatin1(id));
            if (key == "variant") {
                box->addItem(tr("The board as it is"), QString());
                for (const Board::Variant& variant : m_board.variants) box->addItem(QString::fromStdString(variant.name), QString::fromStdString(variant.name));
                if (box->findData(value) < 0) box->addItem(tr("%1 (the board has no such variant)").arg(value), value);
            }
            box->setCurrentIndex(box->findData(value));
            connect(box, &QComboBox::currentIndexChanged, this, [keep, box] { keep(box->currentData().toString().toStdString()); });
            form->addRow(meaning, box);
        } else if (option.kind == JobOption::Kind::Number) {
            auto* box = new QSpinBox(m_options);
            box->setObjectName(QString::fromStdString(key));
            box->setRange(64, 8000);
            box->setValue(value.toInt());
            connect(box, &QSpinBox::valueChanged, this, [keep](int number) { keep(std::to_string(number)); });
            form->addRow(meaning, box);
        } else {
            auto* box = new QLineEdit(value, m_options);
            box->setObjectName(QString::fromStdString(key));
            if (key == "file") box->setPlaceholderText(tr("By the name of the board"));
            if (key == "layers") box->setPlaceholderText(QStringLiteral("F.Cu, B.Cu, F.Mask, Edge.Cuts"));
            if (key == "command") box->setToolTip(tr("It runs in the folder of the board. The files written before it lie in the folder CTRLEDA_OUTPUT names, and what it puts there goes into the output."));
            connect(box, &QLineEdit::textChanged, this, [keep](const QString& text) { keep(text.trimmed().toStdString()); });
            form->addRow(meaning, box);
        }
    }
}

void JobsDialog::showOutputs(int row) {
    m_filling = true;
    m_outputs->setRowCount(static_cast<int>(m_set.outputs.size()));
    for (int at = 0; at < m_outputs->rowCount(); ++at) {
        const JobOutput& output = m_set.outputs[static_cast<std::size_t>(at)];
        QStringList numbers;
        for (const Job* job : output.jobs.empty() ? std::vector<const Job*>{} : jobsOf(m_set, output)) numbers << QString::number(job - m_set.jobs.data() + 1);
        m_outputs->setItem(at, 0, new QTableWidgetItem(QString::fromStdString(output.name)));
        m_outputs->setItem(at, 2, new QTableWidgetItem(QString::fromStdString(output.path)));
        m_outputs->setItem(at, 3, new QTableWidgetItem(numbers.join(QStringLiteral(", "))));
        auto* into = new QComboBox(m_outputs);
        into->addItems({tr("Folder"), tr("ZIP file")});
        into->setCurrentIndex(output.archive ? 1 : 0);
        connect(into, &QComboBox::currentIndexChanged, this, [this, at](int index) { m_set.outputs[static_cast<std::size_t>(at)].archive = index == 1; });
        m_outputs->setCellWidget(at, 1, into);
    }
    if (row >= 0 && row < m_outputs->rowCount()) m_outputs->setCurrentCell(row, 0);
    m_filling = false;
}

void JobsDialog::addJob(const std::string& kind) {
    m_set.jobs.push_back({freshJobId(m_set), kind, {}, {}});
    showJobs(static_cast<int>(m_set.jobs.size()) - 1);
}

void JobsDialog::moveJob(int by) {
    const int at = m_jobs->currentRow(), to = at + by;
    if (at < 0 || to < 0 || to >= static_cast<int>(m_set.jobs.size())) return;
    std::swap(m_set.jobs[static_cast<std::size_t>(at)], m_set.jobs[static_cast<std::size_t>(to)]);
    showJobs(to);
    showOutputs(m_outputs->currentRow());   // the numbers changed, the jobs they stand for not
}

void JobsDialog::run(bool all) {
    std::vector<const JobOutput*> outputs;
    for (std::size_t i = 0; i < m_set.outputs.size(); ++i) if (all || static_cast<int>(i) == m_outputs->currentRow()) outputs.push_back(&m_set.outputs[i]);
    if (outputs.empty()) {
        m_log->setPlainText(tr("There is no output to run: add one, it says where the files go."));
        return;
    }
    if (m_boardFile.isEmpty()) {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("The board is not saved yet. Folder for the outputs"));
        if (folder.isEmpty()) return;
        m_boardFile = QDir(folder).filePath(QString::fromStdString(m_board.name.empty() ? "board" : m_board.name) + QStringLiteral(".ctrlboard"));
    }
    jobs::Around around;
    around.boardFile = m_boardFile.toStdString(), around.paint = paintJob;
    QStringList commands;
    for (const JobOutput* output : outputs) for (const Job* job : jobsOf(m_set, *output)) if (job->kind == "command") commands << QString::fromStdString(jobs::filled(jobOption(*job, "command"), m_board, around));
    commands.removeDuplicates();
    if (!commands.isEmpty()) around.commands = allowCommands(commands);
    m_log->clear();
    around.begins = [this](const Job& job, int number, int of) {
        m_log->appendPlainText(tr("%1 of %2: %3...").arg(number).arg(of).arg(nameOf(job)));
        QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    };
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QStringList lines;
    for (const JobOutput* output : outputs) lines << told(m_set, *output, jobs::run(m_board, m_set, *output, around));
    QApplication::restoreOverrideCursor();
    m_log->setPlainText(lines.join(QLatin1Char('\n')));
}
