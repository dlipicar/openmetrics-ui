#include "openmetrics_ui_backend.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTcpServer>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <memory>
#include <utility>

#if defined(Q_OS_LINUX)
#include <signal.h>
#include <sys/prctl.h>
#endif

#include "logos_sdk.h"

namespace {

constexpr auto kPrometheusVersion = "3.16.0";
constexpr auto kGrafanaVersion = "13.3.2";
constexpr quint16 kMetricsPort = 9464;
constexpr quint16 kPrometheusPort = 9465;
constexpr quint16 kGrafanaPort = 9466;
constexpr int kDiscoveryIntervalMs = 5000;
constexpr int kCallTimeoutMs = 3000;
const QString kProbeRetry = QStringLiteral("?");

const QStringList kNeverScraped = {
    QStringLiteral("capability_module"),
    QStringLiteral("modules_state"),
    QStringLiteral("openmetrics"),
    // This backend: a core module now, so listed with the others.
    QStringLiteral("openmetrics_ui_backend"),
    QStringLiteral("package_manager"),
    QStringLiteral("package_downloader"),
};

QString exe(const QString& name)
{
#if defined(Q_OS_WIN)
    return name + QStringLiteral(".exe");
#else
    return name;
#endif
}

QString osName()
{
#if defined(Q_OS_WIN)
    return QStringLiteral("windows");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("darwin");
#else
    return QStringLiteral("linux");
#endif
}

QString archName()
{
    const QString arch = QSysInfo::currentCpuArchitecture();
    if (arch == QLatin1String("x86_64"))
        return QStringLiteral("amd64");
    if (arch == QLatin1String("arm64"))
        return QStringLiteral("arm64");
    return arch;
}

QJsonValue toJson(const QVariant& v)
{
    if (v.typeId() == QMetaType::QString) {
        const QJsonDocument doc = QJsonDocument::fromJson(v.toString().toUtf8());
        if (doc.isObject())
            return doc.object();
        if (doc.isArray())
            return doc.array();
        return v.toString();
    }
    return QJsonValue::fromVariant(v);
}

bool writeFile(const QString& file, const QByteArray& content)
{
    QDir().mkpath(QFileInfo(file).absolutePath());
    QFile f(file);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return f.write(content) == content.size();
}

QStringList findBinaries(const QString& root, const QString& name)
{
    QStringList found;
    QDirIterator it(root, {exe(name)}, QDir::Files | QDir::Executable, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString candidate = it.next();
        if (QFileInfo(candidate).fileName() == exe(name))
            found << candidate;
    }
    std::stable_sort(found.begin(), found.end(), [](const QString& a, const QString& b) {
        return a.contains(QLatin1String("/bin/")) && !b.contains(QLatin1String("/bin/"));
    });
    return found;
}

QNetworkRequest localRequest(const QUrl& url)
{
    QNetworkRequest request(url);
    request.setTransferTimeout(3000);
    return request;
}

QString grafanaHomeFor(const QString& binary)
{
    const QDir binDir = QFileInfo(binary).absoluteDir();
    for (const QString& rel : {QStringLiteral(".."), QStringLiteral("../share/grafana")}) {
        const QString home = QDir::cleanPath(binDir.absoluteFilePath(rel));
        if (QFileInfo::exists(home + QStringLiteral("/conf/defaults.ini")))
            return home;
    }
    return {};
}

}

OpenmetricsUiBackend::OpenmetricsUiBackend()
{
    m_prometheus = {QStringLiteral("prometheus"), QString::fromLatin1(kPrometheusVersion), {}, {}};
    m_grafana = {QStringLiteral("grafana"), QString::fromLatin1(kGrafanaVersion), {}, {}};

    const QString envDir = qEnvironmentVariable("OPENMETRICS_UI_DATA_DIR");
    m_dataDir = envDir.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
              + QStringLiteral("/logos/openmetrics_ui")
        : envDir;
    setDataDir(m_dataDir);

    m_discoveryTimer.setInterval(kDiscoveryIntervalMs);
    QObject::connect(&m_discoveryTimer, &QTimer::timeout, this, [this] { discover(); });
    m_net = new QNetworkAccessManager(this);
    m_net->setProxy(QNetworkProxy::NoProxy);
    m_summaryTimer.setInterval(kDiscoveryIntervalMs);
    QObject::connect(&m_summaryTimer, &QTimer::timeout, this, [this] { refreshSummary(); });
}

