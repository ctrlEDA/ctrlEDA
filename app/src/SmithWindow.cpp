#include "SmithWindow.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <cmath>

#include "Findings.h"
#include "Folders.h"
#include "Theme.h"

namespace smith = ctrleda::core::smith;
using ctrleda::io::SmithCurve;
using smith::Complex;

namespace {

const QColor kColours[] = {QColor(0xd9, 0x53, 0x4f), QColor(0x3b, 0x8e, 0xd0), QColor(0x2e, 0xa0, 0x5a), QColor(0xa5, 0x6c, 0xc9), QColor(0xd6, 0x8a, 0x1c), QColor(0x26, 0xa3, 0xad)};
QColor colourOf(const SmithCurve& curve, std::size_t index) { return curve.colour.empty() ? kColours[index % 6] : QColor(QString::fromStdString(curve.colour)); }

// "2.2 n", as people write it: with the letter for the power of ten.
QString engineering(double value) {
    if (value == 0 || !std::isfinite(value)) return QString::number(value);
    static const std::pair<double, const char*> steps[] = {{1e9, "G"}, {1e6, "M"}, {1e3, "k"}, {1, ""}, {1e-3, "m"}, {1e-6, "\u00b5"}, {1e-9, "n"}, {1e-12, "p"}, {1e-15, "f"}};
    for (const auto& [size, letter] : steps) {
        if (std::abs(value) >= size * 0.9999999 || size == 1e-15) return QString::number(value / size, 'g', 4) + QLatin1Char(' ') + QString::fromUtf8(letter);
    }
    return QString::number(value);
}
// ... and as SPICE reads it, without a space: what goes into a field.
QString written(double value) {
    QString text = engineering(value);
    text.replace(QLatin1String(" M"), QLatin1String("meg")).replace(QString::fromUtf8("\u00b5"), QLatin1String("u"));
    return text.remove(QLatin1Char(' '));
}

}  // namespace

// ---- the chart ---------------------------------------------------------------------------------------

SmithView::SmithView(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("smithView"));
    setMouseTracking(true);
    setMinimumSize(420, 420);
}
void SmithView::setCurves(std::vector<SmithCurve> curves) { m_curves = std::move(curves); update(); }
void SmithView::setAdmittance(bool on) { m_admittance = on; update(); }
double SmithView::radius() const { return std::max(20.0, std::min(width(), height()) / 2.0 - 30) * m_zoom; }
QPointF SmithView::placeOf(Complex gamma) const { return rect().toRectF().center() + m_moved + QPointF(gamma.real(), -gamma.imag()) * radius(); }
Complex SmithView::gammaAt(QPointF place) const {
    const QPointF from = (place - rect().toRectF().center() - m_moved) / radius();
    return {from.x(), -from.y()};
}

