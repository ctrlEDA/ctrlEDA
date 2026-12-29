#include "PartSources.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSqlDatabase>
#include <QSqlDriver>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTableWidget>
#include <QThread>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>

#include "Findings.h"
#include "LibraryEditor.h"
#include "Settings.h"

#include "ctrleda/io/BoardFile.h"
#include "ctrleda/mcp/Session.h"

using namespace ctrleda;
using io::PartSource;

namespace {

// A connection to a database, for as long as it lives and in the thread that made it.
class Connection {
public:
    Connection(const PartSource& given, const QString& folder) : m_name(QUuid::createUuid().toString()) {
        const PartSource source = io::atHome(given, folder.toStdString());
        const bool file = source.kind == PartSource::Kind::Sqlite;
        const QString driver = file ? QStringLiteral("QSQLITE") : QStringLiteral("QODBC");
        if (!QSqlDatabase::isDriverAvailable(driver)) {
            m_error = file ? PartSourcesDialog::tr("Databases of SQLite cannot be read here: the driver of Qt for them is missing (on Debian and Ubuntu the package libqt6sql6-sqlite).")
                           : PartSourcesDialog::tr("Databases cannot be reached over ODBC here: the driver of Qt for it is missing (on Debian and Ubuntu the package libqt6sql6-odbc).");
            return;
        }
        QSqlDatabase database = QSqlDatabase::addDatabase(driver, m_name);
        const auto of = [](const std::string& text) { return QString::fromStdString(text); };
        if (file) {
            QString path = of(source.path);
            if (QDir::isRelativePath(path)) path = QDir(folder).filePath(path);
            // A name with a typing mistake must not become a new, empty database.
            if (!QFileInfo(path).isFile()) {
                m_error = PartSourcesDialog::tr("There is no file %1").arg(QDir::toNativeSeparators(path));
                return;
            }
            database.setDatabaseName(path);
            database.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        } else {
            QString name = of(!source.connection.empty() ? source.connection : source.dsn);
            if (source.kind == PartSource::Kind::Access) {
                QString path = of(source.path);
                if (QDir::isRelativePath(path)) path = QDir(folder).filePath(path);
                name = QStringLiteral("Driver={Microsoft Access Driver (*.mdb, *.accdb)};ReadOnly=1;DBQ=%1").arg(QDir::toNativeSeparators(path));
            }
            database.setDatabaseName(name);
            database.setConnectOptions(QStringLiteral("SQL_ATTR_ACCESS_MODE=SQL_MODE_READ_ONLY;SQL_ATTR_LOGIN_TIMEOUT=%1").arg(source.timeout));
            database.setUserName(of(source.user)), database.setPassword(of(source.password));
        }
        if (!database.open()) m_error = database.lastError().text();
    }
    ~Connection() {
        if (QSqlDatabase::contains(m_name)) {
            QSqlDatabase::database(m_name, false).close();
            QSqlDatabase::removeDatabase(m_name);
        }
    }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    QSqlDatabase database() const { return QSqlDatabase::database(m_name, false); }
    const QString& error() const { return m_error; }

private:
    QString m_name, m_error;
};

sources::Fetched fromDatabase(const PartSource& source, const QString& folder, const std::function<void(const QString&)>& progress, const std::atomic<bool>* stop) {
    sources::Fetched made;
    const Connection connection(source, folder);
    if (!connection.error().isEmpty()) {
        made.error = connection.error();
        return made;
    }
    for (const PartSource::Table& table : source.tables) {
        const QSqlDatabase database = connection.database();
        QSqlQuery query(database);
        query.setForwardOnly(true);
        if (!query.exec(QStringLiteral("SELECT * FROM ") + database.driver()->escapeIdentifier(QString::fromStdString(table.table), QSqlDriver::TableName))) {
            made.error = PartSourcesDialog::tr("The table %1 cannot be read: %2").arg(QString::fromStdString(table.table), query.lastError().text());
            return made;
        }
        const QSqlRecord record = query.record();
        if (record.indexOf(QString::fromStdString(table.key)) < 0) {
            made.error = PartSourcesDialog::tr("The table %1 has no column %2").arg(QString::fromStdString(table.table), QString::fromStdString(table.key));
            return made;
        }
        while (query.next()) {
            if (stop && *stop) return made;
            std::map<std::string, std::string> row;
            for (int i = 0; i < record.count(); ++i) if (!query.isNull(i)) row[record.fieldName(i).toStdString()] = query.value(i).toString().toStdString(); else row[record.fieldName(i).toStdString()];
            made.parts.push_back(io::partOfRow(table, row));
            if (progress && made.parts.size() % 1000 == 0) progress(PartSourcesDialog::tr("%1 parts...").arg(made.parts.size()));
        }
    }
    return made;
}

sources::Fetched fromServer(const PartSource& source, const std::function<void(const QString&)>& progress, const std::atomic<bool>* stop) {
    sources::Fetched made;
    QNetworkAccessManager net;
    QEventLoop loop;
    // Asks for several things at once; `take` gets the answer to each. False when one did not come.
    const auto ask = [&](const std::vector<std::string>& what, const std::function<void(std::size_t, const std::string&)>& take) {
        std::size_t next = 0;
        int open = 0;
        std::function<void()> more = [&] {
            while (open < 8 && next < what.size() && made.error.isEmpty() && !(stop && *stop)) {
                const std::size_t which = next++;
                QNetworkRequest request(QUrl(QString::fromStdString(io::sourceAddress(source, what[which]))));
                request.setRawHeader("Accept", "application/json");
                if (!source.token.empty()) request.setRawHeader("Authorization", "Token " + QByteArray::fromStdString(source.token));
                // The token must not follow to another server.
                request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
                request.setTransferTimeout(30000);
                QNetworkReply* reply = net.get(request);
                ++open;
                QObject::connect(reply, &QNetworkReply::finished, &loop, [&, reply, which] {
                    --open;
                    reply->deleteLater();
                    if (reply->error() != QNetworkReply::NoError) {
                        if (made.error.isEmpty()) made.error = PartSourcesDialog::tr("The server did not answer for %1: %2").arg(reply->url().toString(QUrl::RemoveUserInfo), reply->errorString());
                    } else if (made.error.isEmpty()) {
                        try {
                            take(which, reply->readAll().toStdString());
                        } catch (const std::exception& error) {
                            made.error = findings::inLanguage(error.what());
                        }
                    }
                    more();
                    if (!open) loop.quit();
                });
            }
        };
        more();
        if (open) loop.exec();
        return made.error.isEmpty() && !(stop && *stop);
    };
    std::vector<io::SourceGroup> groups;
    if (!ask({"categories.json"}, [&](std::size_t, const std::string& text) { groups = io::groupsOf(text); })) return made;
    std::vector<std::string> what;
    const auto part = [](const std::string& id) { return QUrl::toPercentEncoding(QString::fromStdString(id)).toStdString() + ".json"; };
    for (const io::SourceGroup& group : groups) what.push_back("parts/category/" + part(group.id));
    std::vector<std::vector<io::SourcePart>> lists(groups.size());
    std::vector<std::vector<bool>> complete(groups.size());
    if (!ask(what, [&](std::size_t i, const std::string& text) { lists[i] = io::partsOfGroup(text, groups[i].name, &complete[i]); })) return made;
    // Those the lists did not tell everything about are asked for one by one.
    what.clear();
    std::vector<std::size_t> missing;
    for (std::size_t i = 0; i < lists.size(); ++i) {
        for (std::size_t k = 0; k < lists[i].size(); ++k) {
            if (!complete[i][k]) missing.push_back(made.parts.size()), what.push_back("parts/" + part(lists[i][k].id));
            made.parts.push_back(std::move(lists[i][k]));
        }
    }
    std::size_t came = 0;
    ask(what, [&](std::size_t i, const std::string& text) {
        io::SourcePart& one = made.parts[missing[i]];
        const std::string name = one.name;
        one = io::partOfAnswer(text, one.group);
        if (one.name == one.id) one.name = name;   // only the list had it
        if (progress && ++came % 100 == 0) progress(PartSourcesDialog::tr("%1 of %2 parts...").arg(came).arg(what.size()));
    });
    return made;
}

PartSource sourceIn(const QString& file) { return io::readPartSource(io::readTextFile(file.toStdString())); }

}  // namespace

