#include "BarcodeDialog.h"

#include "BoardView.h"
#include "Findings.h"
#include "LengthBox.h"

#include "ctrleda/core/BoardShape.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>

using namespace ctrleda::core;

namespace {

// The code as it will look: white ink on a green board.
class CodePicture : public QWidget {
public:
    CodePicture(const Logo& shapes, QWidget* parent) : QWidget(parent), m_shapes(shapes) { setMinimumSize(260, 260); }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(0x1d, 0x5c, 0x3a));
        if (m_shapes.width <= 0 || m_shapes.height <= 0) return;
        const double scale = std::min((width() - 30.0) / static_cast<double>(m_shapes.width), (height() - 30.0) / static_cast<double>(m_shapes.height));
        painter.translate(width() / 2.0, height() / 2.0);
        painter.scale(scale, -scale);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::white);
        for (const std::vector<Point>& shape : m_shapes.shapes) {
            painter.drawRect(QRectF(QPointF(static_cast<double>(shape[0].x), static_cast<double>(shape[0].y)), QPointF(static_cast<double>(shape[2].x), static_cast<double>(shape[2].y))));
        }
    }

private:
    const Logo& m_shapes;
};

}  // namespace

BarcodeDialog::BarcodeDialog(ctrleda::mcp::Session& session, int index, QWidget* parent) : QDialog(parent), m_session(session), m_index(index) {
    setObjectName(QStringLiteral("barcode"));
    setWindowTitle(index < 0 ? tr("Add a QR Code or Bar Code") : tr("QR Code or Bar Code"));
    const Board& board = session.board;
    const Barcode was = index < 0 ? Barcode{} : board.barcodes[static_cast<std::size_t>(index)];
    const auto length = [this](const char* name, Coord value, double low, double high) {
        auto* box = new LengthBox(this);
        box->setObjectName(QLatin1String(name));
        box->setRange(low, high);
        box->setValue(toMm(value));
        connect(box, &QDoubleSpinBox::valueChanged, this, &BarcodeDialog::look);
        return box;
    };
    m_text = new QLineEdit(index < 0 ? QStringLiteral("${NAME} ${REVISION}") : QString::fromStdString(was.text), this);
    m_text->setObjectName(QStringLiteral("text"));
    m_text->setToolTip(tr("${NAME}, ${REVISION}, ${DATE}, ${TITLE} and ${COMPANY} are filled in and follow the board"));
    m_kind = new QComboBox(this);
    m_kind->setObjectName(QStringLiteral("kind"));
    m_kind->addItems({QStringLiteral("QR"), QStringLiteral("Data Matrix"), QStringLiteral("Code 128"), QStringLiteral("Code 39")});
    m_kind->setCurrentIndex(static_cast<int>(was.kind));
    m_level = new QComboBox(this);
    m_level->setObjectName(QStringLiteral("level"));
    m_level->addItems({QStringLiteral("L (7 %)"), QStringLiteral("M (15 %)"), QStringLiteral("Q (25 %)"), QStringLiteral("H (30 %)")});
    m_level->setCurrentIndex(was.errorLevel);
    m_layer = new QComboBox(this);
    m_layer->setObjectName(QStringLiteral("layer"));
    for (const BoardView::DrawRow& row : BoardView::drawRows()) {
        if (row.layer == DrawLayer::Edge || row.layer == DrawLayer::Margin || row.layer == DrawLayer::Courtyard || row.layer == DrawLayer::Adhesive || row.layer == DrawLayer::Paste) continue;
        m_layer->addItem(BoardView::drawRowName(row));
    }
    m_layer->setCurrentIndex(std::max(0, m_layer->findText(QString::fromStdString(drawLayerName(was.layer, was.back)))));
    m_width = length("width", was.width, 1, 500);
    m_height = length("height", was.height, 0.5, 200);
    m_textSize = length("textSize", was.textSize, 0.3, 20);
    const OutlineSize size = outlineSize(board.outline);
    const Point centre = index < 0 ? Point{(size.low.x + size.high.x) / 2, (size.low.y + size.high.y) / 2} : barcodeCentre(board, index);
    m_x = length("x", centre.x, -2000, 2000);
    m_y = length("y", centre.y, -2000, 2000);
    m_rotation = new QDoubleSpinBox(this);
    m_rotation->setObjectName(QStringLiteral("rotation"));
    m_rotation->setRange(-360, 360);
    m_rotation->setSuffix(QStringLiteral(" °"));
    m_rotation->setValue(index < 0 ? 0 : barcodeAngle(board, index));
    m_inverted = new QCheckBox(tr("Print the ground and leave the code out of it"), this);
    m_inverted->setObjectName(QStringLiteral("inverted"));
    m_inverted->setChecked(was.inverted);
    m_showText = new QCheckBox(tr("Write the text under it"), this);
    m_showText->setObjectName(QStringLiteral("showText"));
    m_showText->setChecked(was.showText);
    auto* form = new QFormLayout;
    form->addRow(tr("Text"), m_text);
    form->addRow(tr("Kind"), m_kind);
    form->addRow(tr("Still reads when lost"), m_level);
    form->addRow(tr("Layer"), m_layer);
    form->addRow(tr("Width"), m_width);
    form->addRow(tr("Height of the bars"), m_height);
    form->addRow(m_inverted);
    form->addRow(m_showText);
    form->addRow(tr("Height of the text"), m_textSize);
    form->addRow(tr("Middle at X"), m_x);
    form->addRow(tr("Middle at Y"), m_y);
    form->addRow(tr("Rotation"), m_rotation);
    m_picture = new CodePicture(m_shapes, this);
    auto* columns = new QHBoxLayout;
    columns->addLayout(form);
    columns->addWidget(m_picture, 1);
    auto* layout = new QVBoxLayout(this);
    layout->addLayout(columns, 1);
    m_words = new QLabel(this);
    m_words->setObjectName(QStringLiteral("words"));
    m_words->setWordWrap(true);
    layout->addWidget(m_words);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_ok = buttons->button(QDialogButtonBox::Ok);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &BarcodeDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_text, &QLineEdit::textChanged, this, &BarcodeDialog::look);
    connect(m_kind, &QComboBox::currentIndexChanged, this, &BarcodeDialog::look);
    connect(m_level, &QComboBox::currentIndexChanged, this, &BarcodeDialog::look);
    connect(m_inverted, &QCheckBox::toggled, this, &BarcodeDialog::look);
    connect(m_showText, &QCheckBox::toggled, this, &BarcodeDialog::look);
    look();
}

