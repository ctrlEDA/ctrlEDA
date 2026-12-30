#include "Plugins.h"

#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QVersionNumber>
#include <algorithm>
#include <array>
#include <map>

#include "ctrleda/io/Outputs.h"
#include "ctrleda/mcp/Server.h"
#include "ctrleda/mcp/Session.h"

namespace plugins {

namespace {

// A name that stays inside its folder.
bool plainId(const QString& id) {
    static const QRegularExpression allowed(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$"));
    return allowed.match(id).hasMatch() && !id.contains(QStringLiteral(".."));
}

QByteArray readAll(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool copyFolder(const QString& from, const QString& to) {
    if (!QDir().mkpath(to)) return false;
    QDirIterator it(from, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo info = it.fileInfo();
        if (info.isSymLink()) continue;  // nothing from outside the plugin's own folder
        const QString target = to + QLatin1Char('/') + QDir(from).relativeFilePath(path);
        if (info.isDir()) {
            if (!QDir().mkpath(target)) return false;
        } else if (!QFile::copy(path, target)) {
            return false;
        } else {
            QFile::setPermissions(target, info.permissions());
        }
    }
    return true;
}

constexpr qint64 kLargestArchive = 256 * 1024 * 1024;

QString pageWord(const QJsonObject& object) {
    const QString word = object.value(QStringLiteral("works_on")).toString();
    return word == QLatin1String("board") || word == QLatin1String("schematic") ? word : QString();
}

// Whether a name in an archive stays inside the folder it is unpacked into, on every system.
bool staysInside(const QString& name) {
    if (name.isEmpty() || name.startsWith(QLatin1Char('/')) || name.contains(QLatin1Char(':')) || name.contains(QLatin1Char('\\'))) return false;
    for (const QChar sign : name) if (sign.unicode() < 32) return false;
    const QStringList steps = name.split(QLatin1Char('/'));
    return std::none_of(steps.begin(), steps.end(), [](const QString& step) { return step.isEmpty() || step == QLatin1String(".") || step == QLatin1String(".."); });
}

// An archive does not say reliably which files are programs: those that begin like one are.
bool looksRunnable(const std::string& bytes) {
    static const std::array<std::string, 6> beginnings = {std::string("#!"), std::string("\x7f" "ELF"), std::string("\xcf\xfa\xed\xfe"), std::string("\xce\xfa\xed\xfe"),
                                                          std::string("\xca\xfe\xba\xbe"), std::string("\xfe\xed\xfa\xcf")};
    return std::any_of(beginnings.begin(), beginnings.end(), [&](const std::string& begin) { return bytes.rfind(begin, 0) == 0; });
}

}  // namespace

QString folder() {
    if (qEnvironmentVariableIsSet("CTRLEDA_PLUGINS")) return qEnvironmentVariable("CTRLEDA_PLUGINS");
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/plugins");
}

Plugin parseManifest(const QByteArray& json, QString* problem) {
    Plugin plugin;
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    const auto fail = [&](const QString& why) {
        if (problem) *problem = why;
        return Plugin{};
    };
    if (!document.isObject()) return fail(QObject::tr("plugin.json is not JSON: %1").arg(error.errorString()));
    const QJsonObject object = document.object();
    plugin.id = object.value(QStringLiteral("id")).toString();
    if (!plainId(plugin.id)) return fail(QObject::tr("The plugin needs an id of letters, digits, dots, dashes and underscores."));
    plugin.name = object.value(QStringLiteral("name")).toString(plugin.id);
    plugin.description = object.value(QStringLiteral("description")).toString();
    plugin.version = object.value(QStringLiteral("version")).toString();
    plugin.author = object.value(QStringLiteral("author")).toString();
    plugin.worksOn = pageWord(object);
    plugin.needs = object.value(QStringLiteral("needs")).toString();
    const QJsonValue command = object.value(QStringLiteral("command"));
    if (command.isString()) {
        plugin.command = QProcess::splitCommand(command.toString());
    } else {
        for (const QJsonValue& word : command.toArray()) {
            if (!word.isString()) return fail(QObject::tr("Every word of the command must be text."));
            plugin.command.push_back(word.toString());
        }
    }
    // The command for this system, when the plugin gives one: "command_windows", "command_macos", "command_linux".
#if defined(Q_OS_WIN)
    const QJsonValue own = object.value(QStringLiteral("command_windows"));
#elif defined(Q_OS_MACOS)
    const QJsonValue own = object.value(QStringLiteral("command_macos"));
#else
    const QJsonValue own = object.value(QStringLiteral("command_linux"));
#endif
    if (own.isString()) {
        plugin.command = QProcess::splitCommand(own.toString());
    } else if (own.isArray()) {
        plugin.command.clear();
        for (const QJsonValue& word : own.toArray()) plugin.command.push_back(word.toString());
    }
    if (plugin.command.isEmpty() || plugin.command.front().isEmpty()) return fail(QObject::tr("The plugin does not say what to start (command)."));
    if (problem) problem->clear();
    return plugin;
}

std::vector<Plugin> installed(const QString& pluginsFolder) {
    std::vector<Plugin> found;
    const QDir dir(pluginsFolder);
    for (const QString& name : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        Plugin plugin = parseManifest(readAll(dir.filePath(name + QStringLiteral("/plugin.json"))));
        if (plugin.id.isEmpty() || plugin.id != name) continue;  // a folder that is not the plugin it says it is
        plugin.folder = dir.filePath(name);
        found.push_back(plugin);
    }
    std::sort(found.begin(), found.end(), [](const Plugin& a, const Plugin& b) { return a.name.compare(b.name, Qt::CaseInsensitive) < 0; });
    return found;
}

Plugin install(const QString& source, const QString& pluginsFolder, QString* problem) {
    QString why;
    const Plugin plugin = parseManifest(readAll(source + QStringLiteral("/plugin.json")), &why);
    if (plugin.id.isEmpty()) {
        if (problem) *problem = why.isEmpty() ? QObject::tr("The folder has no plugin.json.") : why;
        return {};
    }
    const QString target = QDir(pluginsFolder).filePath(plugin.id);
    if (QFileInfo(source).canonicalFilePath() == QFileInfo(target).canonicalFilePath()) {
        if (problem) *problem = QObject::tr("The plugin is already installed from this folder.");
        return {};
    }
    // Copied beside first; the old copy goes only when the new one is whole.
    const QString fresh = target + QStringLiteral(".new");
    QDir(fresh).removeRecursively();
    if (!copyFolder(source, fresh)) {
        QDir(fresh).removeRecursively();
        if (problem) *problem = QObject::tr("The plugin could not be copied into %1.").arg(QDir::toNativeSeparators(pluginsFolder));
        return {};
    }
    QDir(target).removeRecursively();
    if (!QDir().rename(fresh, target)) {
        if (problem) *problem = QObject::tr("The plugin could not be copied into %1.").arg(QDir::toNativeSeparators(pluginsFolder));
        return {};
    }
    Plugin done = plugin;
    done.folder = target;
    return done;
}

Plugin installZip(const QByteArray& archive, const QString& pluginsFolder, QString* problem, const Plugin* promised) {
    const auto fail = [&](const QString& why) {
        if (problem) *problem = why;
        return Plugin{};
    };
    std::map<std::string, std::string> files;
    try {
        files = ctrleda::io::readZipArchive(archive.toStdString());
    } catch (const std::exception& error) {
        return fail(QObject::tr("The archive cannot be read: %1").arg(QString::fromUtf8(error.what())));
    }
    // The plugin.json nearest the top; what lies beside its folder does not belong to the plugin.
    QString top;
    bool found = false;
    for (const auto& [name, bytes] : files) {
        const QString path = QString::fromStdString(name);
        if (path != QLatin1String("plugin.json") && !path.endsWith(QLatin1String("/plugin.json"))) continue;
        const QString here = path.left(path.size() - 11);
        if (!found || here.count(QLatin1Char('/')) < top.count(QLatin1Char('/'))) top = here;
        found = true;
    }
    if (!found || top.count(QLatin1Char('/')) > 1) return fail(QObject::tr("The archive has no plugin.json."));
    QString why;
    const Plugin inside = parseManifest(QByteArray::fromStdString(files[(top + QStringLiteral("plugin.json")).toStdString()]), &why);
    if (inside.id.isEmpty()) return fail(why);
    if (promised && (inside.id != promised->id || inside.version != promised->version)) {
        return fail(QObject::tr("The archive holds %1 %2, not %3 %4; nothing was installed.").arg(inside.id, inside.version, promised->id, promised->version));
    }
    const QTemporaryDir unpacked;
    if (!unpacked.isValid()) return fail(unpacked.errorString());
    for (const auto& [name, bytes] : files) {
        const QString path = QString::fromStdString(name);
        if (!path.startsWith(top)) continue;
        const QString relative = path.mid(top.size());
        if (!staysInside(relative)) return fail(QObject::tr("The archive has a file with a name that is not allowed (%1); nothing was installed.").arg(path));
        const QString target = unpacked.filePath(relative);
        QFile file(target);
        if (!QDir().mkpath(QFileInfo(target).absolutePath()) || !file.open(QIODevice::WriteOnly) ||
            file.write(bytes.data(), static_cast<qint64>(bytes.size())) != static_cast<qint64>(bytes.size()) || !file.flush()) {
            return fail(QObject::tr("%1 cannot be written.").arg(relative));
        }
        if (looksRunnable(bytes)) file.setPermissions(file.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser | QFileDevice::ExeGroup | QFileDevice::ExeOther);
    }
    return install(unpacked.path(), pluginsFolder, problem);
}

QUrl catalogueAddress() {
    if (qEnvironmentVariableIsSet("CTRLEDA_PLUGIN_INDEX")) {
        const QString given = qEnvironmentVariable("CTRLEDA_PLUGIN_INDEX");
        return given.contains(QStringLiteral("://")) ? QUrl(given) : QUrl::fromLocalFile(given);
    }
    return QUrl(QStringLiteral("https://raw.githubusercontent.com/ctrlEDA/ctrlEDA/main/plugins/index.json"));
}

std::vector<Offer> parseCatalogue(const QByteArray& json, const QUrl& from, QString* problem) {
    std::vector<Offer> found;
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (problem) *problem = document.isObject() ? QString() : error.errorString();
    for (const QJsonValue& entry : document.object().value(QStringLiteral("plugins")).toArray()) {
        const QJsonObject object = entry.toObject();
        const auto text = [&](const char* key) { return object.value(QLatin1String(key)).toString(); };
        Offer offer;
        offer.plugin.id = text("id");
        offer.plugin.name = object.value(QStringLiteral("name")).toString(offer.plugin.id);
        offer.plugin.description = text("description");
        offer.plugin.version = text("version");
        offer.plugin.author = text("author");
        offer.plugin.worksOn = pageWord(object);
        offer.plugin.needs = text("needs");
        offer.licence = text("license");
        offer.homepage = QUrl(text("homepage"));
        if (offer.homepage.scheme() != QLatin1String("https")) offer.homepage.clear();
        for (const QJsonValue& system : object.value(QStringLiteral("systems")).toArray()) offer.systems << system.toString();
        offer.url = from.resolved(QUrl(text("url")));
        offer.size = static_cast<qint64>(object.value(QStringLiteral("size")).toDouble());
        offer.sha256 = text("sha256").toLower();
        // A list on the disk may also name a server on this computer (tried out before it is published).
        const bool reached = offer.url.scheme() == QLatin1String("https") || (from.isLocalFile() && offer.url.isLocalFile()) ||
                             (from.isLocalFile() && offer.url.scheme() == QLatin1String("http") && offer.url.host() == QLatin1String("127.0.0.1"));
        const bool twice = std::any_of(found.begin(), found.end(), [&](const Offer& other) { return other.plugin.id == offer.plugin.id; });
        if (!plainId(offer.plugin.id) || offer.plugin.version.isEmpty() || !reached || twice || offer.sha256.size() != 64 || offer.size <= 0 || offer.size > kLargestArchive) continue;
        found.push_back(std::move(offer));
    }
    std::sort(found.begin(), found.end(), [](const Offer& a, const Offer& b) { return a.plugin.name.compare(b.plugin.name, Qt::CaseInsensitive) < 0; });
    return found;
}

bool matches(const Offer& offer, const QByteArray& bytes) {
    return bytes.size() == offer.size && QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()) == offer.sha256;
}

bool newEnough(const Plugin& plugin) {
    return plugin.needs.isEmpty() || QVersionNumber::fromString(QStringLiteral(CTRLEDA_VERSION)) >= QVersionNumber::fromString(plugin.needs);
}

QString unfit(const Offer& offer) {
#if defined(Q_OS_WIN)
    const QString here = QStringLiteral("windows");
#elif defined(Q_OS_MACOS)
    const QString here = QStringLiteral("macos");
#else
    const QString here = QStringLiteral("linux");
#endif
    if (!offer.systems.isEmpty() && !offer.systems.contains(here)) return QObject::tr("It does not work on this system, only on: %1.").arg(offer.systems.join(QStringLiteral(", ")));
    if (!newEnough(offer.plugin)) return QObject::tr("It needs ctrlEDA %1 or newer.").arg(offer.plugin.needs);
    return {};
}

bool remove(const QString& pluginsFolder, const QString& id) {
    if (!plainId(id)) return false;
    const QString path = QDir(pluginsFolder).filePath(id);
    if (parseManifest(readAll(path + QStringLiteral("/plugin.json"))).id != id) return false;
    return QDir(path).removeRecursively();
}

QStringList commandLine(const Plugin& plugin) {
    QStringList words = plugin.command;
    if (words.isEmpty()) return words;
    // Words that name a file of the plugin ("main.py", "bin/tool") are made absolute; others are left
    // for the system to find ("python3", "node").
    for (QString& word : words) {
        if (word.startsWith(QLatin1Char('-')) || QDir::isAbsolutePath(word)) continue;
        const QString inside = QDir(plugin.folder).filePath(word);
        if (QFileInfo(inside).isFile()) word = QDir::cleanPath(inside);
    }
    return words;
}

QString fingerprint(const Plugin& plugin) {
    const QByteArray manifest = readAll(plugin.folder + QStringLiteral("/plugin.json"));
    return plugin.id + QLatin1Char('@') + plugin.version + QLatin1Char('#') +
           QString::fromLatin1(QCryptographicHash::hash(manifest, QCryptographicHash::Sha256).toHex().left(16));
}

Runner::Runner(ctrleda::mcp::Session& session, QObject* parent)
    : QObject(parent), m_session(session), m_server(std::make_unique<ctrleda::mcp::Server>(session)) {}

Runner::~Runner() { stop(); }

bool Runner::running() const { return m_process && m_process->state() != QProcess::NotRunning; }

void Runner::note(const QString& text) {
    m_log += text;
    if (!text.endsWith(QLatin1Char('\n'))) m_log += QLatin1Char('\n');
    emit logged(text);
}

bool Runner::start(const Plugin& plugin) {
    if (running()) return false;
    m_log.clear();
    m_pending.clear();
    m_requests = 0;
    const QStringList words = commandLine(plugin);
    if (words.isEmpty()) {
        note(tr("The plugin does not say what to start."));
        return false;
    }
    // The sch_ tools begin on the sheet that is open in the window.
    m_server->workOnSheet(m_session.shown ? m_session.shown().sheet : std::vector<int>());
    delete m_process;
    m_process = new QProcess(this);
    m_process->setWorkingDirectory(plugin.folder);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("CTRLEDA_PLUGIN"), plugin.id);
    environment.insert(QStringLiteral("CTRLEDA_PLUGIN_FOLDER"), QDir::toNativeSeparators(plugin.folder));
    m_process->setProcessEnvironment(environment);
    connect(m_process, &QProcess::readyReadStandardOutput, this, &Runner::readOutput);
    connect(m_process, &QProcess::readyReadStandardError, this, [this] {
        note(QString::fromUtf8(m_process->readAllStandardError()));
    });
    connect(m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        readOutput();
        const QByteArray rest = m_process->readAllStandardError();
        if (!rest.isEmpty()) note(QString::fromUtf8(rest));
        emit finished(code, status == QProcess::CrashExit);
    });
    connect(m_process, &QProcess::errorOccurred, this, [this, words](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            note(tr("%1 could not be started. Is it installed and on the PATH?").arg(words.front()));
            emit finished(-1, true);
        }
    });
    m_process->start(words.front(), words.mid(1));
    return true;
}