void SmithView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), Theme::background());
    const double r = radius();
    const QPointF middle = placeOf({0, 0});
    QPainterPath unit;
    unit.addEllipse(middle, r, r);
    QColor line = Theme::foreground(), other = QColor(0xd6, 0x8a, 0x1c);
    line.setAlphaF(0.28F), other.setAlphaF(0.45F);
    p.save();
    p.setClipPath(unit);
    p.setBrush(Qt::NoBrush);
    for (int turn = m_admittance ? 1 : 0; turn >= 0; --turn) {
        const double side = turn ? -1 : 1;
        p.setPen(QPen(turn ? other : line, 1));
        for (const auto& circle : ctrleda::io::smithGrid()) {
            if (circle.radius * r > 1e6) continue;
            p.drawEllipse(placeOf({side * circle.x, side * circle.y}), circle.radius * r, circle.radius * r);
        }
    }
    p.setPen(QPen(line, 1));
    p.drawLine(placeOf({-1, 0}), placeOf({1, 0}));
    p.restore();
    p.setPen(QPen(Theme::foreground(), 1.4));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(middle, r, r);
    QFont small = font();
    small.setPointSizeF(small.pointSizeF() * 0.8);
    p.setFont(small);
    QColor text = Theme::foreground();
    text.setAlphaF(0.75F);
    p.setPen(text);
    for (const auto& circle : ctrleda::io::smithGrid()) {
        if (circle.reactance) {
            const QPointF at = middle + QPointF(circle.labelX, -circle.labelY) * (r + 14);
            p.drawText(QRectF(at.x() - 24, at.y() - 9, 48, 18), Qt::AlignCenter, (circle.value < 0 ? QStringLiteral("-j") : QStringLiteral("j")) + QString::number(std::abs(circle.value)));
        } else if (circle.value > 0) {
            p.drawText(placeOf({circle.labelX, 0}) + QPointF(3, -3), QString::number(circle.value));
        }
    }
    for (std::size_t c = 0; c < m_curves.size(); ++c) {
        const SmithCurve& curve = m_curves[c];
        const QColor colour = colourOf(curve, c);
        if (curve.gammas.size() > 1) {
            QPolygonF way;
            for (const Complex& gamma : curve.gammas) way << placeOf(gamma);
            p.setPen(QPen(colour, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPolyline(way);
        }
        p.setPen(Qt::NoPen);
        p.setBrush(colour);
        for (std::size_t i = 0; i < curve.gammas.size(); ++i) {
            if (curve.dots || i + 1 == curve.gammas.size()) p.drawEllipse(placeOf(curve.gammas[i]), 4, 4);
        }
    }
    // What the colours are.
    double row = 10;
    for (std::size_t c = 0; c < m_curves.size(); ++c) {
        if (m_curves[c].name.empty()) continue;
        p.setPen(Qt::NoPen);
        p.setBrush(colourOf(m_curves[c], c));
        p.drawRect(QRectF(10, row + 6, 14, 4));
        p.setPen(Theme::foreground());
        p.drawText(QRectF(30, row, width() - 40, 16), Qt::AlignVCenter | Qt::AlignLeft, QString::fromStdString(m_curves[c].name));
        row += 17;
    }
    if (m_mark) {
        p.setPen(QPen(Theme::foreground(), 1));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(placeOf(*m_mark), 6, 6);
    }
}

void SmithView::wheelEvent(QWheelEvent* event) {
    const Complex under = gammaAt(event->position());
    m_zoom = std::clamp(m_zoom * std::pow(1.0015, event->angleDelta().y()), 1.0, 60.0);
    if (m_zoom <= 1.0001) m_moved = {};
    else m_moved += event->position() - placeOf(under);
    update();
    event->accept();
}
void SmithView::mousePressEvent(QMouseEvent* event) { m_grabbed = event->position(); }
void SmithView::mouseDoubleClickEvent(QMouseEvent*) { m_zoom = 1, m_moved = {}; update(); }
void SmithView::mouseMoveEvent(QMouseEvent* event) {
    if (event->buttons() & Qt::LeftButton) {
        m_moved += event->position() - m_grabbed;
        m_grabbed = event->position();
        update();
        return;
    }
    // Near a curve its own point counts, with the frequency it has there.
    Complex gamma = gammaAt(event->position());
    double frequency = 0, best = 12;
    for (const SmithCurve& curve : m_curves) {
        for (std::size_t i = 0; i < curve.gammas.size(); ++i) {
            const double away = QLineF(placeOf(curve.gammas[i]), event->position()).length();
            if (away >= best) continue;
            best = away, gamma = curve.gammas[i], frequency = i < curve.frequencies.size() ? curve.frequencies[i] : 0;
        }
    }
    if (std::abs(gamma) > 1 && best >= 12) {
        m_mark.reset();
        emit left();
    } else {
        m_mark = gamma;
        emit pointed(gamma.real(), gamma.imag(), frequency);
    }
    update();
}
void SmithView::leaveEvent(QEvent*) { m_mark.reset(); emit left(); update(); }

// ---- the window --------------------------------------------------------------------------------------

SmithWindow::SmithWindow(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("smithWindow"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowFlag(Qt::WindowMaximizeButtonHint);
    setWindowTitle(tr("Smith Chart"));
    auto* outer = new QHBoxLayout(this);
    auto* split = new QSplitter(Qt::Horizontal, this);
    outer->addWidget(split);
    auto* side = new QWidget(split);
    auto* column = new QVBoxLayout(side);
    auto* form = new QFormLayout;
    const auto field = [&](const char* name, const QString& label, const QString& value) {
        auto* edit = new QLineEdit(value, side);
        edit->setObjectName(QString::fromLatin1(name));
        connect(edit, &QLineEdit::textChanged, this, &SmithWindow::work);
        form->addRow(label, edit);
        return edit;
    };
    m_reference = field("reference", tr("Impedance of the source and of the chart (Ω)"), QStringLiteral("50"));
    m_frequency = field("frequency", tr("Frequency (Hz)"), QStringLiteral("100meg"));
    m_resistance = field("resistance", tr("Load: resistance (Ω)"), QStringLiteral("25"));
    m_reactance = field("reactance", tr("Load: reactance (Ω)"), QStringLiteral("-30"));
    m_frequency->setToolTip(tr("Numbers may have a letter for their size, as in SPICE: 2.2n, 10p, 4.7k, 868meg, 2.4g"));
    column->addLayout(form);
    column->addWidget(new QLabel(tr("From the load to the source:"), side));
    m_parts = new QTableWidget(0, 5, side);
    m_parts->setObjectName(QStringLiteral("parts"));
    m_parts->setHorizontalHeaderLabels({tr("Part"), tr("Value"), tr("Line: Ω"), tr("ps/mm"), tr("dB/m")});
    m_parts->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_parts->verticalHeader()->hide();
    m_parts->setMinimumHeight(130);
    m_parts->horizontalHeader()->setMinimumSectionSize(48);
    for (int c = 1; c < 5; ++c) m_parts->setColumnWidth(c, c == 1 ? 72 : 56);
    m_parts->setMinimumWidth(400);
    m_parts->setToolTip(tr("Ohms, henries or farads; of a line and a stub the length in millimetres, its impedance, its delay and its loss"));
    connect(m_parts, &QTableWidget::itemChanged, this, &SmithWindow::work);
    column->addWidget(m_parts, 1);
    auto* row = new QHBoxLayout;
    const auto button = [&](const char* name, const QString& text) {
        auto* made = new QPushButton(text, side);
        made->setObjectName(QString::fromLatin1(name));
        made->setAutoDefault(false);
        row->addWidget(made);
        return made;
    };
    connect(button("addPart", tr("Add a Part")), &QPushButton::clicked, this, [this] { addPart({smith::Part::Kind::SeriesL, 10e-9}); });
    connect(button("removePart", tr("Remove")), &QPushButton::clicked, this, [this] {
        const int at = m_parts->currentRow() >= 0 ? m_parts->currentRow() : m_parts->rowCount() - 1;
        if (at < 0) return;
        m_parts->removeRow(at);
        work();
    });
    row->addStretch(1);
    column->addLayout(row);
    column->addWidget(new QLabel(tr("Ways to match the load (double click takes one):"), side));
    m_matches = new QListWidget(side);
    m_matches->setObjectName(QStringLiteral("matches"));
    m_matches->setMaximumHeight(96);
    connect(m_matches, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        const std::vector<smith::Part> taken = m_ways[static_cast<std::size_t>(m_matches->row(item))];
        {
            const QSignalBlocker quiet(m_parts);
            m_filling = true;
            m_parts->setRowCount(0);
            for (const smith::Part& part : taken) addPart(part);
            m_filling = false;
        }
        work();
    });
    column->addWidget(m_matches);
    m_result = new QLabel(side);
    m_result->setObjectName(QStringLiteral("result"));
    m_result->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_result->setWordWrap(true);
    column->addWidget(m_result);
    column->addWidget(new QLabel(tr("Measured or simulated:"), side));
    m_files = new QListWidget(side);
    m_files->setObjectName(QStringLiteral("measured"));
    m_files->setMaximumHeight(96);
    column->addWidget(m_files);
    row = new QHBoxLayout;
    connect(button("open", tr("Open Touchstone...")), &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Open Touchstone"), inLastFolder({}), tr("Touchstone (*.s1p *.s2p *.s3p *.s4p *.ts);;All files (*)"));
        if (!path.isEmpty()) openTouchstone(path);
    });
    connect(button("removeMeasured", tr("Remove")), &QPushButton::clicked, this, [this] {
        const int at = m_files->currentRow() >= 0 ? m_files->currentRow() : m_files->count() - 1;
        if (at < 0) return;
        m_measured.erase(m_measured.begin() + at);
        delete m_files->takeItem(at);
        work();
    });
    row->addStretch(1);
    column->addLayout(row);
    auto* scroll = new QScrollArea(split);
    scroll->setWidget(side);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumWidth(side->minimumSizeHint().width() + 24);
    split->addWidget(scroll);

    auto* right = new QWidget(split);
    auto* chart = new QVBoxLayout(right);
    chart->setContentsMargins(0, 0, 0, 0);
    m_view = new SmithView(right);
    chart->addWidget(m_view, 1);
    m_cursor = new QLabel(right);
    m_cursor->setObjectName(QStringLiteral("cursor"));
    m_cursor->setMinimumHeight(fontMetrics().height() * 2 + 4);
    m_cursor->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    chart->addWidget(m_cursor);
    row = new QHBoxLayout;
    m_admittance = new QCheckBox(tr("Lines of the admittance too"), right);
    m_admittance->setObjectName(QStringLiteral("admittance"));
    connect(m_admittance, &QCheckBox::toggled, m_view, &SmithView::setAdmittance);
    row->addWidget(m_admittance);
    row->addStretch(1);
    connect(button("save", tr("Save as SVG...")), &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, tr("Save as SVG"), inLastFolder(QStringLiteral("smith.svg")), tr("SVG (*.svg)"));
        if (path.isEmpty()) return;
        QFile file(path);
        const QByteArray svg = QByteArray::fromStdString(ctrleda::io::smithSvg(curves(), reference(), m_admittance->isChecked()));
        if (!file.open(QIODevice::WriteOnly) || file.write(svg) != svg.size()) QMessageBox::warning(this, windowTitle(), tr("The file could not be written: %1").arg(file.errorString()));
    });
    chart->addLayout(row);
    split->addWidget(right);
    split->setStretchFactor(1, 1);
    split->setSizes({450, 650});
    connect(m_view, &SmithView::pointed, this, [this](double x, double y, double at) {
        m_cursor->setText((at > 0 ? tr("At %1Hz: ").arg(engineering(at)) : QString()) + described({x, y}, at > 0 ? at : frequency()));
    });
    connect(m_view, &SmithView::left, this, [this] { m_cursor->clear(); });
    resize(1080, 760);
    work();
}

