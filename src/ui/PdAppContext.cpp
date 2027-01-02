#include "ui/PdAppContext.h"

#include "core/PdPlanner.h"
#include "core/PdSettings.h"
#include "core/PdWebTools.h"
#include "ui/PdMakerIcons.h"

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTcpServer>
#include <QTimer>
#include <QtConcurrent>

#include <algorithm>

PdAppContext::PdAppContext(QObject* parent) : QObject(parent) {
	hw = new PdHardwareMonitor(this);
	server = new PdServerProcess(this);
	hf = new PdHfClient(this);
	downloads = new PdDownloadManager(this);
	updater = new PdLlamaUpdater(this);
	appUpdater = new PdAppUpdater(this);
	gateway = new PdGateway(this);
	icons = new PdMakerIcons(this);
	for (int i = 0; i < 4; ++i)
		m_backendKey += QString::number(QRandomGenerator::system()->generate64(), 16).rightJustified(16, '0');
	server->setRouterKey(m_backendKey);
	hf->setToken(PdSettings::hfToken());
	downloads->setToken(PdSettings::hfToken());
	// remember real speed per model; short replies are too noisy to count
	connect(server, &PdServerProcess::speedMeasured, this, [this](const PdSpeedSample& sp) {
		const QString path = sp.model.isEmpty() ? runningConfig.modelPath : m_routed.value(sp.model).modelPath;
		if (sp.genTokens >= 32 && !path.isEmpty())
			PdSettings::setMeasuredTps(path, sp.genTps);
	});
	connect(server, &PdServerProcess::stateChanged, this, &PdAppContext::onServerState);
	connect(server, &PdServerProcess::routedStatusChanged, this, &PdAppContext::onRoutedStatus);
	connect(gateway, &PdGateway::loadRequested, this, &PdAppContext::onLoadRequested);
	connect(gateway, &PdGateway::idleTimeout, this, [this](const QString& key) {
		if (!server->isActive() || benchmarking)
			return;
		const QString id = routerIdOf(key);
		unloadIdle(key, server->isRouted() && !id.isEmpty()
							? tr("%1 unloaded after %n minute(s) without requests. The next request loads it again.",
								 nullptr, PdSettings::idleUnloadMinutes())
								  .arg(id)
							: tr("Unloaded after %n minute(s) without requests. The next request loads the model again.",
								 nullptr, PdSettings::idleUnloadMinutes()));
	});
	gpuWatch = new PdGpuWatch(this);
	gpuWatch->setOwnPids([this] { return server->processIds(); });
	connect(gpuWatch, &PdGpuWatch::changed, this, &PdAppContext::updatePause);
	connect(gpuWatch, &PdGpuWatch::sampled, this, [this] {
		updatePause(); // the listener or a benchmark may have come or gone
		freeGpu();	   // a model whose last reply is done
	});
	gpuWatch->start();
	connect(this, &PdAppContext::llamaChanged, this, &PdAppContext::applyBackgroundSettings);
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

void PdAppContext::unloadIdle(const QString& key, const QString& note) {
	const QString id = routerIdOf(key);
	if (server->isRouted() && !id.isEmpty()) {
		if (server->routedStatus(id) == QLatin1String("loading"))
			return;
		server->appendNote(note);
		gateway->setModelUnloading(key);
		server->unloadRouted(id);
		return;
	}
	if (server->state() != PdServerProcess::State::Running)
		return;
	server->appendNote(note);
	server->stop();
}

void PdAppContext::setPausedByUser(bool on) {
	m_userPause = on;
	m_startedAnyway = false;
	updatePause();
}

void PdAppContext::updatePause() {
	const bool busy = PdSettings::yieldGpu() && gpuWatch->busy();
	if (!busy)
		m_startedAnyway = false;
	QString why;
	if (!gateway->isListening() || benchmarking) {
		// without the gateway Paddock doesn't see requests; a benchmark was started by the user
	} else if (m_userPause) {
		why = tr("Model loading is paused in Paddock. Try again later.");
	} else if (busy && !m_startedAnyway) {
		why = tr("%1 is using the GPU, so Paddock loads no model now. Try again later.")
				  .arg(gpuWatch->program().isEmpty() ? tr("Another program") : gpuWatch->program());
	}
	if (why == m_pauseReason)
		return;
	if (why.isEmpty() || m_pauseReason.isEmpty())
		server->appendNote(why.isEmpty() ? tr("Requests can load a model again.") : tr("Paused: %1").arg(why));
	m_pauseReason = why;
	gateway->setPause(why);
	freeGpu();
	emit gatewayChanged();
}

void PdAppContext::freeGpu() {
	if (!paused() || !server->isActive())
		return;
	for (const QString& key : gateway->readyKeys())
		if (gateway->requestsTo(key) == 0)
			unloadIdle(key, tr("Unloaded to free the GPU."));
}

bool PdAppContext::dropPausedStart() {
	if (!m_loadForRequest || !paused())
		return false;
	m_loadForRequest = false;
	gateway->failWaiting(m_pauseReason);
	return true;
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
	if (server->isRouted() && server->state() == PdServerProcess::State::Running) {
		if (server->allSleeping())
			return tr("Sleeping · %1 (memory free, wakes on the next request)").arg(QStringList(m_routed.keys()).join(", "));
		return tr("Running · %1").arg(QStringList(m_routed.keys()).join(", "));
	}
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
	if (m_userPause && paused())
		return tr("Paused · no model loads until you resume it in the tray menu");
	if (paused())
		return tr("Paused · %1 is using the GPU")
			.arg(gpuWatch->program().isEmpty() ? tr("another program") : gpuWatch->program());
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
	if (paused() && !m_loadForRequest) {
		// started from Paddock itself: the user wants the model now
		m_userPause = false;
		m_startedAnyway = true;
		updatePause();
	}
	m_loadForRequest = false;
	if (routerWanted() && (!server->isActive() || server->isRouted()))
		return startRouted(cfg, error);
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
			// the gateway checks the user's key; the Benchmark page talks to llama-server itself, with the user's
			if (!benchmarking)
				run.apiKey = m_backendKey;
			gateway->setBackendKey(run.apiKey);
		}
	}
	runningConfig = cfg;
	m_routed.clear();
	gateway->setArmed(true);
	gateway->setMaxModels(1);
	QStringList args = run.buildArgs();
	if (cfg.corsOrigins().isEmpty()) // otherwise among the extra arguments already
		args << corsArgs(cfg);
	if (gateway->isListening() && !benchmarking && llama.hasSleep && PdSettings::sleepMinutes() > 0)
		args << "--sleep-idle-seconds" << QString::number(PdSettings::sleepMinutes() * 60);
	server->start(exe, args, run.baseUrl());
	return true;
}