void Runner::readOutput() {
    if (!m_process) return;
    m_pending += m_process->readAllStandardOutput();
    int end;
    while ((end = static_cast<int>(m_pending.indexOf('\n'))) >= 0) {
        const QByteArray line = m_pending.left(end).trimmed();
        m_pending.remove(0, end + 1);
        if (line.isEmpty()) continue;
        ++m_requests;
        const std::string answer = m_server->handleMessage(line.toStdString());
        if (!answer.empty() && m_process->state() == QProcess::Running) {
            m_process->write(QByteArray::fromStdString(answer) + '\n');
        }
    }
}

void Runner::stop() {
    if (!running()) return;
    m_process->closeWriteChannel();
    m_process->terminate();
    if (!m_process->waitForFinished(2000)) {
        m_process->kill();
        m_process->waitForFinished(2000);
    }
}

}  // namespace plugins

PluginsDialog::PluginsDialog(ctrleda::mcp::Session& session, const QString& pluginsFolder, QWidget* parent)
    : QDialog(parent), m_folder(pluginsFolder), m_runner(new plugins::Runner(session, this)) {
    setWindowTitle(tr("Plugins"));
    resize(820, 560);
    auto* whole = new QVBoxLayout(this);
    m_tabs = new QTabWidget(this);
    whole->addWidget(m_tabs);
    auto* mine = new QWidget(this);
    auto* layout = new QVBoxLayout(mine);
    m_tabs->addTab(mine, tr("Installed"));
    auto* about = new QLabel(tr("A plugin is a program of yours that works on the open board and its schematic through the same tools as AI agents "
                                "(MCP). What it changes shows at once and can be undone. A plugin is a folder with a "
                                "plugin.json; see docs/PLUGINS.md."),
                             this);
    about->setWordWrap(true);
    layout->addWidget(about);
    m_list = new QTreeWidget(this);
    m_list->setObjectName(QStringLiteral("plugins"));
    m_list->setHeaderLabels({tr("Plugin"), tr("Version"), tr("Works on"), tr("Author")});
    m_list->setRootIsDecorated(false);
    m_list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    layout->addWidget(m_list, 2);
    m_about = new QLabel(this);
    m_about->setWordWrap(true);
    layout->addWidget(m_about);
    m_output = new QPlainTextEdit(this);
    m_output->setObjectName(QStringLiteral("pluginOutput"));
    m_output->setReadOnly(true);
    m_output->setPlaceholderText(tr("What the plugin writes on its error output shows here."));
    layout->addWidget(m_output, 1);

    auto* buttons = new QHBoxLayout;
    m_run = new QPushButton(tr("Run"), this);
    m_stop = new QPushButton(tr("Stop"), this);
    auto* add = new QPushButton(tr("Install from a Folder..."), this);
    auto* addZip = new QPushButton(tr("Install from a ZIP..."), this);
    m_remove = new QPushButton(tr("Remove"), this);
    auto* open = new QPushButton(tr("Open the Plugins Folder"), this);
    auto* close = new QPushButton(tr("Close"), this);
    for (QPushButton* button : {m_run, m_stop, addZip, add, m_remove, open}) buttons->addWidget(button);
    buttons->addStretch();
    layout->addLayout(buttons);

    auto* net = new QWidget(this);
    auto* offers = new QVBoxLayout(net);
    m_tabs->addTab(net, tr("Catalogue"));
    m_catalogue = new QTreeWidget(this);
    m_catalogue->setObjectName(QStringLiteral("pluginCatalogue"));
    m_catalogue->setRootIsDecorated(false);
    m_catalogue->setHeaderLabels({tr("Plugin"), tr("Version"), tr("Installed"), tr("Works on"), tr("Author"), tr("Licence"), tr("Size")});
    m_catalogue->header()->setStretchLastSection(false);
    m_catalogue->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_catalogue->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    offers->addWidget(m_catalogue, 1);
    m_offerAbout = new QLabel(this);
    m_offerAbout->setObjectName(QStringLiteral("offerAbout"));
    m_offerAbout->setWordWrap(true);
    m_offerAbout->setTextFormat(Qt::RichText);
    m_offerAbout->setOpenExternalLinks(true);
    offers->addWidget(m_offerAbout);
    m_message = new QLabel(this);
    m_message->setWordWrap(true);
    offers->addWidget(m_message);
    m_progress = new QProgressBar(this);
    m_progress->setVisible(false);
    offers->addWidget(m_progress);
    auto* offerButtons = new QHBoxLayout;
    m_fetch = new QPushButton(tr("Install or Update"), this);
    m_fetch->setObjectName(QStringLiteral("fetchPlugin"));
    m_fetch->setEnabled(false);
    auto* again = new QPushButton(tr("Read Again"), this);
    offerButtons->addWidget(m_fetch);
    offerButtons->addWidget(again);
    offerButtons->addStretch();
    offers->addLayout(offerButtons);
    auto* last = new QHBoxLayout;
    last->addStretch();
    last->addWidget(close);
    whole->addLayout(last);
    QNetworkProxyFactory::setUseSystemConfiguration(true);  // offices reach the net through a proxy
    m_net = new QNetworkAccessManager(this);
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int tab) {
        if (tab == 1 && !m_read && !fetching()) openCatalogue();
    });
    connect(m_catalogue, &QTreeWidget::currentItemChanged, this, [this] { showOffer(); });
    connect(m_fetch, &QPushButton::clicked, this, [this] { fetch(chosenOffer()); });
    connect(again, &QPushButton::clicked, this, [this] { openCatalogue(); });
    connect(addZip, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("ZIP Archive of the Plugin"), QString(), tr("ZIP archives (*.zip)"));
        if (!path.isEmpty()) installFromZip(path);
    });

    connect(m_list, &QTreeWidget::currentItemChanged, this, [this] {
        const int index = chosen();
        m_about->setText(index >= 0 ? m_plugins[static_cast<std::size_t>(index)].description : QString());
        m_run->setEnabled(index >= 0 && !busy());
        m_remove->setEnabled(index >= 0 && !busy());
    });
    connect(m_run, &QPushButton::clicked, this, [this] { run(chosen()); });
    connect(m_stop, &QPushButton::clicked, this, [this] { m_runner->stop(); });
    connect(m_remove, &QPushButton::clicked, this, [this] {
        const int index = chosen();
        if (index < 0) return;
        if (QMessageBox::question(this, tr("Remove Plugin"), tr("Remove %1 and its folder?").arg(m_plugins[static_cast<std::size_t>(index)].name)) ==
            QMessageBox::Yes) {
            removePlugin(index);
        }
    });
    connect(add, &QPushButton::clicked, this, [this] {
        const QString source = QFileDialog::getExistingDirectory(this, tr("Folder of the Plugin"));
        if (!source.isEmpty()) installFrom(source);
    });
    connect(open, &QPushButton::clicked, this, [this] {
        QDir().mkpath(m_folder);
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_folder));
    });
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_runner, &plugins::Runner::logged, this, [this](const QString& text) {
        m_output->moveCursor(QTextCursor::End);
        m_output->insertPlainText(text.endsWith(QLatin1Char('\n')) ? text : text + QLatin1Char('\n'));
    });
    connect(m_runner, &plugins::Runner::finished, this, [this](int code, bool crashed) {
        m_output->appendPlainText(crashed ? tr("The plugin stopped unexpectedly.")
                                          : tr("The plugin finished (exit code %1, %2 requests).").arg(code).arg(m_runner->requests()));
        m_stop->setEnabled(false);
        m_run->setEnabled(chosen() >= 0);
        m_remove->setEnabled(chosen() >= 0);
    });
    m_stop->setEnabled(false);
    fill();
}

