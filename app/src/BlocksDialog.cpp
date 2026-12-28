#include "BlocksDialog.h"

#include "Findings.h"
#include "LibraryEditor.h"

#include "ctrleda/core/PartsTable.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>

#include <stdexcept>

using namespace ctrleda;

QString blocksFolder() { return QFileInfo(LibraryEditor::ownLibraryPath()).absolutePath() + QStringLiteral("/blocks"); }

bool saveBlockAsked(QWidget* parent, const mcp::Session& session, const core::Schematic& piece) {
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("saveBlock"));
    dialog.setWindowTitle(BlocksDialog::tr("Save as Reusable Block"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    auto* name = new QLineEdit(QString::fromStdString(piece.sheet.title), &dialog);
    name->setObjectName(QStringLiteral("name"));
    auto* description = new QPlainTextEdit(&dialog);
    description->setObjectName(QStringLiteral("description"));
    description->setMaximumHeight(90);
    auto* keywords = new QLineEdit(&dialog);
    keywords->setObjectName(QStringLiteral("keywords"));
    form->addRow(BlocksDialog::tr("Name"), name);
    form->addRow(BlocksDialog::tr("Description"), description);
    form->addRow(BlocksDialog::tr("Keywords"), keywords);
    layout->addLayout(form);
    const io::DesignBlock whole = io::makeBlock(session.board, piece, {}, true);
    auto* withLayout = new QCheckBox(BlocksDialog::tr("With the placement and the tracks from the board"), &dialog);
    withLayout->setObjectName(QStringLiteral("layout"));
    withLayout->setChecked(whole.hasLayout());
    withLayout->setEnabled(whole.hasLayout());
    layout->addWidget(withLayout);
    layout->addWidget(new QLabel(BlocksDialog::tr("Parts: %1, on the board: %2, tracks: %3, vias: %4")
                                     .arg(core::partRows(whole.board).size()).arg(whole.board.footprints.size()).arg(whole.board.tracks.size()).arg(whole.board.vias.size()), &dialog));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const auto usable = [&] { buttons->button(QDialogButtonBox::Save)->setEnabled(!name->text().trimmed().isEmpty()); };
    QObject::connect(name, &QLineEdit::textChanged, &dialog, usable);
    usable();
    if (dialog.exec() != QDialog::Accepted) return false;
    io::DesignBlock block = io::makeBlock(session.board, piece, name->text().trimmed().toStdString(), withLayout->isChecked());
    block.description = description->toPlainText().trimmed().toStdString();
    block.keywords = keywords->text().trimmed().toStdString();
    QString file = name->text().trimmed();
    file.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
    QDir().mkpath(blocksFolder());
    const QString path = blocksFolder() + QLatin1Char('/') + file + QStringLiteral(".ctrlblock");
    if (QFile::exists(path) && QMessageBox::question(parent, BlocksDialog::tr("Save as Reusable Block"),
                                                     BlocksDialog::tr("There is a block called %1 already. Replace it?").arg(name->text().trimmed())) != QMessageBox::Yes) {
        return false;
    }
    try {
        io::saveBlock(block, path.toStdString());
    } catch (const std::exception& error) {
        QMessageBox::warning(parent, BlocksDialog::tr("Save as Reusable Block"), findings::inLanguage(error.what()));
        return false;
    }
    return true;
}

BlocksDialog::BlocksDialog(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("blocks"));
    setWindowTitle(tr("Insert Reusable Block"));
    resize(640, 420);
    auto* layout = new QVBoxLayout(this);
    m_filter = new QLineEdit(this);
    m_filter->setObjectName(QStringLiteral("filter"));
    m_filter->setPlaceholderText(tr("Search"));
    m_filter->setClearButtonEnabled(true);
    layout->addWidget(m_filter);
    auto* middle = new QHBoxLayout;
    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("blockList"));
    m_about = new QLabel(this);
    m_about->setObjectName(QStringLiteral("about"));
    m_about->setWordWrap(true);
    m_about->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_about->setTextInteractionFlags(Qt::TextSelectableByMouse);
    middle->addWidget(m_list, 1);
    middle->addWidget(m_about, 1);
    layout->addLayout(middle, 1);
    m_asSheet = new QCheckBox(tr("On a sheet of its own"), this);
    m_asSheet->setObjectName(QStringLiteral("asSheet"));
    m_layout = new QCheckBox(tr("Place and route its parts on the board as in the block"), this);
    m_layout->setObjectName(QStringLiteral("layout"));
    m_layout->setChecked(true);
    layout->addWidget(m_asSheet);
    layout->addWidget(m_layout);
    auto* row = new QHBoxLayout;
    auto* other = new QPushButton(tr("From a File..."), this);
    other->setObjectName(QStringLiteral("fromFile"));
    auto* remove = new QPushButton(tr("Delete the Block"), this);
    remove->setObjectName(QStringLiteral("deleteBlock"));
    for (QPushButton* button : {other, remove}) button->setAutoDefault(false), row->addWidget(button);
    row->addStretch(1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Insert"));
    row->addWidget(buttons);
    layout->addLayout(row);
    const auto take = [this] {
        const QListWidgetItem* item = m_list->currentItem();
        if (!item) return;
        try {
            m_block = io::loadBlock(item->data(Qt::UserRole).toString().toStdString());
            accept();
        } catch (const std::exception& error) {
            QMessageBox::warning(this, windowTitle(), findings::inLanguage(error.what()));
        }
    };
    connect(buttons, &QDialogButtonBox::accepted, this, take);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_list, &QListWidget::itemDoubleClicked, this, take);
    connect(m_list, &QListWidget::currentRowChanged, this, [this, buttons, remove](int at) {
        buttons->button(QDialogButtonBox::Ok)->setEnabled(at >= 0);
        remove->setEnabled(at >= 0);
        show(at);
    });
    connect(m_filter, &QLineEdit::textChanged, this, &BlocksDialog::read);
    connect(other, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, windowTitle(), {}, tr("Blocks (*.ctrlblock)"));
        if (path.isEmpty()) return;
        // It is kept with the others, to be there next time.
        QDir().mkpath(blocksFolder());
        const QString kept = blocksFolder() + QLatin1Char('/') + QFileInfo(path).fileName();
        if (QFileInfo(path) != QFileInfo(kept)) {
            try {
                (void)io::loadBlock(path.toStdString());
            } catch (const std::exception& error) {
                QMessageBox::warning(this, windowTitle(), findings::inLanguage(error.what()));
                return;
            }
            if (QFile::exists(kept) && QMessageBox::question(this, windowTitle(), tr("There is a block called %1 already. Replace it?").arg(QFileInfo(path).completeBaseName())) != QMessageBox::Yes) return;
            QFile::remove(kept);
            QFile::copy(path, kept);
        }
        m_filter->clear();
        read();
        for (int i = 0; i < m_list->count(); ++i) if (QFileInfo(m_list->item(i)->data(Qt::UserRole).toString()) == QFileInfo(kept)) m_list->setCurrentRow(i);
    });
    connect(remove, &QPushButton::clicked, this, [this] {
        const QListWidgetItem* item = m_list->currentItem();
        if (!item || QMessageBox::question(this, windowTitle(), tr("Delete the block %1?").arg(item->text())) != QMessageBox::Yes) return;
        const QString path = item->data(Qt::UserRole).toString();
        if (!QFile::moveToTrash(path)) QFile::remove(path);
        read();
    });
    buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
    remove->setEnabled(false);
    read();
}