OpenmetricsUiBackend::~OpenmetricsUiBackend()
{
    stopStack(false);
}

void OpenmetricsUiBackend::onContextReady()
{
    QTimer::singleShot(0, this, [this] { startStack(); });
}

LogosShutdown OpenmetricsUiBackend::aboutToUnload()
{
    stopStack();
    return LogosShutdown::Synchronous;
}

bool OpenmetricsUiBackend::restart()
{
    stopStack();
    startStack();
    return true;
}

bool OpenmetricsUiBackend::stop()
{
    stopStack();
    setState(QStringLiteral("stopped"));
    setStatusText(QStringLiteral("Stopped"));
    return true;
}

bool OpenmetricsUiBackend::rescan()
{
    m_probes.clear();
    discover();
    return true;
}

bool OpenmetricsUiBackend::openDashboard(QString uid)
{
    static const QRegularExpression validUid(QStringLiteral("^[A-Za-z0-9_-]+$"));
    if (grafanaUrl().isEmpty() || !validUid.match(uid).hasMatch())
        return false;
    const QString url = grafanaUrl() + QStringLiteral("/d/%1?orgId=1&refresh=10s").arg(uid);
#if defined(Q_OS_MACOS)
    const bool ok = QProcess::startDetached(QStringLiteral("open"), {url});
#elif defined(Q_OS_WIN)
    const bool ok = QProcess::startDetached(QStringLiteral("rundll32"), {QStringLiteral("url.dll,FileProtocolHandler"), url});
#else
    const bool ok = QProcess::startDetached(QStringLiteral("xdg-open"), {url});
#endif
    if (!ok)
        note(QStringLiteral("cannot open a browser for %1").arg(url));
    return ok;
}

QString OpenmetricsUiBackend::path(const QString& relative) const
{
    return QDir(m_dataDir).absoluteFilePath(relative);
}

quint16 OpenmetricsUiBackend::pickPort(quint16 preferred)
{
    for (quint16 port = preferred; port < preferred + 50; ++port) {
        QTcpServer probe;
        if (probe.listen(QHostAddress::Any, port))
            return port;
    }
    QTcpServer probe;
    probe.listen(QHostAddress::LocalHost, 0);
    return probe.serverPort();
}

void OpenmetricsUiBackend::note(const QString& message)
{
    qInfo().noquote() << "openmetrics_ui:" << message;
    QDir().mkpath(path(QStringLiteral("logs")));
    QFile log(path(QStringLiteral("logs/openmetrics_ui.log")));
    if (log.open(QIODevice::WriteOnly | QIODevice::Append))
        log.write(QStringLiteral("%1 %2\n")
                      .arg(QDateTime::currentDateTime().toString(Qt::ISODate), message)
                      .toUtf8());
}

void OpenmetricsUiBackend::fail(const QString& message)
{
    note(QStringLiteral("error: %1").arg(message));
    setState(QStringLiteral("error"));
    setStatusText(message);
}