PluginsDialog::~PluginsDialog() { cancelFetch(); }

void PluginsDialog::cancelFetch() {
    if (!m_reply) return;
    m_reply->disconnect(this);
    m_reply->abort();
    m_reply->deleteLater();
    m_reply = nullptr;
}

namespace {

QString pageName(const QString& worksOn) {
    if (worksOn == QLatin1String("board")) return PluginsDialog::tr("Board");
    if (worksOn == QLatin1String("schematic")) return PluginsDialog::tr("Schematic");
    return PluginsDialog::tr("Board and schematic");
}

}  // namespace

void PluginsDialog::fill() {
    m_plugins = plugins::installed(m_folder);
    m_list->clear();
    for (const plugins::Plugin& plugin : m_plugins) {
        auto* item = new QTreeWidgetItem({plugin.name, plugin.version, pageName(plugin.worksOn), plugin.author});
        item->setToolTip(0, QDir::toNativeSeparators(plugin.folder));
        m_list->addTopLevelItem(item);
    }
    if (!m_plugins.empty()) m_list->setCurrentItem(m_list->topLevelItem(0));
    const bool any = chosen() >= 0;
    m_run->setEnabled(any && !busy());
    m_remove->setEnabled(any && !busy());
    if (m_plugins.empty()) m_about->setText(tr("No plugins are installed in %1.").arg(QDir::toNativeSeparators(m_folder)));
}