namespace sources {

Fetched fetch(const PartSource& source, const QString& folder, const std::function<void(const QString&)>& progress, const std::atomic<bool>* stop) {
    return source.kind == PartSource::Kind::Web ? fromServer(source, progress, stop) : fromDatabase(source, folder, progress, stop);
}

QStringList tablesOf(const PartSource& source, const QString& folder, QString* error) {
    const Connection connection(source, folder);
    if (error) *error = connection.error();
    if (!connection.error().isEmpty()) return {};
    QStringList tables = connection.database().tables(QSql::Tables) + connection.database().tables(QSql::Views);
    tables.sort(Qt::CaseInsensitive);
    return tables;
}

QStringList columnsOf(const PartSource& source, const QString& folder, const QString& table, QString* error) {
    const Connection connection(source, folder);
    if (error) *error = connection.error();
    if (!connection.error().isEmpty()) return {};
    const QSqlRecord record = connection.database().record(table);
    QStringList columns;
    for (int i = 0; i < record.count(); ++i) columns << record.fieldName(i);
    return columns;
}

QString libraryFile(const QString& sourceFile) {
    return QFileInfo(LibraryEditor::ownLibraryPath()).absolutePath() + QStringLiteral("/sources/") + QFileInfo(sourceFile).completeBaseName() + QStringLiteral(".ctrllib");
}

std::map<std::string, core::SymbolDef> symbolsFor(const mcp::Session& session, const QString& sourceFile) {
    const std::string own = QFileInfo(libraryFile(sourceFile)).completeBaseName().toStdString();
    std::map<std::string, core::SymbolDef> symbols = session.symbols;
    for (const auto& [name, library] : session.symbolLibrary) if (library == own) symbols.erase(name);
    return symbols;
}

QStringList refresh(const QString& sourceFile, const std::map<std::string, core::SymbolDef>& symbols, bool* good, const std::function<void(const QString&)>& progress, const std::atomic<bool>* stop) {
    if (good) *good = false;
    const QString name = QFileInfo(sourceFile).completeBaseName();
    try {
        const PartSource source = sourceIn(sourceFile);
        const Fetched fetched = fetch(source, QFileInfo(sourceFile).absolutePath(), progress, stop);
        if (!fetched.error.isEmpty()) return {PartSourcesDialog::tr("%1: %2 The parts fetched before stay.").arg(name, fetched.error)};
        if (stop && *stop) return {PartSourcesDialog::tr("%1: stopped").arg(name)};
        std::vector<std::string> notes;
        const std::vector<core::SymbolDef> parts = io::partsForLibrary(fetched.parts, symbols, &notes);
        const QString file = libraryFile(sourceFile);
        QDir().mkpath(QFileInfo(file).absolutePath());
        // Whole or not at all: the libraries may be read meanwhile.
        QSaveFile out(file);
        const std::string text = io::writeLibrary({}, parts, false);
        if (!out.open(QIODevice::WriteOnly) || out.write(text.data(), static_cast<qint64>(text.size())) != static_cast<qint64>(text.size()) || !out.commit()) {
            return {PartSourcesDialog::tr("%1: the file %2 cannot be written").arg(name, QDir::toNativeSeparators(file))};
        }
        if (good) *good = true;
        QStringList lines{PartSourcesDialog::tr("%1: %2 parts").arg(name).arg(parts.size())};
        for (const std::string& note : notes) lines << QStringLiteral("  ") + findings::inLanguage(note);
        return lines;
    } catch (const std::exception& error) {
        return {PartSourcesDialog::tr("%1: %2").arg(name, findings::inLanguage(error.what()))};
    }
}

}  // namespace sources