double SmithWindow::valueOf(const QLineEdit* field, double otherwise) const {
    double value = 0;
    return ctrleda::io::spiceNumber(field->text().trimmed().replace(QLatin1Char(','), QLatin1Char('.')).toStdString(), value) ? value : otherwise;
}
double SmithWindow::reference() const { const double ohms = valueOf(m_reference, 50); return ohms > 0 ? ohms : 50; }
double SmithWindow::frequency() const {
    double hertz = 0;
    return ctrleda::io::spiceFrequency(m_frequency->text().trimmed().replace(QLatin1Char(','), QLatin1Char('.')).toStdString(), hertz) ? std::max(0.0, hertz) : 0;
}
Complex SmithWindow::load() const { return {std::max(0.0, valueOf(m_resistance, 0)), valueOf(m_reactance, 0)}; }

QString SmithWindow::described(Complex gamma, double at) const {
    const Complex z = smith::impedanceOf(gamma, reference());
    const double size = std::abs(gamma);
    QString text = std::abs(z) >= 1e9 ? tr("open") : tr("%1 %2 j%3 Ω").arg(z.real(), 0, 'f', 2).arg(z.imag() <= -0.005 ? QStringLiteral("-") : QStringLiteral("+")).arg(std::abs(z.imag()), 0, 'f', 2);
    if (at > 0 && std::abs(z) < 1e9 && std::abs(z.imag()) >= 0.005) {
        const double w = 2 * 3.14159265358979323846 * at;
        text += z.imag() > 0 ? tr(" (in series %1H)").arg(engineering(z.imag() / w)) : tr(" (in series %1F)").arg(engineering(-1 / (w * z.imag())));
    }
    text += QLatin1Char('\n') + tr("Reflection %1 at %2°, VSWR %3, return loss %4 dB")
                                    .arg(size, 0, 'f', 3).arg(std::arg(gamma) * 180 / 3.14159265358979323846, 0, 'f', 1)
                                    .arg(size < 0.9999 ? QString::number(smith::vswr(gamma), 'f', 2) : QStringLiteral("∞"))
                                    .arg(size > 1e-6 ? QString::number(smith::returnLoss(gamma), 'f', 1) : QStringLiteral("∞"));
    return text;
}