bool PdAppContext::routerWanted() const {
	return gateway->isListening() && PdSettings::useRouter() && llama.exists && llama.hasRouter && !benchmarking;
}

QString PdAppContext::routerIdOf(const QString& modelPath) const {
	for (auto it = m_routed.cbegin(); it != m_routed.cend(); ++it)
		if (it->modelPath.compare(modelPath, Qt::CaseInsensitive) == 0)
			return it.key();
	return {};
}

QString PdAppContext::loadState(const QString& modelId) const {
	if (!server->isActive())
		return {};
	if (server->isRouted()) {
		const QString id = routerIdOf(modelId);
		const QString st = id.isEmpty() ? QString() : server->routedStatus(id);
		return st == QLatin1String("unloaded") ? QString() : st;
	}
	if (runningConfig.modelPath.compare(modelId, Qt::CaseInsensitive) != 0)
		return {};
	return server->state() == PdServerProcess::State::Running ? QStringLiteral("loaded") : QStringLiteral("loading");
}

QList<PdLaunchConfig> PdAppContext::loadedConfigs() const {
	if (server->isRouted())
		return m_routed.values();
	return server->isActive() ? QList<PdLaunchConfig>{runningConfig} : QList<PdLaunchConfig>{};
}

// Without an API key, any web page open on this PC could use the server: only Llama Chat's own page may then.
QStringList PdAppContext::corsArgs(const PdLaunchConfig& cfg) const {
	if (!llama.hasCors)
		return {};
	const QString own = cfg.corsOrigins();
	if (own.isEmpty() && !cfg.apiKey.isEmpty())
		return {};
	return {QStringLiteral("--cors-origins"), own.isEmpty() ? QStringLiteral("localhost") : own};
}