// ---- one source ---------------------------------------------------------------------

PartSourceDialog::PartSourceDialog(PartSource source, QString folder, QWidget* parent) : QDialog(parent), m_source(std::move(source)), m_folder(std::move(folder)) {
    setObjectName(QStringLiteral("partSource"));
    setWindowTitle(tr("Source of Parts"));
    resize(680, 700);
    auto* outer = new QVBoxLayout(this);
    m_form = new QFormLayout;
    outer->addLayout(m_form);
    const auto line = [this](const char* name, const std::string& text) {
        auto* made = new QLineEdit(QString::fromStdString(text), this);
        made->setObjectName(QLatin1String(name));
        return made;
    };
    m_name = line("name", m_source.name);
    m_form->addRow(tr("Name"), m_name);
    m_kind = new QComboBox(this);
    m_kind->setObjectName(QStringLiteral("kind"));
    m_kind->addItems({tr("SQLite file"), tr("Database over ODBC"), tr("Access file (Windows)"), tr("Server (HTTP)")});
    m_kind->setCurrentIndex(static_cast<int>(m_source.kind));
    m_form->addRow(tr("Kind"), m_kind);
    m_pathRow = new QWidget(this);
    auto* row = new QHBoxLayout(m_pathRow);
    row->setContentsMargins(0, 0, 0, 0);
    m_path = line("path", m_source.path);
    m_path->setToolTip(tr("${CWD} stands for the folder the source is kept in"));
    auto* browse = new QPushButton(tr("Browse..."), m_pathRow);
    row->addWidget(m_path, 1), row->addWidget(browse);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Database"), m_folder, tr("Databases (*.sqlite *.sqlite3 *.db *.mdb *.accdb);;All files (*)"));
        if (!path.isEmpty()) m_path->setText(path);
    });
    m_form->addRow(tr("File"), m_pathRow);
    m_dsn = line("dsn", m_source.dsn), m_connection = line("connection", m_source.connection), m_user = line("user", m_source.user), m_password = line("password", m_source.password);
    m_connection->setPlaceholderText(QStringLiteral("Driver={PostgreSQL Unicode};Server=db;Database=parts"));
    m_form->addRow(tr("Data source (DSN)"), m_dsn);
    m_form->addRow(tr("or connection string"), m_connection);
    m_form->addRow(tr("User"), m_user);
    m_form->addRow(tr("Password"), m_password);
    m_url = line("url", m_source.url), m_token = line("token", m_source.token);
    m_url->setPlaceholderText(QStringLiteral("https://parts.example.com/kicad-api"));
    m_form->addRow(tr("Address"), m_url);
    m_form->addRow(tr("Token"), m_token);
    for (QLineEdit* secret : {m_password, m_token}) {
        secret->setEchoMode(QLineEdit::Password);
        secret->setToolTip(tr("It is kept in the file of the source as it is, readable by everyone who has the file"));
    }

    m_tablesPart = new QWidget(this);
    auto* part = new QVBoxLayout(m_tablesPart);
    part->setContentsMargins(0, 0, 0, 0);
    outer->addWidget(m_tablesPart, 1);
    row = new QHBoxLayout;
    part->addLayout(row);
    m_tables = new QComboBox(m_tablesPart);
    m_tables->setObjectName(QStringLiteral("tables"));
    auto* more = new QPushButton(tr("Add a Table"), m_tablesPart);
    more->setObjectName(QStringLiteral("addTable"));
    auto* less = new QPushButton(tr("Remove"), m_tablesPart);
    row->addWidget(new QLabel(tr("Table"), m_tablesPart)), row->addWidget(m_tables, 1), row->addWidget(more), row->addWidget(less);
    auto* form = new QFormLayout;
    part->addLayout(form);
    const std::pair<const char*, QString> places[] = {{"table", tr("Table in the database")}, {"key", tr("Name of the part")}, {"symbols", tr("Symbol")}, {"footprints", tr("Footprint")},
                                                      {"description", tr("Description")}, {"keywords", tr("Keywords")}, {"pins", tr("Pins and pads")}};
    for (int i = 0; i < 7; ++i) {
        m_places[i] = new QComboBox(m_tablesPart);
        m_places[i]->setObjectName(QLatin1String(places[i].first));
        m_places[i]->setEditable(true);
        m_places[i]->setInsertPolicy(QComboBox::NoInsert);
        form->addRow(places[i].second, m_places[i]);
    }
    m_columns = new QTableWidget(0, 2, m_tablesPart);
    m_columns->setObjectName(QStringLiteral("columns"));
    m_columns->setHorizontalHeaderLabels({tr("Column"), tr("Field of the part")});
    m_columns->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_columns->verticalHeader()->hide();
    part->addWidget(m_columns, 1);
    row = new QHBoxLayout;
    part->addLayout(row);
    auto* moreColumns = new QPushButton(tr("Add a Column"), m_tablesPart);
    auto* allColumns = new QPushButton(tr("All Other Columns"), m_tablesPart);
    allColumns->setObjectName(QStringLiteral("allColumns"));
    allColumns->setToolTip(tr("Every column of the table not used yet becomes a field of its name"));
    auto* lessColumns = new QPushButton(tr("Remove"), m_tablesPart);
    for (QPushButton* button : {moreColumns, allColumns, lessColumns}) row->addWidget(button);
    row->addStretch(1);

    m_message = new QLabel(this);
    m_message->setObjectName(QStringLiteral("message"));
    m_message->setWordWrap(true);
    outer->addWidget(m_message);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    auto* attempt = buttons->addButton(tr("Try It"), QDialogButtonBox::ActionRole);
    attempt->setObjectName(QStringLiteral("tryIt"));
    outer->addWidget(buttons);
    for (QPushButton* button : findChildren<QPushButton*>()) button->setAutoDefault(false);
    connect(attempt, &QPushButton::clicked, this, [this] { tryIt(); });
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        const PartSource made = this->source();
        const bool web = made.kind == PartSource::Kind::Web;
        QString missing;
        if (made.name.empty()) missing = tr("The source needs a name.");
        else if (web && !QUrl(QString::fromStdString(made.url)).isValid()) missing = tr("The address is not one.");
        else if (web && made.url.empty()) missing = tr("The address of the server is missing.");
        else if (!web && made.tables.empty()) missing = tr("There is no table yet.");
        for (const PartSource::Table& table : made.tables) if (!web && (table.table.empty() || table.key.empty() || table.symbols.empty())) missing = tr("Table %1: the table, the column with the names of the parts and the one with their symbols are needed.").arg(QString::fromStdString(table.name));
        m_message->setText(missing);
        if (missing.isEmpty()) accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_kind, &QComboBox::currentIndexChanged, this, [this] { showKind(); });
    connect(m_tables, &QComboBox::activated, this, [this](int index) { keepTable(), showTable(index); });
    connect(more, &QPushButton::clicked, this, [this] {
        keepTable();
        m_source.tables.push_back({});
        m_tables->addItem(tr("New"));
        showTable(static_cast<int>(m_source.tables.size()) - 1);
    });
    connect(less, &QPushButton::clicked, this, [this] {
        if (m_shown < 0) return;
        m_source.tables.erase(m_source.tables.begin() + m_shown);
        m_tables->removeItem(m_shown);
        const int next = std::min(m_shown, static_cast<int>(m_source.tables.size()) - 1);
        m_shown = -1;
        showTable(next);
    });
    connect(m_places[0], &QComboBox::activated, this, [this] { readColumns(); });
    const auto columnRow = [this](const QString& column, const QString& field) {
        const int at = m_columns->rowCount();
        m_columns->insertRow(at);
        m_columns->setItem(at, 0, new QTableWidgetItem(column)), m_columns->setItem(at, 1, new QTableWidgetItem(field));
    };
    connect(moreColumns, &QPushButton::clicked, this, [columnRow] { columnRow({}, {}); });
    connect(lessColumns, &QPushButton::clicked, this, [this] { if (m_columns->currentRow() >= 0) m_columns->removeRow(m_columns->currentRow()); });
    connect(allColumns, &QPushButton::clicked, this, [this, columnRow] {
        if (m_places[1]->count() == 0) readColumns();
        QStringList used;
        for (int i = 1; i < 7; ++i) used << m_places[i]->currentText();
        for (int i = 0; i < m_columns->rowCount(); ++i) used << m_columns->item(i, 0)->text();
        for (int i = 0; i < m_places[1]->count(); ++i) if (const QString column = m_places[1]->itemText(i); !column.isEmpty() && !used.contains(column)) columnRow(column, column);
    });
    for (const PartSource::Table& table : m_source.tables) m_tables->addItem(QString::fromStdString(table.name.empty() ? table.table : table.name));
    showTable(m_source.tables.empty() ? -1 : 0);
    showKind();
}