void SmithWindow::addPart(const smith::Part& part) {
    const bool before = std::exchange(m_filling, true);
    const int at = m_parts->rowCount();
    m_parts->insertRow(at);
    auto* kind = new QComboBox(m_parts);
    kind->addItems({tr("Resistor in series"), tr("Coil in series"), tr("Capacitor in series"), tr("Resistor across"), tr("Coil across"), tr("Capacitor across"),
                    tr("Line"), tr("Open stub"), tr("Shorted stub")});
    kind->setCurrentIndex(static_cast<int>(part.kind));
    m_parts->setCellWidget(at, 0, kind);
    m_parts->setItem(at, 1, new QTableWidgetItem(smith::isLine(part.kind) ? QString::number(part.value) : written(part.value)));
    // The last three are of lines only.
    const auto lineCells = [this](int row, bool line, const smith::Part& values) {
        const double numbers[] = {values.ohms, values.delay, values.loss};
        for (int c = 0; c < 3; ++c) {
            auto* item = new QTableWidgetItem(line ? QString::number(numbers[c]) : QString());
            if (!line) item->setFlags(item->flags() & ~(Qt::ItemIsEditable | Qt::ItemIsEnabled));
            m_parts->setItem(row, 2 + c, item);
        }
    };
    lineCells(at, smith::isLine(part.kind), part);
    connect(kind, &QComboBox::currentIndexChanged, this, [this, kind, lineCells](int index) {
        // Another kind has other sizes: a value that fits it, to begin with.
        static const char* const usual[] = {"50", "10n", "10p", "50", "10n", "10p", "10", "10", "10"};
        for (int r = 0; r < m_parts->rowCount(); ++r) {
            if (m_parts->cellWidget(r, 0) != kind) continue;
            const bool line = smith::isLine(static_cast<smith::Part::Kind>(index)), was = !m_parts->item(r, 2)->text().isEmpty();
            if (line != was) lineCells(r, line, {});
            m_parts->item(r, 1)->setText(QString::fromLatin1(usual[index]));
        }
        work();
    });
    m_filling = before;
    work();
}