void PdAppContext::writePreset() {
	// one section per model the router has or loads: a section that stays the same keeps its model loaded
	// when the router reads the file again
	QString text = QStringLiteral("; written by Paddock: the models it has llama.cpp's router run\n\n");
	for (auto it = m_routed.cbegin(); it != m_routed.cend(); ++it) {
		text += it->presetSection(it.key());
		// the router doesn't pass its key on to the model's own llama-server, which only the router talks to
		if (llama.hasCors && it->corsOrigins().isEmpty())
			text += QStringLiteral("cors-origins = localhost\n");
		text += '\n';
	}
	QSaveFile f(PdSettings::routerPresetPath());
	if (f.open(QIODevice::WriteOnly)) {
		f.write(text.toUtf8());
		f.commit();
	}
}

bool PdAppContext::startRouted(const PdLaunchConfig& cfg, QString* error) {
	const QString exe = PdSettings::llamaServerExe();
	const QString known = routerIdOf(cfg.modelPath);
	if (!known.isEmpty() && server->routedStatus(known) != QLatin1String("unloaded"))
		return true; // loading or loaded already
	if (!server->isActive()) {
		const auto& snap = hw->snapshot();
		baselineGpuUsed.clear();
		for (const auto& g : snap.gpus)
			baselineGpuUsed << g.vramUsed;
		baselineRamAvail = snap.mem.availPhys;
		baselineCommitAvail = snap.mem.commitAvail;
		m_routed.clear();
	}
	if (cfg.webAccess && !PdWebTools::writeConfig(error))
		return false;
	applyBackgroundSettings();
	// the id requests reach it by: its alias, unique among the loaded ones
	QString id = cfg.alias.isEmpty() ? QFileInfo(cfg.modelPath).completeBaseName() : cfg.alias;
	id.replace(QRegularExpression(QStringLiteral("[\\[\\]=;#\\s]")), QStringLiteral("-"));
	for (int n = 2; m_routed.contains(id) && m_routed.value(id).modelPath.compare(cfg.modelPath, Qt::CaseInsensitive) != 0; ++n)
		id = (cfg.alias.isEmpty() ? QFileInfo(cfg.modelPath).completeBaseName() : cfg.alias) + '-' + QString::number(n);
	if (!known.isEmpty() && known != id)
		m_routed.remove(known);
	m_routed.insert(id, cfg);
	writePreset();
	if (!server->isActive() || !m_routerPort) {
		QTcpServer probe;
		if (!probe.listen(QHostAddress::LocalHost, 0)) {
			if (error)
				*error = tr("No free port for llama-server on this PC.");
			m_routed.remove(id);
			return false;
		}
		m_routerPort = probe.serverPort();
		probe.close();
	}
	QStringList args = {"--host", "127.0.0.1", "--port", QString::number(m_routerPort), "--models-preset",
						QDir::toNativeSeparators(PdSettings::routerPresetPath()), "--models-max", "0",
						"--no-models-autoload", "--api-key", m_backendKey};
	args << corsArgs(cfg);
	if (llama.hasSleep && PdSettings::sleepMinutes() > 0)
		args << "--sleep-idle-seconds" << QString::number(PdSettings::sleepMinutes() * 60);
	// Llama Chat's tools are the router's: it serves the chat page (a section's own setting is dropped)
	if (cfg.webAccess)
		args << "--mcp-servers-config" << QDir::toNativeSeparators(PdWebTools::configPath());
	runningConfig = cfg;
	gateway->setArmed(true);
	gateway->setBackendKey(m_backendKey);
	gateway->setRouter(m_routerPort);
	gateway->setMaxModels(PdSettings::maxModels());
	gateway->setModelLoading(cfg.modelPath);
	server->loadRouted(exe, args, QStringLiteral("http://127.0.0.1:%1").arg(m_routerPort), id);
	return true;
}

