#include "ui/PdAppContext.h"

#include "core/PdPlanner.h"
#include "core/PdSettings.h"
#include "core/PdWebTools.h"
#include "ui/PdMakerIcons.h"

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTimer>
#include <QtConcurrent>

PdAppContext::PdAppContext(QObject* parent) : QObject(parent) {
	hw = new PdHardwareMonitor(this);
	server = new PdServerProcess(this);
	hf = new PdHfClient(this);
	downloads = new PdDownloadManager(this);
	updater = new PdLlamaUpdater(this);
	appUpdater = new PdAppUpdater(this);
	gateway = new PdGateway(this);
	icons = new PdMakerIcons(this);
	hf->setToken(PdSettings::hfToken());
	downloads->setToken(PdSettings::hfToken());
	// remember real speed per model; short replies are too noisy to count
	connect(server, &PdServerProcess::speedMeasured, this, [this](const PdSpeedSample& sp) {
		if (sp.genTokens >= 32 && !runningConfig.modelPath.isEmpty())
			PdSettings::setMeasuredTps(runningConfig.modelPath, sp.genTps);
	});
	connect(server, &PdServerProcess::stateChanged, this, &PdAppContext::onServerState);
	connect(gateway, &PdGateway::loadRequested, this, &PdAppContext::onLoadRequested);
	connect(gateway, &PdGateway::idleTimeout, this, [this] {
		if (server->state() != PdServerProcess::State::Running || benchmarking)
			return;
		server->appendNote(tr("Unloaded after %n minute(s) without requests. The next request loads the model again.",
							  nullptr, PdSettings::idleUnloadMinutes()));
		server->stop();
	});
	connect(gateway, &PdGateway::effortApplied, this, [this](const QString& level) {
		server->appendNote(level == QLatin1String("off") ? tr("Requests now run without thinking (asked for by the client).")
														 : tr("Requests now run at reasoning effort %1 (asked for by the client).").arg(level));
	});
	connect(this, &PdAppContext::modelsChanged, this, [this] {
		if (!scanning)
			m_scannedOnce = true;
		updateGatewayModels();
		maybeAutoStart();
	});
	connect(this, &PdAppContext::llamaChanged, this, &PdAppContext::maybeAutoStart);
	connect(this, &PdAppContext::activeConfigChanged, this, &PdAppContext::applyBackgroundSettings);
}

QString PdAppContext::defaultAlias(const PdLocalModel& m) {
	return (m.summary.name.isEmpty() ? m.displayName : m.summary.name).toLower().replace(' ', '-');
}

bool PdAppContext::projectorFits(const PdLocalModel& model, const PdLocalModel& projector) {
	// a projector hands the text model vectors of its own size (or a multiple, with deepstack layers)
	const int dim = projector.summary.projectionDim;
	const int embd = model.summary.nEmbd;
	return model.projectorFiles.contains(projector.id, Qt::CaseInsensitive) ||
		   (dim > 0 && embd > 0 && dim % embd == 0);
}

bool PdAppContext::tableFits(const PdLocalModel& model, const PdLocalModel& table) {
	// a table file belongs to one split set: the tensor count of the whole set is written in both
	return model.sidecarFiles.contains(table.id, Qt::CaseInsensitive) ||
		   (table.summary.splitTensors > 0 && table.summary.splitTensors == model.summary.splitTensors);
}

void PdAppContext::dropMismatched(PdLaunchConfig& cfg, const PdLocalModel& m) const {
	if (!cfg.mmprojPath.isEmpty())
		if (const PdLocalModel* p = model(cfg.mmprojPath); p && !projectorFits(m, *p))
			cfg.mmprojPath.clear();
	cfg.pleFiles.removeIf([&](const QString& f) {
		for (const auto& t : scan.sidecars)
			if (t.id.compare(f, Qt::CaseInsensitive) == 0)
				return !tableFits(m, t);
		return false; // not one Paddock knows: the user's own choice
	});
}