int PluginsDialog::chosen() const {
    QTreeWidgetItem* item = m_list->currentItem();
    return item ? m_list->indexOfTopLevelItem(item) : -1;
}

bool PluginsDialog::busy() const { return m_runner->running(); }

QString PluginsDialog::log() const { return m_output->toPlainText(); }

QString PluginsDialog::catalogueMessage() const { return m_message->text(); }

QString PluginsDialog::installedVersion(const QString& id) const {
    for (const plugins::Plugin& plugin : m_plugins) if (plugin.id == id) return plugin.version.isEmpty() ? QStringLiteral("?") : plugin.version;
    return {};
}

int PluginsDialog::chosenOffer() const {
    QTreeWidgetItem* item = m_catalogue->currentItem();
    return item ? m_catalogue->indexOfTopLevelItem(item) : -1;
}

void PluginsDialog::openCatalogue() {
    if (fetching()) return;
    m_message->setText(tr("Reading the catalogue..."));
    const QUrl address = plugins::catalogueAddress();
    QNetworkRequest request(address);
    request.setTransferTimeout(20000);
    m_reply = m_net->get(request);
    showOffer();
    connect(m_reply, &QNetworkReply::finished, this, [this, address] {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            m_message->setText(tr("The catalogue cannot be read: %1").arg(reply->errorString()));
            showOffer();
            return;
        }
        QString problem;
        m_offers = plugins::parseCatalogue(reply->readAll(), address, &problem);
        m_read = true;
        fillOffers();
        m_message->setText(m_offers.empty() ? tr("The catalogue has no plugins.") + QLatin1Char(' ') + problem : tr("Plugins in the catalogue: %1").arg(offerCount()));
    });
}

