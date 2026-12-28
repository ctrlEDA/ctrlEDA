#pragma once

#include "ctrleda/io/Blocks.h"
#include "ctrleda/mcp/Session.h"

#include <QDialog>
#include <QString>

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;

// The folder the user's reusable blocks are kept in, beside the user's library.
QString blocksFolder();
// Asks for a name and keeps the piece as a block. False when nothing was kept.
bool saveBlockAsked(QWidget* parent, const ctrleda::mcp::Session& session, const ctrleda::core::Schematic& piece);

// The blocks there are, to choose one from.
class BlocksDialog : public QDialog {
    Q_OBJECT

public:
    explicit BlocksDialog(QWidget* parent);
    const ctrleda::io::DesignBlock& block() const { return m_block; }
    bool asSheet() const;
    bool layoutWanted() const;

private:
    QListWidget* m_list = nullptr;
    QLineEdit* m_filter = nullptr;
    QLabel* m_about = nullptr;
    QCheckBox* m_asSheet = nullptr;
    QCheckBox* m_layout = nullptr;
    ctrleda::io::DesignBlock m_block;
    void read();
    void show(int row);
};