std::vector<smith::Part> SmithWindow::parts() const {
    std::vector<smith::Part> found;
    for (int row = 0; row < m_parts->rowCount(); ++row) {
        const auto* kind = qobject_cast<QComboBox*>(m_parts->cellWidget(row, 0));
        if (!kind) continue;
        const auto number = [&](int column, double& into) {
            const QTableWidgetItem* item = m_parts->item(row, column);
            double value = 0;
            const bool read = item && ctrleda::io::spiceNumber(item->text().trimmed().replace(QLatin1Char(','), QLatin1Char('.')).toStdString(), value) && value >= 0;
            if (read) into = value;
            return read;
        };
        smith::Part part;
        part.kind = static_cast<smith::Part::Kind>(kind->currentIndex());
        // A row whose value is not typed in yet does nothing.
        if (!number(1, part.value) || (part.value <= 0 && part.kind != smith::Part::Kind::SeriesR)) continue;
        number(2, part.ohms), number(3, part.delay), number(4, part.loss);
        found.push_back(part);
    }
    return found;
}

std::vector<SmithCurve> SmithWindow::curves() const {
    std::vector<SmithCurve> drawn;
    Complex at = load();
    drawn.push_back({tr("Load").toStdString(), {smith::gammaOf(at, reference())}, {}, "#8a94a0"});
    const QStringList names{tr("Resistor in series"), tr("Coil in series"), tr("Capacitor in series"), tr("Resistor across"), tr("Coil across"), tr("Capacitor across"), tr("Line"), tr("Open stub"), tr("Shorted stub")};
    for (const smith::Part& part : parts()) {
        const QString size = smith::isLine(part.kind) ? QString::number(part.value) + QStringLiteral(" mm") : engineering(part.value);
        drawn.push_back({(names[static_cast<int>(part.kind)] + QLatin1Char(' ') + size).toStdString(), smith::way(part, at, frequency(), reference())});
        at = smith::through(part, at, frequency());
    }
    for (const Measured& one : m_measured) {
        for (int port = 1; port <= one.parameters.ports; ++port) {
            SmithCurve curve;
            curve.name = (one.name + (one.parameters.ports > 1 ? QStringLiteral(" S%1%1").arg(port) : QString())).toStdString();
            for (std::size_t i = 0; i < one.parameters.frequencies.size(); ++i) {
                // Against the impedance of this chart.
                curve.gammas.push_back(smith::gammaOf(smith::impedanceOf(one.parameters.at(i, port, port), one.parameters.reference), reference()));
                curve.frequencies.push_back(one.parameters.frequencies[i]);
            }
            drawn.push_back(std::move(curve));
        }
    }
    return drawn;
}