void OpenmetricsUiBackend::startStack()
{
    const int gen = ++m_generation;
    setState(QStringLiteral("starting"));
    setStatusText(QStringLiteral("Starting"));
    setGrafanaUrl({});
    setPrometheusUrl({});

    if (!QDir().mkpath(m_dataDir)) {
        // The module's own data folder, not a shared temp dir where another
        // user could leave binaries for this backend to run.
        const QString fallback = QString::fromStdString(instancePersistencePath());
        if (fallback.isEmpty() || !QDir().mkpath(fallback)) {
            fail(QStringLiteral("Cannot create %1").arg(m_dataDir));
            return;
        }
        qWarning().noquote() << "openmetrics_ui: cannot create" << m_dataDir << "- using" << fallback;
        m_dataDir = fallback;
        setDataDir(m_dataDir);
    }

    m_metricsPort = pickPort(kMetricsPort);
    m_prometheusPort = pickPort(m_metricsPort == kPrometheusPort ? kPrometheusPort + 1 : kPrometheusPort);
    m_grafanaPort = pickPort(kGrafanaPort);
    while (m_grafanaPort == m_prometheusPort || m_grafanaPort == m_metricsPort)
        m_grafanaPort = pickPort(m_grafanaPort + 1);
    setMetricsUrl(QStringLiteral("http://127.0.0.1:%1/metrics").arg(m_metricsPort));

    m_sources.clear();
    m_openmetricsRunning = false;
    discover();
    m_discoveryTimer.start();

    ensureTool(m_prometheus, [this, gen] {
        if (gen != m_generation)
            return;
        ensureTool(m_grafana, [this, gen] {
            if (gen != m_generation)
                return;
            setVersions(QStringLiteral("Prometheus %1 · Grafana %2")
                            .arg(m_prometheus.version, m_grafana.version));
            if (!writePrometheusConfig() || !writeGrafanaConfig()) {
                fail(QStringLiteral("Cannot write configuration into %1").arg(m_dataDir));
                return;
            }

            setStatusText(QStringLiteral("Starting Prometheus"));
            m_prometheusProc = launch(
                QStringLiteral("Prometheus"), m_prometheus.binary,
                {QStringLiteral("--config.file=") + path(QStringLiteral("prometheus/prometheus.yml")),
                 QStringLiteral("--storage.tsdb.path=") + path(QStringLiteral("prometheus/data")),
                 QStringLiteral("--storage.tsdb.retention.time=15d"),
                 QStringLiteral("--storage.tsdb.retention.size=2GB"),
                 QStringLiteral("--web.listen-address=127.0.0.1:%1").arg(m_prometheusPort)},
                path(QStringLiteral("prometheus")));
            if (!m_prometheusProc)
                return;

            const QString promUrl = QStringLiteral("http://127.0.0.1:%1").arg(m_prometheusPort);
            waitHealthy(promUrl + QStringLiteral("/-/ready"), 120, [this, gen, promUrl] {
                if (gen != m_generation)
                    return;
                setPrometheusUrl(promUrl);
                setStatusText(QStringLiteral("Starting Grafana"));
                m_grafanaProc = launch(
                    QStringLiteral("Grafana"), m_grafana.binary,
                    {QStringLiteral("server"),
                     QStringLiteral("--homepath"), m_grafana.home,
                     QStringLiteral("--config"), path(QStringLiteral("grafana/grafana.ini"))},
                    path(QStringLiteral("grafana")));
                if (!m_grafanaProc)
                    return;

                const QString grafanaUrl = QStringLiteral("http://127.0.0.1:%1").arg(m_grafanaPort);
                waitHealthy(grafanaUrl + QStringLiteral("/api/health"), 240, [this, gen, grafanaUrl] {
                    if (gen != m_generation)
                        return;
                    setGrafanaUrl(grafanaUrl);
                    setState(QStringLiteral("running"));
                    setStatusText(QStringLiteral("Running"));
                    refreshSummary();
                    m_summaryTimer.start();
                });
            });
        });
    });
}

void OpenmetricsUiBackend::stopStack(bool stopOpenmetrics)
{
    ++m_generation;
    m_discoveryTimer.stop();
    m_summaryTimer.stop();
    setSummary(QStringLiteral("{}"));

    for (QPointer<QProcess>* p : {&m_downloadProc, &m_grafanaProc, &m_prometheusProc}) {
        QProcess* proc = p->data();
        *p = nullptr;
        if (!proc)
            continue;
        proc->disconnect();
        if (proc->state() != QProcess::NotRunning) {
            proc->terminate();
            if (!proc->waitForFinished(5000)) {
                proc->kill();
                proc->waitForFinished(2000);
            }
        }
        proc->deleteLater();
    }

    if (stopOpenmetrics && m_openmetricsRunning && isContextReady()) {
        logos::CallError err;
        modules().api->getClient(QStringLiteral("openmetrics"))
            ->invokeRemoteMethod(QStringLiteral("openmetrics"), QStringLiteral("stop"),
                                 QVariantList{}, Timeout(kCallTimeoutMs), &err);
    }
    m_openmetricsRunning = false;
    m_sources.clear();
    setGrafanaUrl({});
    setPrometheusUrl({});
}

