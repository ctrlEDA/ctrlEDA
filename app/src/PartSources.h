#pragma once

#include <QDialog>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "ctrleda/core/Schematic.h"
#include "ctrleda/io/PartSource.h"

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QThread;

namespace ctrleda::mcp { struct Session; }

// Parts from a database or a server (io::PartSource): fetched, made into parts of the library with the symbols there
// are, and kept as a library file of their own, so that they are there without the database too.
namespace sources {

struct Fetched {
    std::vector<ctrleda::io::SourcePart> parts;
    QString error;   // empty when all came
};
// Waits for the answer; meant for a thread of its own. `folder`: where the file of the source lies.
Fetched fetch(const ctrleda::io::PartSource& source, const QString& folder, const std::function<void(const QString&)>& progress = {}, const std::atomic<bool>* stop = nullptr);
// The tables and views of a database, and the columns of one.
QStringList tablesOf(const ctrleda::io::PartSource& source, const QString& folder, QString* error);
QStringList columnsOf(const ctrleda::io::PartSource& source, const QString& folder, const QString& table, QString* error);

// The library file the parts of a source are kept in.
QString libraryFile(const QString& sourceFile);
// The symbols the parts of a source may be made of: all but those that came from it before.
std::map<std::string, ctrleda::core::SymbolDef> symbolsFor(const ctrleda::mcp::Session& session, const QString& sourceFile);
// Fetches the parts and writes the library file. Returns what came of it, in words; `good` when the file was written.
QStringList refresh(const QString& sourceFile, const std::map<std::string, ctrleda::core::SymbolDef>& symbols, bool* good, const std::function<void(const QString&)>& progress = {}, const std::atomic<bool>* stop = nullptr);

}  // namespace sources

// One source: where it is, and which column says what.
class PartSourceDialog : public QDialog {
    Q_OBJECT
public:
    PartSourceDialog(ctrleda::io::PartSource source, QString folder, QWidget* parent = nullptr);
    ctrleda::io::PartSource source() const;

private:
    void showKind();
    void showTable(int index);
    void keepTable();
    void readColumns();
    void tryIt();

    ctrleda::io::PartSource m_source;
    QString m_folder;
    QFormLayout* m_form = nullptr;
    QLineEdit *m_name, *m_path, *m_dsn, *m_connection, *m_user, *m_password, *m_url, *m_token;
    QComboBox* m_kind = nullptr;
    QWidget* m_pathRow = nullptr;
    QWidget* m_tablesPart = nullptr;
    QComboBox* m_tables = nullptr;
    int m_shown = -1;
    QComboBox* m_places[7] = {};   // table, key, symbols, footprints, description, keywords, pins
    QTableWidget* m_columns = nullptr;
    QLabel* m_message = nullptr;
};

// The sources there are.
class PartSourcesDialog : public QDialog {
    Q_OBJECT
public:
    PartSourcesDialog(const ctrleda::mcp::Session& session, QWidget* parent = nullptr);
    ~PartSourcesDialog() override;
    // True when parts came or a source went: the libraries want reading again.
    bool changed() const { return m_changed; }
    bool busy() const { return m_thread != nullptr; }
    void refreshAll(const QStringList& files);

private:
    void show_();
    void newSource(ctrleda::io::PartSource::Kind kind);
    void edit(const QString& file);
    QString chosen() const;

    const ctrleda::mcp::Session& m_session;
    QStringList m_files;
    QListWidget* m_list = nullptr;
    QPlainTextEdit* m_log = nullptr;
    QCheckBox* m_atStart = nullptr;
    QPushButton* m_refresh = nullptr;
    QThread* m_thread = nullptr;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_changed{false};
};