void PluginsDialog::fillOffers() {
    const int before = chosenOffer();
    const QString chosenId = before >= 0 ? m_catalogue->topLevelItem(before)->data(0, Qt::UserRole).toString() : QString();
    m_catalogue->clear();
    for (const plugins::Offer& offer : m_offers) {
        const QString have = installedVersion(offer.plugin.id);
        auto* item = new QTreeWidgetItem({offer.plugin.name, offer.plugin.version, have, pageName(offer.plugin.worksOn), offer.plugin.author, offer.licence,
                                          QLocale().formattedDataSize(offer.size)});
        item->setData(0, Qt::UserRole, offer.plugin.id);
        if (!have.isEmpty() && have != offer.plugin.version) {   // another version is on offer
            QFont bold = item->font(1);
            bold.setBold(true);
            item->setFont(1, bold);
        }
        if (!plugins::unfit(offer).isEmpty()) for (int column = 0; column < m_catalogue->columnCount(); ++column) item->setForeground(column, palette().placeholderText());
        m_catalogue->addTopLevelItem(item);
        if (offer.plugin.id == chosenId) m_catalogue->setCurrentItem(item);
    }
    if (!m_catalogue->currentItem() && !m_offers.empty()) m_catalogue->setCurrentItem(m_catalogue->topLevelItem(0));
    showOffer();
}