void PartSourceDialog::showKind() {
    const auto kind = static_cast<PartSource::Kind>(m_kind->currentIndex());
    const bool file = kind == PartSource::Kind::Sqlite || kind == PartSource::Kind::Access, odbc = kind == PartSource::Kind::Odbc, web = kind == PartSource::Kind::Web;
    m_form->setRowVisible(m_pathRow, file);
    for (QWidget* one : {m_dsn, m_connection, m_user, m_password}) m_form->setRowVisible(one, odbc);
    for (QWidget* one : {m_url, m_token}) m_form->setRowVisible(one, web);
    m_tablesPart->setVisible(!web);
}

void PartSourceDialog::keepTable() {
    if (m_shown < 0 || m_shown >= static_cast<int>(m_source.tables.size())) return;
    PartSource::Table& table = m_source.tables[static_cast<std::size_t>(m_shown)];
    std::string* const places[] = {&table.table, &table.key, &table.symbols, &table.footprints, &table.description, &table.keywords, &table.pins};
    const std::string before = table.table;
    for (int i = 0; i < 7; ++i) *places[i] = m_places[i]->currentText().trimmed().toStdString();
    if (table.name.empty() || table.name == before) table.name = table.table;
    m_tables->setItemText(m_shown, QString::fromStdString(table.name));
    table.columns.clear();
    for (int i = 0; i < m_columns->rowCount(); ++i) {
        const std::string column = m_columns->item(i, 0)->text().trimmed().toStdString(), field = m_columns->item(i, 1)->text().trimmed().toStdString();
        if (!column.empty()) table.columns.push_back({column, field.empty() ? column : field});
    }
}

