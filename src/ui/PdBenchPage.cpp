#include "ui/PdBenchPage.h"

#include "core/PdFormat.h"
#include "core/PdPlanner.h"
#include "core/PdSettings.h"
#include "ui/PdAppContext.h"
#include "ui/PdMakerIcons.h"
#include "ui/PdTheme.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPushButton>
#include <QSpinBox>
#include <QStyle>
#include <QIcon>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>

using PdFormat::bytes;

namespace {
constexpr int kMaxHistory = 200;

// plain prose that varies enough to tokenize like real text
QString sampleText(int approxTokens) {
	static const char* const subjects[] = {"The survey team", "A small committee", "The night shift", "Our partner lab",
										   "The river authority", "A visiting engineer", "The city archive",
										   "The research group"};
	static const char* const verbs[] = {"recorded", "reviewed", "measured", "compared", "rebuilt", "documented",
										"questioned", "estimated"};
	static const char* const objects[] = {"the pressure readings", "the old bridge supports", "the quarterly budget",
										  "the migration routes", "the storage tanks", "the signal timings",
										  "the soil samples", "the delivery schedule"};
	QString out;
	quint32 x = 12345;
	auto next = [&x] {
		x = x * 1664525u + 1013904223u;
		return x >> 8;
	};
	const qsizetype chars = qsizetype(approxTokens) * 6;
	int n = 0;
	while (out.size() < chars) {
		out += QStringLiteral("%1 %2 %3 on day %4 and found %5 items that needed attention. ")
				   .arg(QLatin1String(subjects[next() % 8]), QLatin1String(verbs[next() % 8]),
						QLatin1String(objects[next() % 8]))
				   .arg(next() % 365 + 1)
				   .arg(next() % 900 + 10);
		if (++n % 6 == 0)
			out += QStringLiteral("\n\n");
	}
	return out;
}

double average(const QList<double>& v) {
	if (v.isEmpty())
		return 0;
	double s = 0;
	for (double d : v)
		s += d;
	return s / double(v.size());
}
} // namespace

