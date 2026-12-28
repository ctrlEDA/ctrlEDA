#pragma once

#include "ctrleda/core/Barcode.h"
#include "ctrleda/mcp/Session.h"

#include <QDialog>

class LengthBox;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;

// A QR code, a Data Matrix or a bar code for the board: a new one, or one that is there changed.
class BarcodeDialog : public QDialog {
    Q_OBJECT

public:
    BarcodeDialog(ctrleda::mcp::Session& session, int index, QWidget* parent);   // index -1: a new one
    int placed() const { return m_index; }

protected:
    void accept() override;

private:
    ctrleda::mcp::Session& m_session;
    int m_index;
    ctrleda::core::Logo m_shapes;
    QLineEdit* m_text = nullptr;
    QComboBox* m_kind = nullptr;
    QComboBox* m_level = nullptr;
    QComboBox* m_layer = nullptr;
    LengthBox* m_width = nullptr;
    LengthBox* m_height = nullptr;
    LengthBox* m_textSize = nullptr;
    LengthBox* m_x = nullptr;
    LengthBox* m_y = nullptr;
    QDoubleSpinBox* m_rotation = nullptr;
    QCheckBox* m_inverted = nullptr;
    QCheckBox* m_showText = nullptr;
    QWidget* m_picture = nullptr;
    QLabel* m_words = nullptr;
    QPushButton* m_ok = nullptr;
    ctrleda::core::Barcode code() const;
    void look();
};