void PartSourceDialog::showTable(int index) {
    m_shown = index;
    m_tables->setCurrentIndex(index);
    const PartSource::Table table = index >= 0 ? m_source.tables[static_cast<std::size_t>(index)] : PartSource::Table{};
    const std::string* const places[] = {&table.table, &table.key, &table.symbols, &table.footprints, &table.description, &table.keywords, &table.pins};
    for (int i = 0; i < 7; ++i) {
        if (i > 0) m_places[i]->clear();   // the columns of another table
        m_places[i]->setEditText(QString::fromStdString(*places[i]));
        m_places[i]->setEnabled(index >= 0);
    }
    m_columns->setRowCount(0);
    for (const PartSource::Column& column : table.columns) {
        const int at = m_columns->rowCount();
        m_columns->insertRow(at);
        m_columns->setItem(at, 0, new QTableWidgetItem(QString::fromStdString(column.column))), m_columns->setItem(at, 1, new QTableWidgetItem(QString::fromStdString(column.field)));
    }
}

void PartSourceDialog::readColumns() {
    QString error;
    const QStringList columns = sources::columnsOf(source(), m_folder, m_places[0]->currentText(), &error);
    m_message->setText(error);
    if (columns.isEmpty()) return;
    // What is there keeps its choice; what is empty takes a column of a likely name.
    const QStringList likely[7] = {{}, {"part id", "id", "part", "ipn", "part number", "name"}, {"symbols", "symbol"}, {"footprints", "footprint"}, {"description"}, {"keywords", "tags"}, {"pins", "pin map"}};
    for (int i = 1; i < 7; ++i) {
        QString now = m_places[i]->currentText();
        for (const QString& name : likely[i]) if (now.isEmpty()) for (const QString& column : columns) if (column.compare(name, Qt::CaseInsensitive) == 0) now = column;
        m_places[i]->clear();
        m_places[i]->addItem(QString());
        m_places[i]->addItems(columns);
        m_places[i]->setEditText(now);
    }
}