PdBenchPage::PdBenchPage(PdAppContext* ctx, QWidget* parent)
	: QWidget(parent), m_ctx(ctx), m_net(new QNetworkAccessManager(this)) {
	auto* page = new QVBoxLayout(this);
	page->setContentsMargins(24, 20, 30, 24);
	page->setSpacing(14);
	page->addWidget(PdTheme::heading(tr("Benchmark")));

	QVBoxLayout* b = nullptr;
	page->addWidget(PdTheme::card(tr("Measure"), this, &b,
								  tr("Starts llama-server with each setting, sends the same prompt a few times and "
									 "records how fast it really is on this PC.")));
	auto* f = new QFormLayout;
	m_model = new QComboBox;
	f->addRow(tr("Model"), m_model);
	auto* sets = new QHBoxLayout;
	m_useLaunch = new QCheckBox(tr("Configure page settings"));
	m_fast = new QCheckBox(tr("Fast"));
	m_balanced = new QCheckBox(tr("Balanced"));
	m_long = new QCheckBox(tr("Long context"));
	m_useLaunch->setChecked(true);
	m_useLaunch->setToolTip(tr("The model's saved settings from the Configure page"));
	for (auto* cb : {m_useLaunch, m_fast, m_balanced, m_long})
		sets->addWidget(cb);
	sets->addStretch();
	f->addRow(tr("Settings"), sets);
	auto* sizes = new QHBoxLayout;
	m_promptLen = new QComboBox;
	for (int n : {512, 2048, 8192, 32768})
		m_promptLen->addItem(tr("%1 tokens").arg(n), n);
	m_promptLen->setCurrentIndex(1);
	m_promptLen->setToolTip(tr("Long prompts show how fast a coding agent's first request is read. The prompt is "
							   "shortened when the context is smaller."));
	m_gen = new QSpinBox;
	m_gen->setRange(32, 4096);
	m_gen->setValue(256);
	m_gen->setSuffix(tr(" tokens"));
	m_runs = new QSpinBox;
	m_runs->setRange(1, 10);
	m_runs->setValue(3);
	m_runs->setToolTip(tr("With more than one run, the first one warms up and is not counted."));
	sizes->addWidget(new QLabel(tr("Prompt")));
	sizes->addWidget(m_promptLen);
	sizes->addSpacing(16);
	sizes->addWidget(new QLabel(tr("Generate")));
	sizes->addWidget(m_gen);
	sizes->addSpacing(16);
	sizes->addWidget(new QLabel(tr("Runs")));
	sizes->addWidget(m_runs);
	sizes->addStretch();
	f->addRow(tr("Test"), sizes);
	b->addLayout(f);
	auto* runRow = new QHBoxLayout;
	m_run = new QPushButton;
	m_run->setMinimumWidth(160);
	m_status = new QLabel;
	m_status->setWordWrap(true);
	m_status->setTextFormat(Qt::RichText);
	runRow->addWidget(m_run);
	runRow->addWidget(m_status, 1);
	b->addLayout(runRow);

	QVBoxLayout* rb = nullptr;
	page->addWidget(PdTheme::card(tr("Results"), this, &rb), 1);
	m_results = new QTreeWidget;
	m_results->setRootIsDecorated(false);
	m_results->setHeaderLabels({tr("When"), tr("Model"), tr("Settings"), tr("Context"), tr("Load"), tr("Prompt"),
								tr("Generation"), tr("Estimate"), tr("VRAM"), tr("Commit"), tr("Note")});
	m_results->headerItem()->setToolTip(5, tr("Prompt processing, tokens per second"));
	m_results->headerItem()->setToolTip(6, tr("Generation, tokens per second"));
	m_results->headerItem()->setToolTip(7, tr("What the Configure page expected for generation"));
	m_results->headerItem()->setToolTip(8, tr("VRAM llama-server added at its peak"));
	m_results->headerItem()->setToolTip(9, tr("Commit memory llama-server used at its peak"));
	PdTheme::autoColumns(m_results); // Note
	rb->addWidget(m_results, 1);
	auto* resRow = new QHBoxLayout;
	auto* copy = new QPushButton(tr("Copy as text"));
	auto* clear = new QPushButton(tr("Clear"));
	resRow->addStretch();
	resRow->addWidget(copy);
	resRow->addWidget(clear);
	rb->addLayout(resRow);

	connect(m_run, &QPushButton::clicked, this, [this] { m_running ? cancel() : start(); });
	connect(copy, &QPushButton::clicked, this, [this] {
		QStringList lines;
		QStringList head;
		for (int c = 0; c < m_results->columnCount(); ++c)
			head << m_results->headerItem()->text(c);
		lines << head.join('\t');
		for (int i = 0; i < m_results->topLevelItemCount(); ++i) {
			QStringList row;
			for (int c = 0; c < m_results->columnCount(); ++c)
				row << m_results->topLevelItem(i)->text(c);
			lines << row.join('\t');
		}
		QApplication::clipboard()->setText(lines.join('\n'));
	});
	connect(clear, &QPushButton::clicked, this, [this] {
		if (QMessageBox::question(this, tr("Clear results"), tr("Remove all benchmark results?")) != QMessageBox::Yes)
			return;
		m_history.clear();
		m_results->clear();
		saveHistory();
	});
	connect(ctx, &PdAppContext::modelsChanged, this, &PdBenchPage::populateModels);
	connect(ctx->server, &PdServerProcess::stateChanged, this, &PdBenchPage::onState);
	connect(ctx->server, &PdServerProcess::stateChanged, this, &PdBenchPage::updateButtons);
	connect(ctx->hw, &PdHardwareMonitor::sampled, this, [this] {
		if (!m_running || !m_ctx->server->isActive())
			return;
		const auto& s = m_ctx->hw->snapshot();
		qint64 added = 0;
		for (int i = 0; i < s.gpus.size(); ++i)
			added += s.gpus[i].vramUsed - m_ctx->baselineGpuUsed.value(i, s.gpus[i].vramUsed);
		m_peakVram = std::max(m_peakVram, added);
		m_peakCommit = std::max(m_peakCommit, m_ctx->server->privateBytes());
	});
	loadHistory();
	populateModels();
	updateButtons();
}

void PdBenchPage::selectModel(const QString& id) {
	if (m_running)
		return; // the running benchmark keeps its model
	const int idx = m_model->findData(id, Qt::UserRole, Qt::MatchFixedString);
	if (idx >= 0)
		m_model->setCurrentIndex(idx);
}

void PdBenchPage::populateModels() {
	QString keep = m_model->currentData().toString();
	if (keep.isEmpty())
		keep = m_ctx->activeConfig.modelPath.isEmpty() ? PdSettings::lastModel() : m_ctx->activeConfig.modelPath;
	m_model->clear();
	for (const auto& m : m_ctx->scan.models)
		if (m.kind == PdModelKind::Model && m.missingParts == 0)
			m_model->addItem(m_ctx->icons->icon(PdAppContext::makerOf(m)),
							 QStringLiteral("%1  ·  %2").arg(m.displayName, bytes(double(m.sizeBytes))), m.id);
	const int idx = m_model->findData(keep, Qt::UserRole, Qt::MatchFixedString);
	if (idx >= 0)
		m_model->setCurrentIndex(idx);
	updateButtons();
}

