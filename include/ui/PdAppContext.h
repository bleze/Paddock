#pragma once

#include "core/PdAppUpdater.h"
#include "core/PdDownloadManager.h"
#include "core/PdGateway.h"
#include "core/PdGguf.h"
#include "core/PdGpuWatch.h"
#include "core/PdHardwareMonitor.h"
#include "core/PdHfClient.h"
#include "core/PdLaunchConfig.h"
#include "core/PdLlamaUpdater.h"
#include "core/PdMakers.h"
#include "core/PdServerProcess.h"

#include <QMap>
#include <QObject>

class PdMakerIcons;

// Shared state handed to every page.
class PdAppContext : public QObject {
	Q_OBJECT
  public:
	explicit PdAppContext(QObject* parent = nullptr);

	PdHardwareMonitor* hw = nullptr;
	PdServerProcess* server = nullptr;
	PdHfClient* hf = nullptr;
	PdDownloadManager* downloads = nullptr;
	PdLlamaUpdater* updater = nullptr;
	PdAppUpdater* appUpdater = nullptr; // Paddock's own releases
	PdMakerIcons* icons = nullptr; // makers' avatars (Qwen, OpenAI, ...) for models and repositories
	PdGateway* gateway = nullptr; // Paddock's listener on the server port (load on demand, idle unload)
	PdGpuWatch* gpuWatch = nullptr; // whether another program (a game) is using the GPU
	// Requests load no model for now, because the user said so (tray) or another program uses the GPU. A model
	// that is loaded finishes its replies and is unloaded. Starting one in Paddock itself still works, and ends it.
	[[nodiscard]] bool paused() const { return !m_pauseReason.isEmpty(); }
	[[nodiscard]] bool pausedByUser() const { return m_userPause; }
	void setPausedByUser(bool on);
	void updatePause();
	// stopping llama-server only unloads the model: the next request loads it again
	[[nodiscard]] bool loadsOnDemand() const { return gateway->isListening() && gateway->armed(); }

	PdModelScan scan;
	bool scanning = false;
	bool rescanPending = false; // asked for while a scan ran
	PdLlamaInstall llama;
	PdLaunchConfig activeConfig;  // what the Configure page currently shows
	PdLaunchConfig runningConfig; // what the server that runs or loads was started with (public host/port)
	bool benchmarking = false;	  // the Benchmark page has the server
	QString activeModelName;

	// memory baselines captured right before launching, so plans stay meaningful
	// while our own server occupies VRAM and RAM
	QList<qint64> baselineGpuUsed; // VRAM in use per GPU (hardware order) before our server started
	qint64 baselineRamAvail = -1;
	qint64 baselineCommitAvail = -1;

	[[nodiscard]] const PdLocalModel* model(const QString& id) const;
	[[nodiscard]] QStringList effectiveModelDirs() const;
	void rescanModels();
	void refreshLlama();
	void ensureDefaults(); // pick llama dir / download dir on first run