void PluginsDialog::showOffer() {
    const int index = chosenOffer();
    if (index < 0 || index >= offerCount()) {
        m_offerAbout->clear();
        m_fetch->setEnabled(false);
        return;
    }
    const plugins::Offer& offer = m_offers[static_cast<std::size_t>(index)];
    const QString why = plugins::unfit(offer);
    QString text = offer.plugin.description.toHtmlEscaped();
    if (!why.isEmpty()) text += QStringLiteral("<br><b>") + why.toHtmlEscaped() + QStringLiteral("</b>");
    if (!offer.homepage.isEmpty()) {
        const QString address = offer.homepage.toString(QUrl::FullyEncoded).toHtmlEscaped();
        text += QStringLiteral("<br><a href=\"%1\">%1</a>").arg(address);
    }
    m_offerAbout->setText(text);
    m_fetch->setEnabled(why.isEmpty() && !fetching() && !busy());
}

void PluginsDialog::fetch(int index) {
    if (index < 0 || index >= offerCount() || fetching() || busy()) return;
    const plugins::Offer offer = m_offers[static_cast<std::size_t>(index)];
    if (const QString why = plugins::unfit(offer); !why.isEmpty()) {
        m_message->setText(why);
        return;
    }
    m_message->setText(tr("Fetching %1...").arg(offer.plugin.name));
    m_progress->setRange(0, 1000);
    m_progress->setValue(0);
    m_progress->setVisible(true);
    QNetworkRequest request(offer.url);
    request.setTransferTimeout(60000);
    m_reply = m_net->get(request);
    showOffer();
    connect(m_reply, &QNetworkReply::downloadProgress, this, [this, offer](qint64 done, qint64) {
        m_progress->setValue(static_cast<int>(1000 * std::min(done, offer.size) / offer.size));
        if (done > offer.size && m_reply) m_reply->abort();   // more than the list promises: it is not that file
    });
    connect(m_reply, &QNetworkReply::finished, this, [this, offer] {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->deleteLater();
        m_progress->setVisible(false);
        const QByteArray bytes = reply->readAll();
        QString problem;
        if (reply->error() != QNetworkReply::NoError && reply->error() != QNetworkReply::OperationCanceledError) {
            problem = tr("%1 cannot be fetched: %2").arg(offer.plugin.name, reply->errorString());
        } else if (!plugins::matches(offer, bytes)) {
            problem = tr("%1 is not the file the list promises; nothing was installed.").arg(offer.plugin.name);
        } else {
            QDir().mkpath(m_folder);
            const plugins::Plugin done = plugins::installZip(bytes, m_folder, &problem, &offer.plugin);
            if (!done.id.isEmpty()) {
                took(done, {});
                m_message->setText(tr("%1 %2 is installed.").arg(done.name, done.version));
                return;
            }
        }
        m_message->setText(problem);
        showOffer();
    });
}