void PartSourceDialog::tryIt() {
    const PartSource made = source();
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString error;
    if (made.kind != PartSource::Kind::Web) {
        const QStringList tables = sources::tablesOf(made, m_folder, &error);
        const QString now = m_places[0]->currentText();
        m_places[0]->clear();
        m_places[0]->addItems(tables);
        m_places[0]->setEditText(now);
        if (error.isEmpty() && m_shown >= 0 && !now.isEmpty()) readColumns();
        if (error.isEmpty() && made.tables.empty()) {
            QApplication::restoreOverrideCursor();
            m_message->setText(tr("It works. Tables: %1").arg(tables.join(QStringLiteral(", "))));
            return;
        }
    }
    if (error.isEmpty()) {
        const sources::Fetched fetched = sources::fetch(made, m_folder);
        error = fetched.error;
        if (error.isEmpty()) m_message->setText(tr("It works: %1 parts.").arg(fetched.parts.size()));
    }
    QApplication::restoreOverrideCursor();
    if (!error.isEmpty()) m_message->setText(error);
}

PartSource PartSourceDialog::source() const {
    const_cast<PartSourceDialog*>(this)->keepTable();
    PartSource made = m_source;
    const auto of = [](const QLineEdit* line) { return line->text().trimmed().toStdString(); };
    made.kind = static_cast<PartSource::Kind>(m_kind->currentIndex());
    made.name = of(m_name), made.path = of(m_path), made.dsn = of(m_dsn), made.connection = of(m_connection), made.user = of(m_user), made.password = m_password->text().toStdString();
    made.url = of(m_url), made.token = of(m_token);
    if (made.kind == PartSource::Kind::Web) made.tables.clear();
    return made;
}