bool BlocksDialog::asSheet() const { return m_asSheet->isChecked(); }
bool BlocksDialog::layoutWanted() const { return m_layout->isChecked(); }

void BlocksDialog::read() {
    m_list->clear();
    QDirIterator files(blocksFolder(), {QStringLiteral("*.ctrlblock")}, QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        QString name = QFileInfo(path).completeBaseName(), words = name;
        try {
            const io::DesignBlock block = io::loadBlock(path.toStdString());
            if (!block.name.empty()) name = QString::fromStdString(block.name);
            words = QString::fromStdString(block.name + " " + block.description + " " + block.keywords);
        } catch (const std::exception&) {
        }
        const QStringList wanted = m_filter->text().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (!std::all_of(wanted.begin(), wanted.end(), [&](const QString& word) { return words.contains(word, Qt::CaseInsensitive); })) continue;
        auto* item = new QListWidgetItem(name, m_list);
        item->setData(Qt::UserRole, path);
    }
    m_list->sortItems();
    if (m_list->count() > 0) m_list->setCurrentRow(0);
    else m_about->setText(m_filter->text().isEmpty() ? tr("There is no block yet. Select a part of a schematic and choose Save as Reusable Block.") : tr("Nothing found."));
}

void BlocksDialog::show(int row) {
    if (row < 0) return;
    try {
        const io::DesignBlock block = io::loadBlock(m_list->item(row)->data(Qt::UserRole).toString().toStdString());
        QStringList lines{QStringLiteral("<b>%1</b>").arg(QString::fromStdString(block.name).toHtmlEscaped())};
        if (!block.description.empty()) lines << QString::fromStdString(block.description).toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"));
        const std::vector<core::PartRow> parts = core::partRows(block.board);
        lines << tr("Parts: %1, on the board: %2, tracks: %3, vias: %4").arg(parts.size()).arg(block.board.footprints.size()).arg(block.board.tracks.size()).arg(block.board.vias.size());
        QStringList values;
        for (const core::PartRow& part : parts) values << QString::fromStdString(part.reference + " " + part.value).toHtmlEscaped();
        if (values.size() > 40) values = values.mid(0, 40) << QStringLiteral("...");
        lines << values.join(QStringLiteral(", "));
        m_about->setText(lines.join(QStringLiteral("<br><br>")));
        m_layout->setEnabled(block.hasLayout());
    } catch (const std::exception& error) {
        m_about->setText(findings::inLanguage(error.what()));
        m_layout->setEnabled(false);
    }
}
