#pragma once

#include <QHash>
#include <QJsonArray>
#include <QList>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QTimer>

#include <functional>

#include "rep_openmetrics_ui_source.h"
#include "logos_ui_plugin_context.h"

class QNetworkAccessManager;

/**
 * @brief Backend of the Metrics view: runs a local Prometheus + Grafana stack
 *        over the openmetrics module.
 *
 * On context ready it
 *   - discovers every ready module through `modules_state`, introspects which
 *     metrics convention each implements (`collectOpenMetricsText()` or
 *     `collectMetrics()`), and (re)starts `openmetrics` with that set;
 *   - resolves Prometheus and Grafana binaries (env override, previous
 *     download, PATH, else downloads the pinned upstream release);
 *   - writes their configs into the data directory, provisions the bundled
 *     dashboards and a Prometheus datasource, and supervises both processes.
 *
 * State is reported through the `.rep` PROPs; `state` is one of
 * `starting`, `downloading`, `running`, `stopped`, `error`.
 */
class OpenmetricsUiBackend : public OpenmetricsUiSimpleSource,
                             public LogosUiPluginContext
{
public:
    OpenmetricsUiBackend();
    ~OpenmetricsUiBackend() override;

    bool restart() override;
    bool stop() override;
    bool rescan() override;
    bool openDashboard(QString uid) override;

protected:
    void onContextReady() override;
    LogosShutdown aboutToUnload() override;

private:
    struct Tool {
        QString name;
        QString version;
        QString binary;
        QString home;
    };

    struct Source {
        QString name;
        QString format;
        bool operator==(const Source& o) const { return name == o.name && format == o.format; }
    };

    struct Probe {
        qint64 pid = -1;
        QString format;
    };

    void startStack();
    void stopStack(bool stopOpenmetrics = true);
    void fail(const QString& message);
    void note(const QString& message);

    void discover();
    QJsonArray listModules();
    QString probeFormat(const QString& module);
    bool applySources(const QList<Source>& sources);

    void ensureTool(Tool& tool, std::function<void()> next);
    bool locateTool(Tool& tool) const;
    void download(Tool& tool, std::function<void()> next);

    bool writePrometheusConfig();
    bool writeGrafanaConfig();
    bool installDashboards(const QString& dir);
    QProcess* launch(const QString& name, const QString& program, const QStringList& args,
                     const QString& workingDir);
    void waitHealthy(const QString& url, int attemptsLeft, std::function<void()> onReady);
    void refreshSummary();
    void query(const QString& promql, std::function<void(const QJsonArray&)> done);

    static quint16 pickPort(quint16 preferred);
    QString path(const QString& relative) const;

    QString m_dataDir;
    quint16 m_metricsPort = 0;
    quint16 m_prometheusPort = 0;
    quint16 m_grafanaPort = 0;
    int m_generation = 0;

    Tool m_prometheus;
    Tool m_grafana;

    QPointer<QProcess> m_prometheusProc;
    QPointer<QProcess> m_grafanaProc;
    QPointer<QProcess> m_downloadProc;

    QTimer m_discoveryTimer;
    QTimer m_summaryTimer;
    QList<Source> m_sources;
    bool m_openmetricsRunning = false;
    QHash<QString, Probe> m_probes;
    QString m_lastListing;

    QNetworkAccessManager* m_net = nullptr;
};