Barcode BarcodeDialog::code() const {
    Barcode code = m_index < 0 ? Barcode{} : m_session.board.barcodes[static_cast<std::size_t>(m_index)];
    code.text = m_text->text().toStdString();
    code.kind = static_cast<Barcode::Kind>(m_kind->currentIndex());
    code.errorLevel = m_level->currentIndex();
    code.width = fromMm(m_width->value());
    code.height = fromMm(m_height->value());
    code.inverted = m_inverted->isChecked();
    code.showText = m_showText->isChecked();
    code.textSize = fromMm(m_textSize->value());
    parseDrawLayer(m_layer->currentText().toStdString(), code.layer, code.back);
    return code;
}

void BarcodeDialog::look() {
    if (!m_ok) return;
    const Barcode now = code();
    const bool bars = now.kind == Barcode::Kind::Code128 || now.kind == Barcode::Kind::Code39;
    m_level->setEnabled(now.kind == Barcode::Kind::Qr);
    m_height->setEnabled(bars);
    m_textSize->setEnabled(now.showText);
    try {
        const std::string says = barcodeText(m_session.board, now.text);
        m_shapes = barcodeShapes(now, says);
        const auto cells = barcodeCells(now.kind, says, now.errorLevel);
        const double cell = toMm(now.width) / static_cast<double>(cells[0].size());
        QString words = tr("It says: %1").arg(QString::fromStdString(says)) + QLatin1Char('\n') + tr("Cells across: %1, each %2 mm").arg(cells[0].size()).arg(cell, 0, 'f', 3);
        if (cell < 0.2) words += QLatin1Char('\n') + tr("Cells under 0.2 mm are hard to print and to read on silkscreen: make it wider or the text shorter.");
        if (now.layer == DrawLayer::Silkscreen && !now.inverted) words += QLatin1Char('\n') + tr("Light on a dark board many readers do not take it: print the ground instead.");
        m_words->setText(words);
        m_ok->setEnabled(true);
    } catch (const std::invalid_argument& error) {
        m_shapes = {};
        m_words->setText(findings::inLanguage(error.what()));
        m_ok->setEnabled(false);
    }
    m_picture->update();
}

void BarcodeDialog::accept() {
    Board& board = m_session.board;
    m_session.checkpoint();
    try {
        const int made = addBarcode(board, code(), {fromMm(m_x->value()), fromMm(m_y->value())}, m_rotation->value());
        if (m_index >= 0) {
            const int old = board.barcodes[static_cast<std::size_t>(m_index)].group;
            std::erase_if(board.drawings, [&](const FootprintGraphic& drawing) { return drawing.group == old; });
            board.barcodes[static_cast<std::size_t>(m_index)] = board.barcodes[static_cast<std::size_t>(made)];
            board.barcodes.pop_back();
        } else {
            m_index = made;
        }
    } catch (const std::invalid_argument& error) {
        m_session.takeBack();
        m_words->setText(findings::inLanguage(error.what()));
        return;
    }
    m_session.notify();
    QDialog::accept();
}