// ---- all of them --------------------------------------------------------------------

PartSourcesDialog::PartSourcesDialog(const mcp::Session& session, QWidget* parent) : QDialog(parent), m_session(session) {
    setObjectName(QStringLiteral("partSources"));
    setWindowTitle(tr("Parts from a Database or a Server"));
    resize(720, 520);
    const Settings settings = Settings::load();
    m_files = settings.partSources;
    auto* layout = new QVBoxLayout(this);
    auto* note = new QLabel(tr("Each part of the source names a symbol of your libraries and gets its footprint, its value and its fields from the source. The parts are kept on this computer too, "
                               "so they are there when the database is not. The files are those of KiCad (.kicad_dbl, .kicad_httplib)."), this);
    note->setWordWrap(true);
    layout->addWidget(note);
    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("sources"));
    layout->addWidget(m_list, 2);
    auto* row = new QHBoxLayout;
    layout->addLayout(row);
    const auto button = [&](const char* name, const QString& text) {
        auto* made = new QPushButton(text, this);
        made->setObjectName(QLatin1String(name));
        made->setAutoDefault(false);
        row->addWidget(made);
        return made;
    };
    auto* fresh = button("newSource", tr("New"));
    auto* kinds = new QMenu(fresh);
    kinds->addAction(tr("Database..."), this, [this] { newSource(PartSource::Kind::Sqlite); });
    kinds->addAction(tr("Server..."), this, [this] { newSource(PartSource::Kind::Web); });
    fresh->setMenu(kinds);
    connect(button("addSource", tr("Add a File...")), &QPushButton::clicked, this, [this] {
        const QString file = QFileDialog::getOpenFileName(this, tr("Source of Parts"), {}, tr("Databases and servers of KiCad (*.kicad_dbl *.kicad_httplib)"));
        if (file.isEmpty()) return;
        try {
            sourceIn(file);
        } catch (const std::exception& error) {
            QMessageBox::warning(this, windowTitle(), findings::inLanguage(error.what()));
            return;
        }
        if (!m_files.contains(file)) m_files << file;
        show_();
        refreshAll({file});
    });
    connect(button("editSource", tr("Edit...")), &QPushButton::clicked, this, [this] { if (!chosen().isEmpty()) edit(chosen()); });
    connect(button("removeSource", tr("Remove")), &QPushButton::clicked, this, [this] {
        const QString file = chosen();
        if (file.isEmpty() || busy()) return;
        m_files.removeAll(file);   // the file itself stays where it is
        if (QFile::remove(sources::libraryFile(file))) m_changed = true;
        show_();
    });
    row->addStretch(1);
    m_refresh = button("refresh", tr("Fetch the Parts"));
    connect(m_refresh, &QPushButton::clicked, this, [this] {
        if (busy()) m_stop = true; else refreshAll(m_files);
    });
    m_atStart = new QCheckBox(tr("Fetch them each time the program starts"), this);
    m_atStart->setObjectName(QStringLiteral("atStart"));
    m_atStart->setChecked(settings.partSourcesAtStart);
    layout->addWidget(m_atStart);
    m_log = new QPlainTextEdit(this);
    m_log->setObjectName(QStringLiteral("log"));
    m_log->setReadOnly(true);
    layout->addWidget(m_log, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    connect(this, &QDialog::finished, this, [this] {
        m_stop = true;
        if (m_thread) m_thread->wait();
        Settings settings = Settings::load();
        settings.partSources = m_files, settings.partSourcesAtStart = m_atStart->isChecked();
        settings.save();
    });
    show_();
}