void PdAppContext::onRoutedStatus(const QString& id, const QString& status, bool failed, int exitCode) {
	const PdLaunchConfig cfg = m_routed.value(id);
	const QString key = cfg.modelPath;
	if (key.isEmpty())
		return; // a section Paddock no longer has
	if (status == QLatin1String("loading")) {
		gateway->setModelLoading(key);
	} else if (status == QLatin1String("loaded") || status == QLatin1String("sleeping")) {
		gateway->setModelReady(key, id);
	} else if (status == QLatin1String("unloaded")) {
		m_routed.remove(id);
		gateway->setModelGone(key);
		if (runningConfig.modelPath.compare(key, Qt::CaseInsensitive) == 0 && !m_routed.isEmpty())
			runningConfig = m_routed.last();
		if (failed && !m_routed.isEmpty()) {
			// the others keep running; the requests waiting for this one get the reason
			const QString why = tr("llama-server stopped with an error (code %1) while running %2. Open Paddock's "
								   "Server page to see why.")
									.arg(exitCode)
									.arg(id);
			m_hasPendingStart = false;
			gateway->failWaiting(why);
			emit notify(tr("Model stopped"), why, true);
		}
		// failing with nothing else loaded: the router exits and onServerState handles it as a crash
		if (m_evicting.removeAll(id) > 0 && m_evicting.isEmpty()) {
			if (m_hasPendingStart) {
				m_hasPendingStart = false;
				// give the driver a moment to hand the VRAM back before the next model plans and loads
				QTimer::singleShot(1500, this, [this, next = m_pendingStart] {
					if (dropPausedStart())
						return;
					QString err;
					if (!startServer(next, &err)) {
						gateway->failWaiting(err);
						emit notify(tr("Model not loaded"), err, true);
					}
				});
			}
		}
	}
	emit gatewayChanged(); // status texts, buttons and badges
}

void PdAppContext::stopModel(const QString& modelId) {
	const QString id = routerIdOf(modelId);
	if (server->isRouted() && !id.isEmpty()) {
		gateway->setModelUnloading(m_routed.value(id).modelPath);
		server->unloadRouted(id);
	} else if (!server->isRouted() && !loadState(modelId).isEmpty()) {
		server->stop();
	}
}

QString PdAppContext::stopToolTip() const {
	QStringList names;
	for (const auto& c : loadedConfigs())
		names << c.alias;
	const QString what = tr("Stops %1 and frees its VRAM and RAM.").arg(names.join(QStringLiteral(", ")));
	return what + ' ' +
		   (loadsOnDemand() ? tr("The next request starts it again.")
							: tr("A tool already open keeps running but loses the model."));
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
			*error = tr("No model is chosen in Paddock. Pick one on its Configure page.");
		return false;
	}
	const bool routed = routerWanted() && (!server->isActive() || server->isRouted());
	if (routed && server->isActive()) {
		const QString rid = routerIdOf(m->id);
		const QString st = rid.isEmpty() ? QString() : server->routedStatus(rid);
		if (st == QLatin1String("loaded") || st == QLatin1String("sleeping"))
			gateway->setModelReady(m->id, rid);
		if (!st.isEmpty() && st != QLatin1String("unloaded"))
			return true; // already loading or loaded
	} else if (server->isActive() && runningConfig.modelPath.compare(m->id, Qt::CaseInsensitive) == 0) {
		if (server->state() == PdServerProcess::State::Running && m_backendPort)
			gateway->setBackendReady(m_backendPort, runningConfig.modelPath);
		return true; // already loading or loaded
	}
	const bool shown = activeConfig.modelPath.compare(m->id, Qt::CaseInsensitive) == 0;
	const PdLaunchConfig cfg = shown ? activeConfig : configFor(*m);
	// through the router, a model loads next to the others while there is room and it fits; otherwise the least
	// recently used one makes way, or all of them when it doesn't fit beside the rest
	const bool loadingOther = routed && std::any_of(m_routed.keyBegin(), m_routed.keyEnd(), [this](const QString& k) {
		return server->routedStatus(k) == QLatin1String("loading");
	});
	QStringList evict;
	if (routed && server->isActive() && m_routed.size() >= PdSettings::maxModels()) {
		QString lru;
		QDateTime oldest;
		for (auto it = m_routed.cbegin(); it != m_routed.cend(); ++it) {
			if (server->routedStatus(it.key()) == QLatin1String("loading"))
				continue;
			const QDateTime used = gateway->lastUse(it->modelPath);
			if (lru.isEmpty() || !used.isValid() || (oldest.isValid() && used < oldest)) {
				lru = it.key();
				oldest = used;
			}
		}
		if (lru.isEmpty()) {
			if (error)
				*error = tr("Another model is still loading. Try again when it is ready.");
			return false;
		}
		evict << lru;
	}

	// the same pre-flight check as the Configure page; nobody is there to say "start anyway"
	auto check = [&](bool besideOthers) {
		PdPlannerInput in;
		in.model = m;
		in.cfg = cfg;
		in.hw = &hw->snapshot();
		in.llamaExe = PdSettings::llamaServerExe();
		in.serverRunning = server->isActive() && !besideOthers; // beside others: their memory is taken
		if (in.serverRunning) {
			in.baselineGpuUsed = baselineGpuUsed;
			in.baselineRamAvail = baselineRamAvail;
			in.baselineCommitAvail = baselineCommitAvail;
		}
		return PdPlanner::plan(in);
	};
	const bool beside = routed && server->isActive() && evict.isEmpty();
	PdPlan plan = check(beside);
	if (beside && plan.hasErrors() && !loadingOther) {
		const PdPlan alone = check(false);
		if (!alone.hasErrors()) {
			plan = alone;
			evict = m_routed.keys();
		}
	}
	if (plan.hasErrors()) {
		QStringList errs;
		for (const auto& c : plan.checks)
			if (c.level == PdCheck::Level::Error)
				errs << c.title;
		if (error)
			*error = tr("Paddock did not load %1: %2. Open Paddock's Configure page to check the settings.")
						 .arg(cfg.alias, errs.join(QStringLiteral("; ")));
		return false;
	}
	if (!shown)
		emit followModel(m->id);
	if (!evict.isEmpty()) {
		server->appendNote(tr("Switching to %1: unloading %2 to make room.")
							   .arg(cfg.alias, evict.join(QStringLiteral(", "))));
		m_pendingStart = cfg;
		m_hasPendingStart = true;
		m_evicting = evict;
		for (const QString& rid : evict) {
			gateway->setModelUnloading(m_routed.value(rid).modelPath);
			server->unloadRouted(rid);
		}
		return true;
	}
	if (routed)
		return startServer(cfg, error);
	if (server->isActive()) {
		server->appendNote(tr("Switching to %1.").arg(cfg.alias));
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
	if (paused()) {
		gateway->failWaiting(m_pauseReason);
		return;
	}
	QString err;
	const bool idle = !server->isActive();
	m_loadForRequest = true;
	const bool ok = loadModel(key, &err);
	if (!ok || !m_hasPendingStart)
		m_loadForRequest = false; // started or refused; otherwise it starts once the old model is gone
	if (!ok) {
		gateway->failWaiting(err);
		emit notify(tr("Model not loaded"), err, true);
		return;
	}
	if (idle)
		emit notify(tr("Loading %1").arg(runningConfig.alias), tr("A program asked for the model."), false);
}