PdHardwareSnapshot PdAppContext::planningSnapshot() const {
	PdHardwareSnapshot s = hw->snapshot();
	if (!server->isActive())
		return s;
	if (baselineGpuUsed.size() == s.gpus.size())
		for (int i = 0; i < s.gpus.size(); ++i)
			s.gpus[i].vramUsed = baselineGpuUsed[i];
	if (baselineRamAvail >= 0)
		s.mem.availPhys = baselineRamAvail;
	if (baselineCommitAvail >= 0)
		s.mem.commitAvail = baselineCommitAvail;
	return s;
}

PdLaunchConfig PdAppContext::configFor(const PdLocalModel& m) const {
	PdLaunchConfig c;
	if (PdSettings::hasLaunchConfig(m.id)) {
		c = PdSettings::launchConfig(m.id);
	} else {
		c = PdPlanner::recommend(m, planningSnapshot(), PdSettings::serverDefaults(), nullptr, PdProfile::Balanced);
		c.profile = PdPlanner::profileToString(PdProfile::Balanced);
	}
	c.modelPath = m.id;
	if (c.alias.isEmpty())
		c.alias = defaultAlias(m);
	dropMismatched(c, m);
	return c;
}

QString PdAppContext::publicUrl() const {
	return (server->isActive() ? runningConfig : activeConfig).baseUrl();
}

QString PdAppContext::statusText() const {
	const QString name = runningConfig.alias.isEmpty() ? activeModelName : runningConfig.alias;
	switch (server->state()) {
	case PdServerProcess::State::Starting:
		return tr("Loading %1…").arg(name);
	case PdServerProcess::State::Running:
		return tr("Running · %1").arg(name);
	case PdServerProcess::State::Stopping:
		return tr("Stopping…");
	case PdServerProcess::State::Crashed:
		return tr("Exited with error");
	case PdServerProcess::State::Stopped:
		break;
	}
	if (gateway->isListening() && gateway->armed())
		return tr("Idle · loads the model on the next request");
	return tr("Stopped");
}

bool PdAppContext::startServer(const PdLaunchConfig& cfg, QString* error) {
	const QString exe = PdSettings::llamaServerExe();
	if (exe.isEmpty() || !QFileInfo::exists(exe)) {
		if (error)
			*error = tr("llama-server.exe was not found. Choose the llama.cpp folder in Settings.");
		return false;
	}
	if (server->isActive()) {
		if (error)
			*error = tr("llama-server is already running.");
		return false;
	}
	const auto& snap = hw->snapshot();
	baselineGpuUsed.clear();
	for (const auto& g : snap.gpus)
		baselineGpuUsed << g.vramUsed;
	baselineRamAvail = snap.mem.availPhys;
	baselineCommitAvail = snap.mem.commitAvail;
	if (cfg.webAccess && !PdWebTools::writeConfig(error))
		return false;
	applyBackgroundSettings(); // the listener on this config's port, when it changed
	PdLaunchConfig run = cfg;
	m_backendPort = 0;
	if (gateway->isListening()) {
		// llama-server gets a private port on this PC only; clients use the gateway's
		QTcpServer probe;
		if (probe.listen(QHostAddress::LocalHost, 0)) {
			m_backendPort = probe.serverPort();
			probe.close();
			run.host = QStringLiteral("127.0.0.1");
			run.port = m_backendPort;
		}
	}
	runningConfig = cfg;
	gateway->setArmed(true);
	server->start(exe, run.buildArgs(), run.baseUrl());
	return true;
}

void PdAppContext::restartServer() {
	const PdLaunchConfig cfg = runningConfig.modelPath.isEmpty() ? activeConfig : runningConfig;
	if (server->isActive()) {
		m_pendingStart = cfg;
		m_hasPendingStart = true;
		server->stop();
		return;
	}
	QString err;
	if (!startServer(cfg, &err))
		emit notify(tr("llama-server"), err, true);
}