PartSourcesDialog::~PartSourcesDialog() {
    m_stop = true;
    if (m_thread) m_thread->wait(), delete m_thread;
}

void PartSourcesDialog::show_() {
    const QString before = chosen();
    m_list->clear();
    for (const QString& file : m_files) {
        QString name = QFileInfo(file).completeBaseName(), state;
        try {
            if (const std::string said = sourceIn(file).name; !said.empty()) name = QString::fromStdString(said);
        } catch (const std::exception&) {
            state = QStringLiteral("  - ") + tr("the file cannot be read");
        }
        auto* item = new QListWidgetItem(name + QStringLiteral("   ") + QDir::toNativeSeparators(file) + state, m_list);
        item->setData(Qt::UserRole, file);
        if (file == before) m_list->setCurrentItem(item);
    }
    if (m_list->currentRow() < 0 && m_list->count()) m_list->setCurrentRow(0);
}

QString PartSourcesDialog::chosen() const { return m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QString(); }

void PartSourcesDialog::newSource(PartSource::Kind kind) {
    PartSource source;
    source.kind = kind;
    PartSourceDialog dialog(source, QDir::homePath(), this);
    if (dialog.exec() != QDialog::Accepted) return;
    source = dialog.source();
    const bool web = source.kind == PartSource::Kind::Web;
    QString file = QFileDialog::getSaveFileName(this, tr("Keep the Source in a File"), QDir::home().filePath(QString::fromStdString(source.name)) + (web ? QStringLiteral(".kicad_httplib") : QStringLiteral(".kicad_dbl")),
                                                web ? tr("Servers (*.kicad_httplib)") : tr("Databases (*.kicad_dbl)"));
    if (file.isEmpty()) return;
    if (QFileInfo(file).suffix().isEmpty()) file += web ? QStringLiteral(".kicad_httplib") : QStringLiteral(".kicad_dbl");
    try {
        io::writeTextFile(file.toStdString(), io::writePartSource(source));
    } catch (const std::exception& error) {
        QMessageBox::warning(this, windowTitle(), findings::inLanguage(error.what()));
        return;
    }
    if (!m_files.contains(file)) m_files << file;
    show_();
    refreshAll({file});
}

void PartSourcesDialog::edit(const QString& file) {
    try {
        PartSourceDialog dialog(sourceIn(file), QFileInfo(file).absolutePath(), this);
        if (dialog.exec() != QDialog::Accepted) return;
        io::writeTextFile(file.toStdString(), io::writePartSource(dialog.source()));
    } catch (const std::exception& error) {
        QMessageBox::warning(this, windowTitle(), findings::inLanguage(error.what()));
        return;
    }
    show_();
    refreshAll({file});
}

void PartSourcesDialog::refreshAll(const QStringList& files) {
    if (busy() || files.isEmpty()) return;
    m_stop = false;
    m_refresh->setText(tr("Stop"));
    // The thread works on copies: the session may be worked on meanwhile.
    std::vector<std::pair<QString, std::map<std::string, core::SymbolDef>>> work;
    for (const QString& file : files) work.emplace_back(file, sources::symbolsFor(m_session, file));
    m_thread = QThread::create([this, work = std::move(work)] {
        const auto say = [this](const QString& line) { QMetaObject::invokeMethod(this, [this, line] { m_log->appendPlainText(line); }, Qt::QueuedConnection); };
        for (const auto& [file, symbols] : work) {
            bool good = false;
            const QStringList lines = sources::refresh(file, symbols, &good, say, &m_stop);
            say(lines.join(QLatin1Char('\n')));
            if (good) m_changed = true;
        }
    });
    connect(m_thread, &QThread::finished, this, [this] {
        m_thread->deleteLater();
        m_thread = nullptr;
        m_refresh->setText(tr("Fetch the Parts"));
    });
    m_thread->start();
}