void PdBenchPage::updateButtons() {
	m_run->setText(m_running ? tr("Cancel") : tr("Run benchmark"));
	m_run->setIcon(QIcon(m_running ? QStringLiteral(":/icons/stop.svg") : QStringLiteral(":/icons/play.svg")));
	m_run->setObjectName(m_running ? "danger" : "primary");
	m_run->style()->unpolish(m_run);
	m_run->style()->polish(m_run);
	m_run->setEnabled(m_running || m_model->count() > 0);
	for (QWidget* w : std::initializer_list<QWidget*>{m_model, m_useLaunch, m_fast, m_balanced, m_long, m_promptLen,
													   m_gen, m_runs})
		w->setEnabled(!m_running);
}

void PdBenchPage::start() {
	const PdLocalModel* m = m_ctx->model(m_model->currentData().toString());
	if (!m)
		return;
	m_jobs.clear();
	if (m_useLaunch->isChecked()) {
		const bool shown = m_ctx->activeConfig.modelPath.compare(m->id, Qt::CaseInsensitive) == 0;
		if (shown || PdSettings::hasLaunchConfig(m->id))
			m_jobs << Job{tr("Configure page"), shown ? m_ctx->activeConfig : m_ctx->configFor(*m)};
	}
	const QList<QPair<QCheckBox*, PdProfile>> presets = {
		{m_fast, PdProfile::Fast}, {m_balanced, PdProfile::Balanced}, {m_long, PdProfile::LongContext}};
	for (const auto& [cb, profile] : presets) {
		if (!cb->isChecked())
			continue;
		PdLaunchConfig c = PdPlanner::recommend(*m, m_ctx->planningSnapshot(), PdSettings::serverDefaults(), nullptr,
												profile);
		c.modelPath = m->id;
		c.alias = PdAppContext::defaultAlias(*m);
		c.profile = PdPlanner::profileToString(profile);
		m_jobs << Job{cb->text(), c};
	}
	for (auto& j : m_jobs)
		j.cfg.webAccess = false; // nothing to search; keeps the test to the model
	if (m_jobs.isEmpty()) {
		m_status->setText(tr("Choose at least one setting. This model has no saved settings yet."));
		return;
	}
	m_restoreAfter = false;
	if (m_ctx->server->isActive()) {
		const auto r = QMessageBox::question(
			this, tr("Run benchmark"),
			tr("The benchmark needs the GPU to itself, so the running model stops while it runs and starts again "
			   "afterwards. Programs using it get \"busy\" answers meanwhile.\n\nContinue?"));
		if (r != QMessageBox::Yes)
			return;
		m_restoreAfter = true;
		m_restoreCfg = m_ctx->runningConfig;
	}
	m_running = true;
	m_cancelled = false;
	m_ctx->setBenchmarking(true);
	updateButtons();
	if (m_ctx->server->isActive()) {
		m_phase = Phase::Stopping;
		m_status->setText(tr("Stopping the running server…"));
		m_ctx->server->stop();
		return;
	}
	nextJob();
}

void PdBenchPage::cancel() {
	m_cancelled = true;
	m_jobs.clear();
	if (m_reply)
		m_reply->abort();
	if (m_ctx->server->isActive()) {
		m_phase = Phase::Stopping;
		m_ctx->server->stop();
		return;
	}
	finishAll(tr("Cancelled."));
}

void PdBenchPage::nextJob() {
	if (m_cancelled) {
		finishAll(tr("Cancelled."));
		return;
	}
	if (m_jobs.isEmpty()) {
		finishAll(tr("Done."));
		return;
	}
	m_job = m_jobs.takeFirst();
	const PdLocalModel* m = m_ctx->model(m_job.cfg.modelPath);
	m_estimate = 0;
	if (m) {
		PdPlannerInput in;
		in.model = m;
		in.cfg = m_job.cfg;
		in.hw = &m_ctx->hw->snapshot();
		in.llamaExe = PdSettings::llamaServerExe();
		m_estimate = PdPlanner::plan(in).tokPerSec;
	}
	m_promptTps.clear();
	m_genTps.clear();
	m_promptN = m_genN = 0;
	m_peakVram = m_peakCommit = 0;
	m_loadSec = 0;
	m_run_ = 0;
	m_promptTokens.clear();
	m_phase = Phase::Loading;
	m_loadStart = QDateTime::currentDateTime();
	m_status->setText(tr("<b>%1</b>: loading the model…").arg(m_job.label.toHtmlEscaped()));
	QString err;
	if (!m_ctx->startServer(m_job.cfg, &err)) {
		m_phase = Phase::Idle;
		finishJob(err);
	}
}