QJsonArray OpenmetricsUiBackend::listModules()
{
    logos::CallError err;
    const QVariant v = modules().api->getClient(QStringLiteral("modules_state"))
        ->invokeRemoteMethod(QStringLiteral("modules_state"), QStringLiteral("list_modules"),
                             QVariantList{}, Timeout(kCallTimeoutMs), &err);
    const QJsonArray listing = toJson(v).toObject().value(QStringLiteral("modules")).toArray();
    QStringList summary;
    for (const QJsonValue& entry : listing) {
        const QJsonObject rec = entry.toObject();
        summary << rec.value(QStringLiteral("module")).toString() + QLatin1Char('=')
                       + rec.value(QStringLiteral("state")).toString();
    }
    const QString line = listing.isEmpty()
        ? QStringLiteral("modules_state.list_modules returned nothing: %1")
              .arg(QString::fromStdString(err.message))
        : QStringLiteral("modules: %1").arg(summary.join(QLatin1Char(' ')));
    if (line != m_lastListing) {
        m_lastListing = line;
        note(line);
    }
    return listing;
}

QString OpenmetricsUiBackend::probeFormat(const QString& module)
{
    LogosAPIClient* client = modules().api->getClient(module);
    if (!client)
        return kProbeRetry;

    for (const auto& [method, format] : {std::pair{"collectOpenMetricsText", "text"},
                                         std::pair{"collectMetrics", "data"}}) {
        logos::CallError err;
        const QVariant v = client->invokeRemoteMethod(module, QString::fromLatin1(method), QVariantList{},
                                   Timeout(kCallTimeoutMs), &err);
        const bool typed = QLatin1String(format) == QLatin1String("text")
            ? v.typeId() == QMetaType::QString
            : toJson(v).toObject().value(QStringLiteral("metrics")).isArray();
        if (err.ok() && typed) {
            note(QStringLiteral("probe %1: %2()").arg(module, QLatin1String(method)));
            return QString::fromLatin1(format);
        }
        if (err.code == "timeout" || err.code == "object_unavailable" || err.code == "transport_error") {
            note(QStringLiteral("probe %1: %2, will retry").arg(module, QString::fromStdString(err.message)));
            return kProbeRetry;
        }
    }
    note(QStringLiteral("probe %1: no metrics method").arg(module));
    return {};
}

void OpenmetricsUiBackend::discover()
{
    if (!isContextReady())
        return;

    QList<Source> sources;
    const QJsonArray listing = listModules();
    if (listing.isEmpty()) {
        const QString format = probeFormat(QStringLiteral("delivery_module"));
        if (!format.isEmpty() && format != kProbeRetry)
            sources.append({QStringLiteral("delivery_module"), format});
    }
    for (const QJsonValue& entry : listing) {
        const QJsonObject rec = entry.toObject();
        const QString name = rec.value(QStringLiteral("module")).toString();
        const QString type = rec.value(QStringLiteral("type")).toString();
        if (name.isEmpty() || kNeverScraped.contains(name) || type.startsWith(QLatin1String("ui")))
            continue;
        if (rec.value(QStringLiteral("state")).toString() != QLatin1String("ready")) {
            m_probes.remove(name);
            continue;
        }
        const qint64 pid = rec.value(QStringLiteral("pid")).toInteger(-1);
        auto it = m_probes.find(name);
        if (it == m_probes.end() || it->pid != pid) {
            const QString format = probeFormat(name);
            if (format == kProbeRetry)
                continue;
            it = m_probes.insert(name, {pid, format});
        }
        if (!it->format.isEmpty())
            sources.append({name, it->format});
    }

    std::sort(sources.begin(), sources.end(),
              [](const Source& a, const Source& b) { return a.name < b.name; });
    applySources(sources);
}

bool OpenmetricsUiBackend::applySources(const QList<Source>& sources)
{
    if (m_openmetricsRunning && sources == m_sources)
        return true;

    QJsonArray mods;
    for (const Source& s : sources)
        mods.append(QJsonObject{{QStringLiteral("name"), s.name}, {QStringLiteral("format"), s.format}});
    const QString config = QString::fromUtf8(
        QJsonDocument(QJsonObject{{QStringLiteral("port"), m_metricsPort},
                                  {QStringLiteral("modules"), mods}})
            .toJson(QJsonDocument::Compact));

    LogosAPIClient* client = modules().api->getClient(QStringLiteral("openmetrics"));
    logos::CallError err;
    client->invokeRemoteMethod(QStringLiteral("openmetrics"), QStringLiteral("stop"),
                               QVariantList{}, Timeout(kCallTimeoutMs), &err);
    const QVariant started = client->invokeRemoteMethod(
        QStringLiteral("openmetrics"), QStringLiteral("start"), QVariantList{config},
        Timeout(kCallTimeoutMs), &err);
    if (started.toLongLong() != 1) {
        note(QStringLiteral("openmetrics start failed: %1 %2").arg(config, QString::fromStdString(err.message)));
        m_openmetricsRunning = false;
        return false;
    }
    note(QStringLiteral("openmetrics started: %1").arg(config));

    m_openmetricsRunning = true;
    m_sources = sources;
    setScrapedModules(QString::fromUtf8(QJsonDocument(mods).toJson(QJsonDocument::Compact)));
    return true;
}