bool PdAppContext::loadModel(const QString& key, QString* error) {
	QString id = key;
	if (id.isEmpty())
		id = server->isActive() ? runningConfig.modelPath
								: (activeConfig.modelPath.isEmpty() ? PdSettings::lastModel() : activeConfig.modelPath);
	const PdLocalModel* m = model(id);
	if (!m) {
		if (error)
			*error = tr("No model is chosen in Paddock. Pick one on its Launch page.");
		return false;
	}
	if (server->isActive() && runningConfig.modelPath.compare(m->id, Qt::CaseInsensitive) == 0) {
		if (server->state() == PdServerProcess::State::Running && m_backendPort)
			gateway->setBackendReady(m_backendPort, runningConfig.modelPath);
		return true; // already loading or loaded
	}
	const bool shown = activeConfig.modelPath.compare(m->id, Qt::CaseInsensitive) == 0;
	const PdLaunchConfig cfg = shown ? activeConfig : configFor(*m);

	// the same pre-flight check as the Launch page; nobody is there to say "start anyway"
	PdPlannerInput in;
	in.model = m;
	in.cfg = cfg;
	in.hw = &hw->snapshot();
	in.llamaExe = PdSettings::llamaServerExe();
	in.serverRunning = server->isActive();
	in.baselineGpuUsed = baselineGpuUsed;
	in.baselineRamAvail = baselineRamAvail;
	in.baselineCommitAvail = baselineCommitAvail;
	const PdPlan plan = PdPlanner::plan(in);
	if (plan.hasErrors()) {
		QStringList errs;
		for (const auto& c : plan.checks)
			if (c.level == PdCheck::Level::Error)
				errs << c.title;
		if (error)
			*error = tr("Paddock did not load %1: %2. Open Paddock's Launch page to check the settings.")
						 .arg(cfg.alias, errs.join(QStringLiteral("; ")));
		return false;
	}
	if (!shown)
		emit followModel(m->id);
	if (server->isActive()) {
		server->appendNote(tr("A request asked for %1: switching models.").arg(cfg.alias));
		m_pendingStart = cfg;
		m_hasPendingStart = true;
		server->stop();
		return true;
	}
	return startServer(cfg, error);
}

void PdAppContext::onLoadRequested(const QString& key) {
	if (benchmarking)
		return; // the gateway's hold answers
	QString err;
	const bool idle = !server->isActive();
	if (!loadModel(key, &err)) {
		gateway->failWaiting(err);
		emit notify(tr("Model not loaded"), err, true);
		return;
	}
	if (idle)
		emit notify(tr("Loading %1").arg(runningConfig.alias), tr("A program asked for the model."), false);
}

void PdAppContext::onServerState(PdServerProcess::State st) {
	switch (st) {
	case PdServerProcess::State::Starting:
		gateway->setBackendLoading(runningConfig.modelPath);
		break;
	case PdServerProcess::State::Running:
		if (m_backendPort)
			gateway->setBackendReady(m_backendPort, runningConfig.modelPath);
		break;
	case PdServerProcess::State::Stopping:
		// requests wait instead of reaching a server on its way out; they load it again once it is gone
		gateway->setBackendLoading(runningConfig.modelPath);
		break;
	case PdServerProcess::State::Stopped:
		if (m_hasPendingStart) {
			m_hasPendingStart = false;
			gateway->setBackendGone(); // keeps the waiting requests: the next model is on its way
			// give the driver a moment to hand the VRAM back before the next model plans and loads
			QTimer::singleShot(1500, this, [this, cfg = m_pendingStart] {
				QString err;
				if (!server->isActive() && !startServer(cfg, &err)) {
					gateway->failWaiting(err);
					emit notify(tr("Model not loaded"), err, true);
				}
			});
			break;
		}
		gateway->setBackendGone();
		applyBackgroundSettings(); // listener changes that waited for the server
		emit gatewayChanged();
		break;
	case PdServerProcess::State::Crashed: {
		m_hasPendingStart = false;
		const QString why = tr("llama-server stopped with an error while running %1. Open Paddock's Server page "
							   "to see why; requests load a model again once you start it there.")
								.arg(runningConfig.alias);
		gateway->setBackendGone(why);
		disarm(why);
		applyBackgroundSettings();
		emit notify(tr("llama-server crashed"), why, true);
		break;
	}
	}
}

void PdAppContext::disarm(const QString& reason) {
	gateway->setArmed(false, reason);
	emit gatewayChanged();
}

void PdAppContext::setBenchmarking(bool on) {
	benchmarking = on;
	gateway->setHold(on ? tr("Paddock is running a benchmark. Try again when it is done.") : QString());
	if (!on)
		gateway->setArmed(true); // a setting that crashed during the test says nothing about the normal one
	emit gatewayChanged();
}