void PdBenchPage::onState(PdServerProcess::State st) {
	if (!m_running)
		return;
	using S = PdServerProcess::State;
	if (m_phase == Phase::Loading && st == S::Running) {
		m_loadSec = double(m_loadStart.msecsTo(QDateTime::currentDateTime())) / 1000.0;
		m_phase = Phase::Measuring;
		tokenize();
	} else if ((m_phase == Phase::Loading || m_phase == Phase::Measuring) && (st == S::Crashed || st == S::Stopped)) {
		if (m_reply)
			m_reply->abort();
		m_phase = Phase::Idle;
		finishJob(st == S::Crashed ? tr("llama-server stopped with an error (see the Server page)")
								   : tr("llama-server was stopped"));
	} else if (m_phase == Phase::Stopping && (st == S::Stopped || st == S::Crashed)) {
		m_phase = Phase::Idle;
		// let the driver hand the VRAM back before the next model plans and loads
		QTimer::singleShot(1500, this, &PdBenchPage::nextJob);
	}
}

QNetworkReply* PdBenchPage::post(const QString& path, const QJsonObject& body) {
	QNetworkRequest req(QUrl(m_ctx->server->baseUrl() + path));
	req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
	req.setTransferTimeout(30 * 60 * 1000);
	if (!m_job.cfg.apiKey.isEmpty())
		req.setRawHeader("Authorization", "Bearer " + m_job.cfg.apiKey.toUtf8());
	m_reply = m_net->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
	return m_reply;
}

void PdBenchPage::tokenize() {
	// the prompt must fit one slot of the context next to the reply
	const int parallel = m_job.cfg.parallel > 0 ? m_job.cfg.parallel : 4;
	const int room = m_job.cfg.ctx / parallel - m_gen->value() - 64;
	const int want = std::min(m_promptLen->currentData().toInt(), room);
	if (want < 16) {
		finishJob(tr("the context is too small for this test"));
		return;
	}
	QNetworkReply* r = post(QStringLiteral("/tokenize"), QJsonObject{{"content", sampleText(want)}});
	connect(r, &QNetworkReply::finished, this, [this, r, want] {
		r->deleteLater();
		m_reply = nullptr;
		if (m_phase != Phase::Measuring)
			return;
		const QJsonArray toks = QJsonDocument::fromJson(r->readAll()).object().value("tokens").toArray();
		if (r->error() != QNetworkReply::NoError || toks.size() < want) {
			finishJob(tr("tokenizing the prompt failed: %1").arg(r->errorString()));
			return;
		}
		for (int i = 0; i < want; ++i)
			m_promptTokens << toks[i].toInt();
		runOnce();
	});
}

void PdBenchPage::runOnce() {
	const int runs = m_runs->value();
	m_status->setText(tr("<b>%1</b>: run %2 of %3…").arg(m_job.label.toHtmlEscaped()).arg(m_run_ + 1).arg(runs));
	QJsonArray prompt;
	for (int t : m_promptTokens)
		prompt.append(t);
	const QJsonObject body{{"prompt", prompt},	   {"n_predict", m_gen->value()}, {"cache_prompt", false},
						   {"ignore_eos", true},  {"temperature", 0.0},			 {"stream", false}};
	QNetworkReply* r = post(QStringLiteral("/completion"), body);
	connect(r, &QNetworkReply::finished, this, [this, r, runs] {
		r->deleteLater();
		m_reply = nullptr;
		if (m_phase != Phase::Measuring)
			return;
		const QJsonObject t = QJsonDocument::fromJson(r->readAll()).object().value("timings").toObject();
		if (r->error() != QNetworkReply::NoError || t.isEmpty()) {
			finishJob(tr("the request failed: %1").arg(r->errorString()));
			return;
		}
		// with more than one run the first is a warm-up
		if (runs == 1 || m_run_ > 0) {
			m_promptTps << t.value("prompt_per_second").toDouble();
			m_genTps << t.value("predicted_per_second").toDouble();
			m_promptN = t.value("prompt_n").toInt();
			m_genN = t.value("predicted_n").toInt();
		}
		if (++m_run_ < runs)
			runOnce();
		else
			finishJob(QString());
	});
}