bool PluginsDialog::installFromZip(const QString& path) {
    QString problem;
    QFile file(path);
    plugins::Plugin done;
    if (!file.open(QIODevice::ReadOnly)) {
        problem = tr("%1 cannot be read.").arg(QDir::toNativeSeparators(path));
    } else if (file.size() > plugins::kLargestArchive) {
        problem = tr("%1 is too large for a plugin.").arg(QDir::toNativeSeparators(path));
    } else {
        QDir().mkpath(m_folder);
        done = plugins::installZip(file.readAll(), m_folder, &problem);
    }
    return took(done, problem);
}

bool PluginsDialog::installFrom(const QString& source) {
    QString problem;
    QDir().mkpath(m_folder);
    const plugins::Plugin done = plugins::install(source, m_folder, &problem);
    return took(done, problem);
}

// After an attempt to install: the lists and what is said of it.
bool PluginsDialog::took(const plugins::Plugin& done, const QString& problem) {
    if (done.id.isEmpty()) {
        m_output->appendPlainText(problem);
        if (isVisible()) QMessageBox::warning(this, tr("Install Plugin"), problem);
        return false;
    }
    m_changed = true;
    // Other files than those allowed before: it is asked about again.
    QSettings().remove(QStringLiteral("plugins/trusted/") + done.id);
    fill();
    fillOffers();
    for (int i = 0; i < pluginCount(); ++i) {
        if (m_plugins[static_cast<std::size_t>(i)].id == done.id) m_list->setCurrentItem(m_list->topLevelItem(i));
    }
    m_output->appendPlainText(tr("%1 %2 is installed.").arg(done.name, done.version));
    return true;
}