bool OpenmetricsUiBackend::locateTool(Tool& tool) const
{
    const QString envVar = QStringLiteral("OPENMETRICS_UI_") + tool.name.toUpper();
    QStringList candidates;
    const QString fromEnv = qEnvironmentVariable(envVar.toLatin1().constData());
    if (!fromEnv.isEmpty())
        candidates << fromEnv;
    const QString downloaded = path(QStringLiteral("bin/%1-%2").arg(tool.name, tool.version));
    if (QFileInfo::exists(downloaded))
        candidates << findBinaries(downloaded, tool.name);
    candidates << QStandardPaths::findExecutable(tool.name);

    for (const QString& binary : candidates) {
        if (binary.isEmpty() || !QFileInfo(binary).isExecutable())
            continue;
        QString home;
        if (tool.name == QLatin1String("grafana")) {
            const QString homeEnv = qEnvironmentVariable("OPENMETRICS_UI_GRAFANA_HOME");
            home = homeEnv.isEmpty() ? grafanaHomeFor(binary) : homeEnv;
            if (home.isEmpty())
                continue;
        }
        tool.binary = binary;
        tool.home = home;
        if (!binary.startsWith(downloaded))
            tool.version = QStringLiteral("(local)");
        return true;
    }
    return false;
}

void OpenmetricsUiBackend::ensureTool(Tool& tool, std::function<void()> next)
{
    if (locateTool(tool)) {
        next();
        return;
    }
    download(tool, std::move(next));
}