	// Starts llama-server with cfg, behind the gateway when it listens. Asks nothing: pre-flight checks
	// are the caller's business.
	bool startServer(const PdLaunchConfig& cfg, QString* error);
	// stop and start again with the same settings
	void restartServer();
	// Loads a model for a request or at startup: its saved settings, pre-flight checked, replacing the
	// running model when it is another one. key = model id; empty = the one on the Configure page.
	bool loadModel(const QString& key, QString* error);
	// Frees one model; others loaded next to it keep running.
	void stopModel(const QString& modelId);
	// The words for these two actions, the same on every button and menu
	[[nodiscard]] static QString startText() { return tr("Start model"); }
	[[nodiscard]] QString stopText() const { return loadedConfigs().size() > 1 ? tr("Stop all models") : tr("Stop model"); }
	[[nodiscard]] QString stopToolTip() const;
	// the model's saved settings, or the Balanced recommendation when it has none
	[[nodiscard]] PdLaunchConfig configFor(const PdLocalModel& m) const;
	[[nodiscard]] static QString defaultAlias(const PdLocalModel& m);
	// whether a vision projector / table file (--ple) belongs with this model; others make it fail to load
	[[nodiscard]] static bool projectorFits(const PdLocalModel& model, const PdLocalModel& projector);
	[[nodiscard]] static bool tableFits(const PdLocalModel& model, const PdLocalModel& table);
	// drops a projector or table file of another model from cfg (settings saved before Paddock checked)
	void dropMismatched(PdLaunchConfig& cfg, const PdLocalModel& m) const;
	// hardware as it was before our own llama-server started (its memory is not "other programs")
	[[nodiscard]] PdHardwareSnapshot planningSnapshot() const;
	// where clients reach the server (the gateway's or llama-server's own address)
	[[nodiscard]] QString publicUrl() const;
	// "Running · qwen", "Idle · loads on the next request", ...
	[[nodiscard]] QString statusText() const;
	// listener, idle time and model switching after a settings change; listener changes wait while a
	// server runs
	void applyBackgroundSettings();
	[[nodiscard]] QString gatewayError() const { return m_gatewayError; }
	// models run through llama.cpp's router (llama-server without -m) when one is loaded next
	[[nodiscard]] bool routerWanted() const;
	// loading, loaded or sleeping while this model is in memory or on its way; empty otherwise
	[[nodiscard]] QString loadState(const QString& modelId) const;
	// the configs of the models loaded now (one, or several through the router)
	[[nodiscard]] QList<PdLaunchConfig> loadedConfigs() const;
	// a request must not start the server again until the user does (watchdog, crash)
	void disarm(const QString& reason);
	void setBenchmarking(bool on);
	// the name clients ask for a model by; empty error = saved. Unique among this PC's models.
	bool setAlias(const QString& modelId, const QString& alias, QString* error);
	// the alias a model answers to now (saved, shown on the Configure page, or the default)
	[[nodiscard]] QString aliasOf(const PdLocalModel& m) const;
	// who made the model (for its icon)
	[[nodiscard]] static PdMaker makerOf(const PdLocalModel& m);

  signals:
	void modelsChanged();
	void llamaChanged();
	void activeConfigChanged();
	void showPage(const QString& name);
	void configureModel(const QString& modelId);
	void benchmarkModel(const QString& modelId); // open the Benchmark page with this model picked
	// sidebar quick start: the Configure page starts the server with its settings (no page switch),
	// the Coding tools page opens its selected tool
	void requestServerStart();
	void requestToolStart(int session, const QString& dir); // PdSession, project folder
	void toolSelectionChanged();
	void showWebActivity();
	// a message for the tray when the window is hidden (warning: show it even when it isn't)
	void notify(const QString& title, const QString& text, bool warning);
	// a request switched models: the Configure page shows the one now loading
	void followModel(const QString& modelId);
	void gatewayChanged();
	// a model's saved launch settings changed outside the Configure page (its alias on the Models page)
	void modelSettingsChanged(const QString& modelId);

  private:
	void onServerState(PdServerProcess::State st);
	void onLoadRequested(const QString& key);
	void onRoutedStatus(const QString& id, const QString& status, bool failed, int exitCode);
	bool startRouted(const PdLaunchConfig& cfg, QString* error);
	void writePreset();
	[[nodiscard]] QStringList corsArgs(const PdLaunchConfig& cfg) const;
	[[nodiscard]] QString routerIdOf(const QString& modelPath) const;
	void updateGatewayModels();
	void maybeAutoStart();
	void unloadIdle(const QString& key, const QString& note);
	void freeGpu(); // while paused: unload what isn't answering a request
	// a start that waited for the GPU to be free of the old model, and no longer has to happen
	bool dropPausedStart();

	QString m_pauseReason;
	bool m_userPause = false;
	bool m_startedAnyway = false;	// the user started a model while another program used the GPU
	bool m_loadForRequest = false; // the start under way was asked for by a program, not by the user

	PdLaunchConfig m_pendingStart; // started once the running server has stopped
	bool m_hasPendingStart = false;
	QString m_backendKey;	   // llama-server's API key behind the gateway: new each run, never shown to clients
	quint16 m_backendPort = 0; // llama-server's private port behind the gateway
	quint16 m_routerPort = 0;  // the router's, in router mode
	QMap<QString, PdLaunchConfig> m_routed; // router mode: models loaded or loading, by router id
	QStringList m_evicting; // router ids unloading to make room for m_pendingStart
	QString m_gatewayError;
	bool m_scannedOnce = false;
	bool m_autoStartDone = false;
};
