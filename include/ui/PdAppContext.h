#pragma once

#include "core/PdDownloadManager.h"
#include "core/PdGguf.h"
#include "core/PdHardwareMonitor.h"
#include "core/PdHfClient.h"
#include "core/PdLaunchConfig.h"
#include "core/PdLlamaUpdater.h"
#include "core/PdServerProcess.h"

#include <QObject>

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

	PdModelScan scan;
	bool scanning = false;
	bool rescanPending = false; // asked for while a scan ran
	PdLlamaInstall llama;
	PdLaunchConfig activeConfig; // what the Launch page currently shows / runs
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

  signals:
	void modelsChanged();
	void llamaChanged();
	void activeConfigChanged();
	void showPage(const QString& name);
	void configureModel(const QString& modelId);
	// sidebar quick start: the Launch page starts the server with its settings (no page switch),
	// the Coding tools page opens its selected tool
	void requestServerStart();
	void requestToolStart(int session, const QString& dir); // PdSession, project folder
	void toolSelectionChanged();
	void showWebActivity();
};