void OpenmetricsUiBackend::download(Tool& tool, std::function<void()> next)
{
    const QString os = osName();
    const QString arch = archName();
    QString url;
    QString archive;
    if (tool.name == QLatin1String("prometheus")) {
        archive = QStringLiteral("prometheus-%1.%2-%3.tar.gz").arg(tool.version, os, arch);
        url = QStringLiteral("https://github.com/prometheus/prometheus/releases/download/v%1/%2")
                  .arg(tool.version, archive);
    } else {
        archive = QStringLiteral("grafana-%1.%2-%3.%4")
                      .arg(tool.version, os, arch,
                           os == QLatin1String("windows") ? QStringLiteral("zip") : QStringLiteral("tar.gz"));
        url = QStringLiteral("https://dl.grafana.com/oss/release/%1").arg(archive);
    }

    const QString binDir = path(QStringLiteral("bin"));
    const QString archivePath = binDir + QLatin1Char('/') + archive;
    const QString stage = binDir + QStringLiteral("/%1-%2.partial").arg(tool.name, tool.version);
    const QString finalDir = binDir + QStringLiteral("/%1-%2").arg(tool.name, tool.version);
    QDir().mkpath(binDir);
    QDir(stage).removeRecursively();
    QFile::remove(archivePath);

    const QString label = tool.name == QLatin1String("grafana") ? QStringLiteral("Grafana")
                                                                : QStringLiteral("Prometheus");
    setState(QStringLiteral("downloading"));
    setStatusText(QStringLiteral("Downloading %1 %2").arg(label, tool.version));

    const int gen = m_generation;
    auto* curl = new QProcess(this);
    m_downloadProc = curl;
    curl->setProcessChannelMode(QProcess::MergedChannels);

    auto* progress = new QTimer(curl);
    progress->setInterval(1000);
    QObject::connect(progress, &QTimer::timeout, this, [this, archivePath, label, tool] {
        const qint64 mb = QFileInfo(archivePath).size() / (1024 * 1024);
        setStatusText(QStringLiteral("Downloading %1 %2 (%3 MB, first run only)")
                          .arg(label, tool.version).arg(mb));
    });
    progress->start();

    Tool* target = &tool;
    QObject::connect(curl, &QProcess::finished, this,
        [this, curl, gen, target, label, archivePath, stage, finalDir, next](int code, QProcess::ExitStatus status) {
            curl->deleteLater();
            if (gen != m_generation)
                return;
            if (status != QProcess::NormalExit || code != 0) {
                fail(QStringLiteral("Downloading %1 failed: %2")
                         .arg(label, QString::fromUtf8(curl->readAll()).trimmed()));
                return;
            }
            setStatusText(QStringLiteral("Unpacking %1").arg(label));
            QDir().mkpath(stage);
            auto* tar = new QProcess(this);
            m_downloadProc = tar;
            tar->setProcessChannelMode(QProcess::MergedChannels);
            QObject::connect(tar, &QProcess::finished, this,
                [this, tar, gen, target, label, archivePath, stage, finalDir, next](int tcode, QProcess::ExitStatus tstatus) {
                    tar->deleteLater();
                    if (gen != m_generation)
                        return;
                    QFile::remove(archivePath);
                    if (tstatus != QProcess::NormalExit || tcode != 0) {
                        fail(QStringLiteral("Unpacking %1 failed: %2")
                                 .arg(label, QString::fromUtf8(tar->readAll()).trimmed()));
                        return;
                    }
                    QDir(finalDir).removeRecursively();
                    if (!QDir().rename(stage, finalDir) || !locateTool(*target)) {
                        fail(QStringLiteral("%1 archive did not contain the expected binary").arg(label));
                        return;
                    }
                    next();
                });
            QObject::connect(tar, &QProcess::errorOccurred, this, [this, tar, gen](QProcess::ProcessError e) {
                if (e != QProcess::FailedToStart || gen != m_generation)
                    return;
                tar->deleteLater();
                fail(QStringLiteral("Cannot run tar to unpack the download"));
            });
            tar->start(QStringLiteral("tar"), {QStringLiteral("-xf"), archivePath, QStringLiteral("-C"), stage});
        });
    QObject::connect(curl, &QProcess::errorOccurred, this, [this, curl, gen, label](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart || gen != m_generation)
            return;
        curl->deleteLater();
        fail(QStringLiteral("Cannot run curl to download %1; put it on PATH or set OPENMETRICS_UI_%2")
                 .arg(label, label.toUpper()));
    });
    curl->start(QStringLiteral("curl"),
                {QStringLiteral("--fail"), QStringLiteral("--location"), QStringLiteral("--silent"),
                 QStringLiteral("--show-error"), QStringLiteral("--retry"), QStringLiteral("3"),
                 QStringLiteral("--output"), archivePath, url});
}

bool OpenmetricsUiBackend::writePrometheusConfig()
{
    QDir().mkpath(path(QStringLiteral("prometheus/data")));
    const QByteArray yml = QStringLiteral(
        "global:\n"
        "  scrape_interval: 5s\n"
        "  evaluation_interval: 5s\n"
        "scrape_configs:\n"
        "  - job_name: logos\n"
        "    static_configs:\n"
        "      - targets: [\"127.0.0.1:%1\"]\n"
        "  - job_name: prometheus\n"
        "    static_configs:\n"
        "      - targets: [\"127.0.0.1:%2\"]\n")
        .arg(m_metricsPort).arg(m_prometheusPort).toUtf8();
    return writeFile(path(QStringLiteral("prometheus/prometheus.yml")), yml);
}

bool OpenmetricsUiBackend::installDashboards(const QString& dir)
{
    QDir(dir).removeRecursively();
    QDir().mkpath(dir);
    QDirIterator it(QStringLiteral(":/dashboards"), {QStringLiteral("*.json")}, QDir::Files);
    bool any = false;
    while (it.hasNext()) {
        const QString src = it.next();
        QFile in(src);
        if (!in.open(QIODevice::ReadOnly) || !writeFile(dir + QLatin1Char('/') + QFileInfo(src).fileName(), in.readAll()))
            return false;
        any = true;
    }
    return any;
}