void PluginsDialog::removePlugin(int index) {
    if (index < 0 || index >= pluginCount() || busy()) return;
    const QString id = m_plugins[static_cast<std::size_t>(index)].id;
    if (plugins::remove(m_folder, id)) {
        m_changed = true;
        QSettings().remove(QStringLiteral("plugins/trusted/") + id);
        fill();
        fillOffers();
    }
}

void PluginsDialog::run(int index, bool trusted) {
    if (index < 0 || index >= pluginCount() || busy() || fetching()) return;
    const plugins::Plugin plugin = m_plugins[static_cast<std::size_t>(index)];
    if (!plugins::newEnough(plugin)) {
        m_output->appendPlainText(tr("%1 needs ctrlEDA %2 or newer.").arg(plugin.name, plugin.needs));
        return;
    }
    QSettings settings;
    const QString key = QStringLiteral("plugins/trusted/") + plugin.id;
    const QString print = plugins::fingerprint(plugin);
    if (!trusted && settings.value(key).toString() != print) {
        QMessageBox ask(QMessageBox::Warning, tr("Run Plugin"),
                        tr("%1 is a program that runs on this computer with your rights and can change the open board. "
                           "Run it only when you know where it comes from.\n\nIt starts: %2")
                            .arg(plugin.name, plugins::commandLine(plugin).join(QLatin1Char(' '))),
                        QMessageBox::NoButton, this);
        QPushButton* once = ask.addButton(tr("Run"), QMessageBox::AcceptRole);
        QPushButton* always = ask.addButton(tr("Run, and Do Not Ask Again for This Version"), QMessageBox::AcceptRole);
        ask.addButton(QMessageBox::Cancel);
        ask.exec();
        if (ask.clickedButton() == always) settings.setValue(key, print);
        else if (ask.clickedButton() != once) return;
    }
    emit aboutToRun(plugin.worksOn);
    m_output->clear();
    m_output->appendPlainText(tr("Running %1...").arg(plugin.name));
    if (m_runner->start(plugin)) {
        m_stop->setEnabled(true);
        m_run->setEnabled(false);
        m_remove->setEnabled(false);
    }
}