void SmithWindow::work() {
    if (m_filling || !m_view) return;
    m_view->setCurves(curves());
    const Complex seen = smith::through(parts(), load(), frequency());
    m_result->setText(tr("The source sees:") + QLatin1Char('\n') + described(smith::gammaOf(seen, reference()), frequency()));
    m_ways = smith::matches(load(), reference(), frequency());
    m_matches->clear();
    for (const auto& way : m_ways) {
        QStringList words;
        for (const smith::Part& part : way) {
            const QString size = engineering(part.value);
            words << (part.kind == smith::Part::Kind::SeriesL   ? tr("%1H in series").arg(size)
                      : part.kind == smith::Part::Kind::SeriesC ? tr("%1F in series").arg(size)
                      : part.kind == smith::Part::Kind::ShuntL  ? tr("%1H across").arg(size)
                                                                : tr("%1F across").arg(size));
        }
        m_matches->addItem(words.isEmpty() ? tr("It is matched already") : words.join(tr(", then ")));
    }
    if (m_ways.empty()) m_matches->addItem(tr("A load without resistance takes no power: nothing matches it"));
    m_matches->setEnabled(!m_ways.empty());
}

void SmithWindow::addMeasured(const QString& name, const smith::Parameters& parameters) {
    m_measured.push_back({name, parameters});
    m_files->addItem(tr("%1 (%2Hz to %3Hz, %4 points)").arg(name, engineering(parameters.frequencies.front()), engineering(parameters.frequencies.back())).arg(parameters.frequencies.size()));
    work();
}

bool SmithWindow::openTouchstone(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, windowTitle(), tr("The file could not be read: %1").arg(file.errorString()));
        return false;
    }
    try {
        addMeasured(QFileInfo(path).fileName(), smith::readTouchstone(file.readAll().toStdString(), smith::portsOfName(path.toStdString())));
        return true;
    } catch (const std::exception& error) {
        QMessageBox::warning(this, windowTitle(), findings::inLanguage(error.what()));
        return false;
    }
}