bool OpenmetricsUiBackend::writeGrafanaConfig()
{
    const QString root = path(QStringLiteral("grafana"));
    const QString prov = root + QStringLiteral("/provisioning");
    const QString dashboards = root + QStringLiteral("/dashboards");
    for (const char* sub : {"datasources", "dashboards", "plugins", "alerting"})
        QDir().mkpath(prov + QLatin1Char('/') + QLatin1String(sub));
    QDir().mkpath(root + QStringLiteral("/data"));
    if (!installDashboards(dashboards))
        return false;

    const QByteArray datasource = QStringLiteral(
        "apiVersion: 1\n"
        "datasources:\n"
        "  - name: Logos Prometheus\n"
        "    uid: logos-prometheus\n"
        "    type: prometheus\n"
        "    access: proxy\n"
        "    url: http://127.0.0.1:%1\n"
        "    isDefault: true\n"
        "    editable: false\n"
        "    jsonData:\n"
        "      timeInterval: 5s\n").arg(m_prometheusPort).toUtf8();

    const QByteArray provider = QStringLiteral(
        "apiVersion: 1\n"
        "providers:\n"
        "  - name: logos\n"
        "    folder: Logos\n"
        "    type: file\n"
        "    allowUiUpdates: true\n"
        "    updateIntervalSeconds: 30\n"
        "    options:\n"
        "      path: \"%1\"\n").arg(dashboards).toUtf8();

    const QByteArray ini = QStringLiteral(
        "[server]\n"
        "http_addr = 127.0.0.1\n"
        "http_port = %1\n"
        "[paths]\n"
        "data = %2/data\n"
        "logs = %2/data/log\n"
        "plugins = %2/data/plugins\n"
        "provisioning = %3\n"
        "[analytics]\n"
        "reporting_enabled = false\n"
        "check_for_updates = false\n"
        "check_for_plugin_updates = false\n"
        "feedback_links_enabled = false\n"
        "[security]\n"
        "allow_embedding = true\n"
        "disable_gravatar = true\n"
        "x_xss_protection = false\n"
        "admin_user = admin\n"
        "admin_password = admin\n"
        "[auth.anonymous]\n"
        "enabled = true\n"
        "[users]\n"
        "default_theme = dark\n"
        "viewers_can_edit = true\n"
        "[dashboards]\n"
        "default_home_dashboard_path = %4/logos-delivery.json\n"
        "[news]\n"
        "news_feed_enabled = false\n"
        "[plugins]\n"
        "preinstall_disabled = true\n"
        "[log]\n"
        "mode = console\n"
        "level = warn\n")
        .arg(m_grafanaPort).arg(root, prov, dashboards).toUtf8();

    return writeFile(prov + QStringLiteral("/datasources/logos.yaml"), datasource)
        && writeFile(prov + QStringLiteral("/dashboards/logos.yaml"), provider)
        && writeFile(root + QStringLiteral("/grafana.ini"), ini);
}

QProcess* OpenmetricsUiBackend::launch(const QString& name, const QString& program,
                                       const QStringList& args, const QString& workingDir)
{
    QDir().mkpath(path(QStringLiteral("logs")));
    auto* proc = new QProcess(this);
    proc->setProgram(program);
    proc->setArguments(args);
    proc->setWorkingDirectory(workingDir);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    const QString log = path(QStringLiteral("logs/%1.log").arg(name.toLower()));
    proc->setStandardOutputFile(log, QIODevice::Truncate);
#if defined(Q_OS_LINUX)
    proc->setChildProcessModifier([] { ::prctl(PR_SET_PDEATHSIG, SIGTERM); });
#endif

    const int gen = m_generation;
    QObject::connect(proc, &QProcess::finished, this, [this, proc, gen, name, log](int code, QProcess::ExitStatus) {
        proc->deleteLater();
        if (gen == m_generation)
            fail(QStringLiteral("%1 exited with code %2, see %3").arg(name).arg(code).arg(log));
    });
    QObject::connect(proc, &QProcess::errorOccurred, this, [this, gen, name, program](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart && gen == m_generation)
            fail(QStringLiteral("Cannot start %1 (%2)").arg(name, program));
    });

    proc->start();
    if (!proc->waitForStarted(10000)) {
        proc->deleteLater();
        return nullptr;
    }
    return proc;
}

void OpenmetricsUiBackend::waitHealthy(const QString& url, int attemptsLeft, std::function<void()> onReady)
{
    const int gen = m_generation;
    QNetworkReply* reply = m_net->get(localRequest(QUrl(url)));
    QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, url, attemptsLeft, gen, onReady] {
        reply->deleteLater();
        if (gen != m_generation)
            return;
        if (reply->error() == QNetworkReply::NoError) {
            onReady();
            return;
        }
        if (attemptsLeft % 20 == 0)
            note(QStringLiteral("waiting for %1: %2").arg(url, reply->errorString()));
        if (attemptsLeft <= 0) {
            fail(QStringLiteral("Timed out waiting for %1: %2").arg(url, reply->errorString()));
            return;
        }
        QTimer::singleShot(500, this, [this, url, attemptsLeft, onReady] {
            waitHealthy(url, attemptsLeft - 1, onReady);
        });
    });
}

