#pragma once

#include <QByteArray>
#include <QDialog>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <memory>
#include <vector>

class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QPlainTextEdit;
class QProcess;
class QProgressBar;
class QPushButton;
class QTabWidget;
class QTreeWidget;

namespace ctrleda::mcp {
class Server;
struct Session;
}  // namespace ctrleda::mcp

// Plugins are programs of the user's that work on the open board: a folder with a plugin.json that says
// how to start the program. The program talks to the board over MCP on its standard input and output (one
// JSON-RPC message per line, the same tools as ctrleda-cli mcp), so its edits show at once and can be
// undone. A plugin runs with the rights of the user: it is asked before a plugin runs for the first time.
namespace plugins {

struct Plugin {
    QString id;           // the name of its folder
    QString name;
    QString description;
    QString version;
    QString author;
    QStringList command;  // the program and its arguments; a first word naming a file of the plugin runs that file
    QString worksOn;      // "board", "schematic", or empty for both
    QString needs;        // the oldest version of ctrlEDA it works with; empty when it does not say
    QString folder;       // where it is installed
};

// A plugin of the catalogue: what the list says of it, and the ZIP archive it comes in.
struct Offer {
    Plugin plugin;        // without the command and the folder
    QString licence;
    QUrl homepage;
    QStringList systems;  // "windows", "macos", "linux"; empty for all
    QUrl url;
    qint64 size = 0;
    QString sha256;       // hexadecimal
};

// The folder plugins are installed in; the environment variable CTRLEDA_PLUGINS names another one.
QString folder();
// A plugin from its plugin.json. Empty id and a reason in problem when the file is not a plugin.
Plugin parseManifest(const QByteArray& json, QString* problem = nullptr);
// The plugins installed in a folder, by name. Folders without a sound plugin.json are left out.
std::vector<Plugin> installed(const QString& pluginsFolder);
// Copies the plugin in `source` (a folder with plugin.json) into the plugins folder, replacing an older
// copy of the same plugin. Returns the plugin installed; empty id and a reason in problem otherwise.
Plugin install(const QString& source, const QString& pluginsFolder, QString* problem = nullptr);
// The same for a ZIP archive that holds the plugin, straight or in one folder. Nothing is written outside the plugin's
// folder, whatever the names in the archive say. With `promised`, the plugin must be that one of the catalogue.
Plugin installZip(const QByteArray& archive, const QString& pluginsFolder, QString* problem = nullptr, const Plugin* promised = nullptr);
// Where the catalogue is read from; the environment variable CTRLEDA_PLUGIN_INDEX names another list (address or file).
QUrl catalogueAddress();
// The plugins of a list. Entries without a sound id, version, address (https, or beside a list on the disk) or checksum
// are left out. The addresses may be relative to that of the list. A broken list gives none and says why in problem.
std::vector<Offer> parseCatalogue(const QByteArray& json, const QUrl& from, QString* problem = nullptr);
// Whether the bytes are the archive the list promises.
bool matches(const Offer& offer, const QByteArray& bytes);
// Why the plugin does not work here: made for another system, or for a newer ctrlEDA. Empty when it does.
QString unfit(const Offer& offer);
bool newEnough(const Plugin& plugin);
// Takes an installed plugin away. Only a folder with a plugin.json of that id is removed.
bool remove(const QString& pluginsFolder, const QString& id);
// The program and the arguments to start, with a first word naming a file of the plugin made absolute.
QStringList commandLine(const Plugin& plugin);
// What the plugin is trusted as: its id, version and a checksum of its plugin.json. A plugin whose
// manifest changed is asked about again.
QString fingerprint(const Plugin& plugin);

// Runs one plugin and serves the board to it until it ends.
class Runner : public QObject {
    Q_OBJECT
public:
    Runner(ctrleda::mcp::Session& session, QObject* parent = nullptr);
    ~Runner() override;
    // Starts the plugin. False, with the reason in log(), when it cannot be started.
    bool start(const Plugin& plugin);
    bool running() const;
    void stop();
    // Everything the plugin wrote on its error output, and what went wrong.
    QString log() const { return m_log; }
    int requests() const { return m_requests; }

signals:
    void finished(int exitCode, bool crashed);
    void logged(const QString& text);

private:
    void readOutput();
    void note(const QString& text);

    ctrleda::mcp::Session& m_session;
    std::unique_ptr<ctrleda::mcp::Server> m_server;
    QProcess* m_process = nullptr;
    QByteArray m_pending;
    QString m_log;
    int m_requests = 0;
};

}  // namespace plugins

class PluginsDialog : public QDialog {
    Q_OBJECT
public:
    PluginsDialog(ctrleda::mcp::Session& session, const QString& pluginsFolder, QWidget* parent = nullptr);
    ~PluginsDialog() override;
    int pluginCount() const { return static_cast<int>(m_plugins.size()); }
    // Installs the plugin in a folder; false with the reason shown when it is not one.
    bool installFrom(const QString& source);
    // Installs the plugin in a ZIP archive.
    bool installFromZip(const QString& path);
    void removePlugin(int index);
    // The catalogue on the net: read when its tab is opened first.
    void openCatalogue();
    int offerCount() const { return static_cast<int>(m_offers.size()); }
    // Fetches a plugin of the catalogue and installs it.
    void fetch(int offer);
    bool fetching() const { return m_reply != nullptr; }
    QString catalogueMessage() const;
    // Runs a plugin; with `trusted` false the user is asked first unless this version was allowed before.
    void run(int index, bool trusted = false);
    bool busy() const;
    QString log() const;
    // True when a plugin was installed or removed: the menu of plugins wants building again.
    bool changed() const { return m_changed; }

signals:
    // A plugin is about to start; worksOn as in plugins::Plugin.
    void aboutToRun(const QString& worksOn);

private:
    void fill();
    void fillOffers();
    void showOffer();
    int chosen() const;
    int chosenOffer() const;
    bool took(const plugins::Plugin& done, const QString& problem);
    QString installedVersion(const QString& id) const;
    void cancelFetch();

    QString m_folder;
    std::vector<plugins::Plugin> m_plugins;
    std::vector<plugins::Offer> m_offers;
    QTabWidget* m_tabs;
    QTreeWidget* m_list;
    QTreeWidget* m_catalogue;
    QLabel* m_offerAbout;
    QLabel* m_message;
    QProgressBar* m_progress;
    QPushButton* m_fetch;
    QNetworkAccessManager* m_net;
    QNetworkReply* m_reply = nullptr;
    bool m_read = false;   // the catalogue was read
    QLabel* m_about;
    QPlainTextEdit* m_output;
    QPushButton* m_run;
    QPushButton* m_stop;
    QPushButton* m_remove;
    plugins::Runner* m_runner;
    bool m_changed = false;
};