void PdBenchPage::finishJob(const QString& error) {
	const PdLocalModel* m = m_ctx->model(m_job.cfg.modelPath);
	QJsonObject r{{"at", QDateTime::currentDateTime().toString(Qt::ISODate)},
				  {"model", m ? m->displayName : m_job.cfg.alias},
				  {"settings", m_job.label},
				  {"ctx", m_job.cfg.ctx},
				  {"cacheK", m_job.cfg.cacheK},
				  {"loadSec", m_loadSec},
				  {"promptTps", average(m_promptTps)},
				  {"genTps", average(m_genTps)},
				  {"promptN", m_promptN},
				  {"genN", m_genN},
				  {"estimate", m_estimate},
				  {"vram", double(m_peakVram)},
				  {"commit", double(m_peakCommit)},
				  {"error", error}};
	if (!m_cancelled || !m_genTps.isEmpty()) {
		m_history << r;
		while (m_history.size() > kMaxHistory)
			m_history.removeFirst();
		saveHistory();
		addRow(r);
	}
	if (m_ctx->server->isActive()) {
		m_phase = Phase::Stopping;
		m_ctx->server->stop();
	} else {
		m_phase = Phase::Idle;
		QTimer::singleShot(0, this, &PdBenchPage::nextJob);
	}
}

void PdBenchPage::finishAll(const QString& message) {
	m_running = false;
	m_phase = Phase::Idle;
	m_ctx->setBenchmarking(false);
	QString text = message;
	if (m_restoreAfter) {
		m_restoreAfter = false;
		QString err;
		if (m_ctx->startServer(m_restoreCfg, &err))
			text += QLatin1Char(' ') + tr("Starting the model again with its previous settings.");
		else
			text += QLatin1Char(' ') + err.toHtmlEscaped();
	}
	m_status->setText(text);
	updateButtons();
}

void PdBenchPage::addRow(const QJsonObject& r) {
	auto* it = new QTreeWidgetItem;
	const QDateTime at = QDateTime::fromString(r.value("at").toString(), Qt::ISODate);
	auto tps = [](double v) { return v > 0 ? QString::number(v, 'f', v < 10 ? 1 : 0) : QStringLiteral("–"); };
	it->setText(0, at.toString(QStringLiteral("yyyy-MM-dd HH:mm")));
	it->setText(1, r.value("model").toString());
	it->setIcon(1, m_ctx->icons->icon(PdMakers::forModel(r.value("model").toString())));
	const QString settings = r.value("settings").toString();
	it->setText(2, settings == QLatin1String("Launch page") ? tr("Configure page") : settings); // the page's former name
	it->setText(3, PdFormat::contextTokens(r.value("ctx").toInt()) + QStringLiteral(" · ") + r.value("cacheK").toString());
	it->setText(4, r.value("loadSec").toDouble() > 0 ? tr("%1 s").arg(r.value("loadSec").toDouble(), 0, 'f', 1)
													  : QStringLiteral("–"));
	it->setText(5, tps(r.value("promptTps").toDouble()));
	it->setText(6, tps(r.value("genTps").toDouble()));
	it->setText(7, r.value("estimate").toDouble() > 0 ? QStringLiteral("≈ ") + tps(r.value("estimate").toDouble())
													   : QStringLiteral("–"));
	it->setText(8, r.value("vram").toDouble() > 0 ? bytes(r.value("vram").toDouble()) : QStringLiteral("–"));
	it->setText(9, r.value("commit").toDouble() > 0 ? bytes(r.value("commit").toDouble()) : QStringLiteral("–"));
	const QString err = r.value("error").toString();
	it->setText(10, err.isEmpty() ? tr("%1-token prompt, %2 generated").arg(r.value("promptN").toInt()).arg(r.value("genN").toInt())
								  : err);
	if (!err.isEmpty())
		it->setForeground(10, PdTheme::kError);
	for (int c = 4; c <= 9; ++c)
		it->setTextAlignment(c, Qt::AlignRight | Qt::AlignVCenter);
	m_results->insertTopLevelItem(0, it); // newest first
}

void PdBenchPage::loadHistory() {
	m_history.clear();
	m_results->clear();
	for (const auto& v : QJsonDocument::fromJson(PdSettings::benchmarkResults()).array()) {
		m_history << v.toObject();
		addRow(v.toObject());
	}
}

void PdBenchPage::saveHistory() {
	QJsonArray a;
	for (const auto& r : m_history)
		a.append(r);
	PdSettings::setBenchmarkResults(QJsonDocument(a).toJson(QJsonDocument::Compact));
}