void OpenmetricsUiBackend::query(const QString& promql, std::function<void(const QJsonArray&)> done)
{
    QUrl url(prometheusUrl() + QStringLiteral("/api/v1/query"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("query"), promql);
    url.setQuery(q);
    QNetworkReply* reply = m_net->get(localRequest(url));
    QObject::connect(reply, &QNetworkReply::finished, this, [reply, done] {
        reply->deleteLater();
        const QJsonObject body = QJsonDocument::fromJson(reply->readAll()).object();
        done(body.value(QStringLiteral("data")).toObject().value(QStringLiteral("result")).toArray());
    });
}

void OpenmetricsUiBackend::refreshSummary()
{
    if (prometheusUrl().isEmpty())
        return;

    struct Pending {
        QJsonObject delivery;
        QJsonArray modules;
        int left = 0;
    };
    auto pending = std::make_shared<Pending>();
    const int gen = m_generation;
    const QString sel = QStringLiteral("job=\"logos\",module=\"delivery_module\"");

    const QList<std::pair<QString, QString>> stats = {
        {QStringLiteral("peers"), QStringLiteral("libp2p_peers{%1}")},
        {QStringLiteral("relayPeers"), QStringLiteral("sum(logos_delivery_connected_peers{%1,protocol=~\".*/relay/.*\"})")},
        {QStringLiteral("messagesPerMin"), QStringLiteral("sum(rate(logos_delivery_node_messages_total{%1}[1m]))*60")},
        {QStringLiteral("relayInBps"), QStringLiteral("sum(rate(logos_delivery_relay_network_bytes_total{%1,direction=\"in\"}[1m]))*8")},
        {QStringLiteral("relayOutBps"), QStringLiteral("sum(rate(logos_delivery_relay_network_bytes_total{%1,direction=\"out\"}[1m]))*8")},
        {QStringLiteral("peerStore"), QStringLiteral("logos_delivery_peer_store_size{%1}")},
        {QStringLiteral("kadPeers"), QStringLiteral("kad_routing_table_peers{%1}")},
        {QStringLiteral("mixPool"), QStringLiteral("mix_pool_size{%1}")},
        {QStringLiteral("uptime"), QStringLiteral("time() - process_start_time_seconds{%1}")},
    };

    auto finishOne = [this, pending, gen] {
        if (--pending->left > 0 || gen != m_generation)
            return;
        QJsonObject out{{QStringLiteral("modules"), pending->modules}};
        if (pending->delivery.contains(QStringLiteral("version")))
            out.insert(QStringLiteral("delivery"), pending->delivery);
        setSummary(QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact)));
    };

    pending->left = int(stats.size()) + 2;
    for (const auto& [key, expr] : stats) {
        query(expr.arg(sel), [pending, key, finishOne](const QJsonArray& result) {
            if (!result.isEmpty()) {
                const QJsonArray value = result.first().toObject().value(QStringLiteral("value")).toArray();
                pending->delivery.insert(key, value.at(1).toString().toDouble());
            }
            finishOne();
        });
    }
    query(QStringLiteral("logos_delivery_version{%1}").arg(sel), [pending, finishOne](const QJsonArray& result) {
        if (!result.isEmpty())
            pending->delivery.insert(QStringLiteral("version"),
                result.first().toObject().value(QStringLiteral("metric")).toObject().value(QStringLiteral("version")));
        finishOne();
    });
    query(QStringLiteral("count by (module) ({job=\"logos\",module!=\"\"})"), [pending, finishOne](const QJsonArray& result) {
        for (const QJsonValue& r : result) {
            const QJsonObject o = r.toObject();
            pending->modules.append(QJsonObject{
                {QStringLiteral("name"), o.value(QStringLiteral("metric")).toObject().value(QStringLiteral("module"))},
                {QStringLiteral("series"), o.value(QStringLiteral("value")).toArray().at(1).toString().toInt()}});
        }
        finishOne();
    });
}
