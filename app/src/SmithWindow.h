#pragma once

#include <QDialog>
#include <QWidget>

#include <optional>

#include "ctrleda/io/SmithChart.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QTableWidget;

// The chart itself: the circles, the curves over them, and the place the mouse stands at. The wheel zooms where the
// mouse is, a drag moves the chart, a double click shows all of it again.
class SmithView : public QWidget {
    Q_OBJECT
public:
    explicit SmithView(QWidget* parent = nullptr);
    void setCurves(std::vector<ctrleda::io::SmithCurve> curves);
    void setAdmittance(bool on);
    const std::vector<ctrleda::io::SmithCurve>& curves() const { return m_curves; }
    QPointF placeOf(ctrleda::core::smith::Complex gamma) const;
    ctrleda::core::smith::Complex gammaAt(QPointF place) const;
    double zoom() const { return m_zoom; }

signals:
    // The reflection under the mouse; on a curve that has frequencies the one of its point there (Hz), else 0.
    void pointed(double real, double imaginary, double frequency);
    void left();

protected:
    void paintEvent(QPaintEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    double radius() const;
    std::vector<ctrleda::io::SmithCurve> m_curves;
    bool m_admittance = false;
    double m_zoom = 1;
    QPointF m_moved, m_grabbed;
    std::optional<ctrleda::core::smith::Complex> m_mark;
};

// A Smith chart: a load at a frequency and the parts between it and the source, each drawn as the way it makes; the
// ways to match it; and measured or simulated reflections over the frequency (Touchstone files, an AC simulation).
class SmithWindow : public QDialog {
    Q_OBJECT
public:
    explicit SmithWindow(QWidget* parent = nullptr);
    // Curves from outside: one for each, over what the window works out.
    void addMeasured(const QString& name, const ctrleda::core::smith::Parameters& parameters);
    bool openTouchstone(const QString& path);
    SmithView* view() const { return m_view; }

private:
    void work();
    void addPart(const ctrleda::core::smith::Part& part);
    std::vector<ctrleda::core::smith::Part> parts() const;
    std::vector<ctrleda::io::SmithCurve> curves() const;
    double valueOf(const QLineEdit* field, double otherwise) const;
    double reference() const;
    double frequency() const;
    ctrleda::core::smith::Complex load() const;
    QString described(ctrleda::core::smith::Complex gamma, double frequency) const;

    struct Measured {
        QString name;
        ctrleda::core::smith::Parameters parameters;
    };
    std::vector<Measured> m_measured;
    std::vector<std::vector<ctrleda::core::smith::Part>> m_ways;
    bool m_filling = false;
    SmithView* m_view = nullptr;
    QLineEdit *m_reference = nullptr, *m_frequency = nullptr, *m_resistance = nullptr, *m_reactance = nullptr;
    QTableWidget* m_parts = nullptr;
    QListWidget *m_matches = nullptr, *m_files = nullptr;
    QLabel *m_result = nullptr, *m_cursor = nullptr;
    QCheckBox* m_admittance = nullptr;
};
