#include "ui/PdAppContext.h"

#include "core/PdSettings.h"

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QtConcurrent>

PdAppContext::PdAppContext(QObject* parent) : QObject(parent) {
	hw = new PdHardwareMonitor(this);
	server = new PdServerProcess(this);
	hf = new PdHfClient(this);
	downloads = new PdDownloadManager(this);
	updater = new PdLlamaUpdater(this);
	hf->setToken(PdSettings::hfToken());
	downloads->setToken(PdSettings::hfToken());
	// remember real speed per model; short replies are too noisy to count
	connect(server, &PdServerProcess::speedMeasured, this, [this](const PdSpeedSample& sp) {
		if (sp.genTokens >= 32 && !activeConfig.modelPath.isEmpty())
			PdSettings::setMeasuredTps(activeConfig.modelPath, sp.genTps);
	});
}

const PdLocalModel* PdAppContext::model(const QString& id) const {
	for (const auto& m : scan.models)
		if (m.id.compare(id, Qt::CaseInsensitive) == 0)
			return &m;
	return nullptr;
}

QStringList PdAppContext::effectiveModelDirs() const {
	QStringList dirs = PdSettings::modelDirs();
	if (dirs.isEmpty()) {
		if (!PdSettings::llamaDir().isEmpty())
			dirs << QDir(PdSettings::llamaDir()).filePath("models");
		if (!PdSettings::downloadDir().isEmpty())
			dirs << PdSettings::downloadDir();
	}
	return dirs;
}

void PdAppContext::rescanModels() {
	if (scanning) {
		rescanPending = true; // folders may have changed since it started
		return;
	}
	scanning = true;
	emit modelsChanged();
	auto* w = new QFutureWatcher<PdModelScan>(this);
	connect(w, &QFutureWatcher<PdModelScan>::finished, this, [this, w] {
		scan = w->result();
		w->deleteLater();
		scanning = false;
		emit modelsChanged();
		if (rescanPending) {
			rescanPending = false;
			rescanModels();
		}
	});
	w->setFuture(QtConcurrent::run([dirs = effectiveModelDirs()] { return pdScanModelDirs(dirs); }));
}

void PdAppContext::refreshLlama() {
	auto* w = new QFutureWatcher<PdLlamaInstall>(this);
	connect(w, &QFutureWatcher<PdLlamaInstall>::finished, this, [this, w] {
		llama = w->result();
		w->deleteLater();
		emit llamaChanged();
	});
	w->setFuture(QtConcurrent::run([dir = PdSettings::llamaDir()] { return PdLlamaUpdater::inspect(dir); }));
}

void PdAppContext::ensureDefaults() {
	if (PdSettings::llamaDir().isEmpty()) {
		const QString found = PdLlamaUpdater::findLlamaDir();
		if (!found.isEmpty())
			PdSettings::setLlamaDir(found);
	}
	if (PdSettings::downloadDir().isEmpty() && hw->snapshot().staticReady) {
		// the roomiest SSD volume, never the system drive if another one exists
		const PdVolumeInfo* best = nullptr;
		for (const auto& v : hw->snapshot().storage.volumes) {
			const PdDiskInfo* d = nullptr;
			for (const auto& disk : hw->snapshot().storage.disks)
				if (disk.number == v.diskNumber)
					d = &disk;
			if (d && d->media == "HDD")
				continue;
			const bool system = v.root.startsWith(QDir::rootPath().left(2), Qt::CaseInsensitive) ||
								v.root.startsWith("C:", Qt::CaseInsensitive);
			const qint64 score = v.freeBytes / (system ? 4 : 1);
			if (!best || score > best->freeBytes / (best->root.startsWith("C:", Qt::CaseInsensitive) ? 4 : 1))
				best = &v;
		}
		if (best)
			PdSettings::setDownloadDir(best->root + "LLM-Models");
	}
}