void PdAppContext::onServerState(PdServerProcess::State st) {
	if (server->isRouted()) {
		// the models report themselves (onRoutedStatus); here only the router as a whole
		if (st == PdServerProcess::State::Stopping) {
			for (const auto& c : std::as_const(m_routed))
				gateway->setModelUnloading(c.modelPath);
		} else if (st == PdServerProcess::State::Stopped) {
			m_routed.clear();
			m_routerPort = 0;
			if (!m_hasPendingStart)
				gateway->setBackendGone();
			applyBackgroundSettings();
			emit gatewayChanged();
		} else if (st == PdServerProcess::State::Crashed) {
			m_hasPendingStart = false;
			m_evicting.clear();
			m_routed.clear();
			m_routerPort = 0;
			const QString why = tr("llama-server stopped with an error while running %1. Open Paddock's Server page "
								   "to see why; requests load a model again once you start it there.")
									.arg(runningConfig.alias);
			gateway->setBackendGone(why);
			disarm(why);
			applyBackgroundSettings();
			emit notify(tr("llama-server crashed"), why, true);
		}
		return;
	}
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
				if (dropPausedStart())
					return;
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
	updatePause();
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
	gpuWatch->setIgnored(PdSettings::yieldIgnored());
	if (!PdSettings::testFolder().isEmpty())
		gateway->setTestStranger(QHostAddress(QStringLiteral("127.0.0.2")));
	gateway->setIdleMinutes(PdSettings::idleUnloadMinutes());
	gateway->setName(PdSettings::serverNameOrDefault(), PdSettings::serverDescription());
	gateway->setSwitching(PdSettings::switchModels());
	gateway->setMaxModels(server->isRouted() || (!server->isActive() && routerWanted()) ? PdSettings::maxModels() : 1);
	const PdLaunchConfig d = activeConfig.modelPath.isEmpty() ? PdSettings::serverDefaults() : activeConfig;
	gateway->setApiKey(d.apiKey);
	gateway->setCorsOrigins(d.corsOrigins());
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
	if (!PdSettings::startServerOnLaunch() || server->isActive() || paused())
		return;
	QTimer::singleShot(1000, this, [this] {
		QString err;
		if (!server->isActive() && !loadModel(QString(), &err))
			emit notify(tr("Model not started"), err, true);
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