QString PdAppContext::aliasOf(const PdLocalModel& m) const {
	if (m.id.compare(activeConfig.modelPath, Qt::CaseInsensitive) == 0 && !activeConfig.alias.isEmpty())
		return activeConfig.alias;
	const QString saved = PdSettings::hasLaunchConfig(m.id) ? PdSettings::launchConfig(m.id).alias : QString();
	return saved.isEmpty() ? defaultAlias(m) : saved;
}

bool PdAppContext::setAlias(const QString& modelId, const QString& alias, QString* error) {
	const PdLocalModel* m = model(modelId);
	const QString a = alias.trimmed();
	if (!m)
		return false;
	if (a.isEmpty() || a.contains(QRegularExpression(QStringLiteral("\\s")))) {
		if (error)
			*error = tr("An alias is one word without spaces, like qwen-coder.");
		return false;
	}
	for (const auto& o : scan.models)
		if (o.kind == PdModelKind::Model && o.id.compare(m->id, Qt::CaseInsensitive) != 0 &&
			aliasOf(o).compare(a, Qt::CaseInsensitive) == 0) {
			if (error)
				*error = tr("%1 already uses the alias %2.").arg(o.displayName, a);
			return false;
		}
	PdLaunchConfig c = configFor(*m);
	c.alias = a;
	PdSettings::setLaunchConfig(m->id, c);
	emit modelSettingsChanged(m->id);
	updateGatewayModels();
	return true;
}

void PdAppContext::updateGatewayModels() {
	QList<PdGatewayModel> list;
	const bool all = PdSettings::switchModels();
	for (const auto& m : scan.models) {
		if (m.kind != PdModelKind::Model || m.missingParts > 0)
			continue;
		if (!all && m.id.compare(activeConfig.modelPath, Qt::CaseInsensitive) != 0)
			continue;
		PdGatewayModel g;
		g.key = m.id;
		g.alias = aliasOf(m);
		g.efforts = m.summary.reasoningEfforts;
		g.thinkingToggle = m.summary.thinkingToggle;
		for (const QString& n : {g.alias, m.displayName, QFileInfo(m.id).completeBaseName()})
			if (!n.isEmpty() && !g.names.contains(n.toLower()))
				g.names << n.toLower();
		list << g;
	}
	gateway->setModels(list);
}

void PdAppContext::applyBackgroundSettings() {
	gateway->setIdleMinutes(PdSettings::idleUnloadMinutes());
	gateway->setSwitching(PdSettings::switchModels());
	const PdLaunchConfig d = activeConfig.modelPath.isEmpty() ? PdSettings::serverDefaults() : activeConfig;
	gateway->setApiKey(d.apiKey);
	updateGatewayModels();
	if (server->isActive())
		return; // llama-server runs behind the current listener, or on the port itself
	const bool want = PdSettings::loadOnDemand();
	if (!want) {
		if (gateway->isListening()) {
			gateway->close();
			emit gatewayChanged();
		}
		m_gatewayError.clear();
		return;
	}
	if (gateway->isListening() && gateway->host() == d.host && gateway->port() == d.port)
		return;
	QString err;
	const bool ok = gateway->listen(d.host, d.port, &err);
	const QString before = m_gatewayError;
	m_gatewayError = ok ? QString() : err;
	if (ok || before != m_gatewayError)
		emit gatewayChanged();
}

void PdAppContext::maybeAutoStart() {
	if (m_autoStartDone || !m_scannedOnce || !llama.exists)
		return;
	m_autoStartDone = true;
	if (!PdSettings::startServerOnLaunch() || server->isActive())
		return;
	QTimer::singleShot(1000, this, [this] {
		QString err;
		if (!server->isActive() && !loadModel(QString(), &err))
			emit notify(tr("Server not started"), err, true);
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

PdMaker PdAppContext::makerOf(const PdLocalModel& m) {
	return PdMakers::forModel(m.summary.name.isEmpty() ? m.displayName : m.summary.name, m.summary.arch,
							  m.summary.baseOrg);
}
