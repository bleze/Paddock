#include "ui/PdServerPage.h"

#include "core/PdFormat.h"
#include "core/PdPlanner.h"
#include "core/PdServerProcess.h"
#include "core/PdSettings.h"
#include "ui/PdAppContext.h"
#include "ui/PdSparkline.h"
#include "ui/PdTheme.h"

#include <QApplication>
#include <QCheckBox>
#include <QIcon>
#include <QCoreApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QStandardPaths>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>

#include <algorithm>

using PdFormat::bytes;
using PdFormat::GiB;
using PdFormat::MiB;

namespace {
// llama.cpp warnings that are expected with Paddock's settings: shown dimmed with the reason
QString expectedWarning(const QString& l) {
	struct Known {
		const char* needle;
		const char* why;
	};
	static const Known known[] = {
		{"tensor overrides to CPU are used with mmap enabled",
		 QT_TRANSLATE_NOOP("PdServerPage", "mmap is kept on purpose: the CPU-side weights and lookup table are read "
										   "from the file instead of taking private memory")},
		{"fused top-k mask",
		 QT_TRANSLATE_NOOP("PdServerPage", "some experts run on the CPU (--n-cpu-moe), so this GPU fusion is skipped; "
										   "small cost")},
		{"h_nextn_dev_alloc", QT_TRANSLATE_NOOP("PdServerPage", "internal detail of the MTP draft; nothing to do")},
		{"chat template supports preserving reasoning",
		 QT_TRANSLATE_NOOP("PdServerPage", "information; see “Keep reasoning of earlier turns” on the Configure page")},
		{"--cache-idle-slots requires --cache-ram",
		 QT_TRANSLATE_NOOP("PdServerPage", "the prompt cache is off, so idle slots aren't cached")},
		{"using localhost as default CORS origin",
		 QT_TRANSLATE_NOOP("PdServerPage", "Web access is on, so only pages on this PC may call the server from a "
										   "browser; Llama Chat is unaffected")},
		{"MCP servers (experimental) enabled",
		 QT_TRANSLATE_NOOP("PdServerPage", "Web access is on; the server listens on this PC only, or behind your API "
										   "key")},
		{"of mmap'd weights, uploads from the others are slower",
		 QT_TRANSLATE_NOOP("PdServerPage", "with an expert cache, experts the GPU doesn't hold are copied to it from "
										   "RAM; only part of RAM can be locked for the fast copy path, so misses on "
										   "the rest copy a little slower; expected, more RAM raises the limit")},
		{"erasing old context checkpoint",
		 QT_TRANSLATE_NOOP("PdServerPage", "llama-server keeps a few snapshots of the conversation so it can go back "
										   "without reprocessing; when there are too many, the oldest goes; normal")},
		{"making room for prompt cache entry",
		 QT_TRANSLATE_NOOP("PdServerPage", "the prompt cache in RAM is full, so its oldest entry goes; normal after many "
										   "different requests. Its size is “Prompt cache” on the Configure page")},
		// Qwen-VL projector with llama.cpp's default image token limits: printed on every vision load
		{"require at minimum 1024 image tokens",
		 QT_TRANSLATE_NOOP("PdServerPage", "only matters for grounding (asking where things are in an image, with "
										   "boxes); reading pasted images works with the default. For grounding, tick "
										   "“High-detail images” under Vision on the Configure page")},
		{"try adding --image-min-tokens",
		 QT_TRANSLATE_NOOP("PdServerPage", "continues the line above; nothing to do for chat")},
		{"llama.cpp/issues/16842", QT_TRANSLATE_NOOP("PdServerPage", "continues the lines above")},
		{"image max tokens is capped to",
		 QT_TRANSLATE_NOOP("PdServerPage", "llama.cpp's default limit keeps the image encoder's memory small; large "
										   "images are scaled down a little. To read fine print in big images, tick "
										   "“High-detail images” on the Configure page (~250 MB more VRAM)")},
		{"use --image-max-tokens to raise it",
		 QT_TRANSLATE_NOOP("PdServerPage", "continues the line above; optional")},
		// gpt-oss (harmony format): printed on every load
		{"attribute to USER_DEFINED",
		 QT_TRANSLATE_NOOP("PdServerPage", "llama.cpp marks the model's chat-format tokens so its reply parser can "
										   "find them; normal for gpt-oss")},
		{"removing '<|end|>' token from EOG list",
		 QT_TRANSLATE_NOOP("PdServerPage", "the model has its own tokens for \"reply done\" and \"tool call\", so "
										   "llama.cpp stops on those instead; normal for gpt-oss")},
	};
	for (const auto& k : known)
		if (l.contains(QLatin1String(k.needle)))
			return QCoreApplication::translate("PdServerPage", k.why);
	return {};
}

// warnings that are not expected but usually harmless: kept in the warning colour, with the likely cause
QString explainedWarning(const QString& l) {
	if (l.contains(QLatin1String("Invalid API Key")))
		return QCoreApplication::translate(
			"PdServerPage", "a client sent no key or an old one. Usually Llama Chat right after it updates itself, "
							"or a chat tab or tool opened before the key changed; paste the current key in its "
							"settings. Paddock's own requests always use the current key");
	return {};
}

QString lineHtml(const QString& line) {
	QColor c = PdTheme::kText;
	const QString l = line;
	if (const QString why = explainedWarning(l); !why.isEmpty())
		return QStringLiteral("<span style='color:%1; white-space:pre'>%2</span>"
							  "<span style='color:%3'>  ℹ likely: %4</span>")
			.arg(PdTheme::colorHex(PdTheme::kWarn), line.toHtmlEscaped(), PdTheme::colorHex(PdTheme::kDim),
				 why.toHtmlEscaped());
	if (const QString why = expectedWarning(l); !why.isEmpty())
		return QStringLiteral("<span style='color:%1; white-space:pre'>%2</span>"
							  "<span style='color:%3'>  ✓ expected: %4</span>")
			.arg(PdTheme::colorHex(PdTheme::kDim), line.toHtmlEscaped(), PdTheme::colorHex(PdTheme::kOk),
				 why.toHtmlEscaped());
	if (l.startsWith("[Paddock]"))
		c = PdTheme::kAccent;
	else if (l.contains(" E ") || l.contains("error", Qt::CaseInsensitive) || l.contains("GGML_ASSERT") ||
			 l.contains("failed", Qt::CaseInsensitive))
		c = PdTheme::kError;
	else if (l.contains(" W ") || l.contains("warning", Qt::CaseInsensitive))
		c = PdTheme::kWarn;
	else if (l.contains(" D ") || l.contains(" I "))
		c = QColor(0xb8, 0xbf, 0xcc);
	return QStringLiteral("<span style='color:%1; white-space:pre'>%2</span>")
		.arg(PdTheme::colorHex(c), line.toHtmlEscaped());
}
} // namespace

PdServerPage::PdServerPage(PdAppContext* ctx, QWidget* parent) : QWidget(parent), m_ctx(ctx) {
	auto* page = new QVBoxLayout(this);
	page->setContentsMargins(24, 20, 24, 16);
	page->setSpacing(12);

	// header
	auto* head = new QHBoxLayout;
	// heading and state pill top-aligned; setBadge lowers the pill so the baselines meet
	auto* title = PdTheme::heading(tr("Server"));
	title->setAlignment(Qt::AlignLeft | Qt::AlignTop);
	head->addWidget(title, 0, Qt::AlignTop);
	head->addSpacing(8);
	m_state = new QLabel;
	head->addWidget(m_state, 0, Qt::AlignTop);
	head->addStretch();
	m_open = new QPushButton(tr("Open chat in browser"));
	m_restart = new QPushButton(tr("Restart model"));
	m_restart->setIcon(QIcon(QStringLiteral(":/icons/restart.svg")));
	m_stop = new QPushButton(tr("Stop model"));
	m_stop->setIcon(QIcon(QStringLiteral(":/icons/stop.svg")));
	for (auto* b : {m_restart, m_stop})
		b->setIconSize(QSize(16, 16));
	m_stop->setObjectName("danger");
	m_web = new QPushButton(tr("Web activity"));
	m_web->setToolTip(tr("What Llama Chat searched and read, and which sites it may open"));
	connect(m_web, &QPushButton::clicked, m_ctx, &PdAppContext::showWebActivity);
	head->addWidget(m_web);
	head->addWidget(m_open);
	head->addWidget(m_restart);
	head->addWidget(m_stop);
	page->addLayout(head);
	m_info = PdTheme::dim({});
	m_info->setTextFormat(Qt::RichText);
	page->addWidget(m_info);

	// graphs
	auto* graphs = new QGridLayout;
	graphs->setSpacing(10);
	m_gpuUtil = new PdSparkline(tr("GPU load"), PdTheme::kGpu);
	m_gpuUtil->setMaximum(100);
	m_gpuTemp = new PdSparkline(tr("GPU temperature"), PdTheme::kDisk);
	m_gpuTemp->setMaximum(100);
	m_vram = new PdSparkline(tr("VRAM used"), PdTheme::kKv);
	m_cpu = new PdSparkline(tr("CPU load"), PdTheme::kRam);
	m_cpu->setMaximum(100);
	m_ram = new PdSparkline(tr("RAM used"), PdTheme::kRam);
	m_commit = new PdSparkline(tr("Commit used"), PdTheme::kWarn);
	graphs->addWidget(m_gpuUtil, 0, 0);
	graphs->addWidget(m_gpuTemp, 0, 1);
	graphs->addWidget(m_vram, 0, 2);
	graphs->addWidget(m_cpu, 1, 0);
	graphs->addWidget(m_ram, 1, 1);
	graphs->addWidget(m_commit, 1, 2);
	page->addLayout(graphs);

	// health + diagnosis
	auto* row = new QHBoxLayout;
	QVBoxLayout* b = nullptr;
	auto* healthCard = PdTheme::card(tr("Health"), this, &b);
	m_health = new QLabel;
	m_health->setTextFormat(Qt::RichText);
	m_health->setWordWrap(true);
	b->addWidget(m_health);
	m_watchdog = new QCheckBox(tr("Watchdog: stop the model before Windows runs out of memory"));
	m_watchdog->setChecked(PdSettings::watchdogEnabled());
	connect(m_watchdog, &QCheckBox::toggled, this, [](bool on) { PdSettings::setWatchdogEnabled(on); });
	b->addWidget(m_watchdog);
	row->addWidget(healthCard, 1);
	m_diagCard = PdTheme::card(tr("Last crash"), this, &b);
	m_diag = new QLabel;
	m_diag->setTextFormat(Qt::RichText);
	m_diag->setWordWrap(true);
	m_diag->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
	m_diag->setOpenExternalLinks(false);
	connect(m_diag, &QLabel::linkActivated, this,
			[](const QString& link) { QDesktopServices::openUrl(QUrl::fromLocalFile(link)); });
	b->addWidget(m_diag);
	m_diagCard->hide();
	row->addWidget(m_diagCard, 2);
	page->addLayout(row);

	// log
	auto* logHead = new QHBoxLayout;
	logHead->addWidget(new QLabel(tr("<b>Log</b>")));
	m_filter = new QLineEdit;
	m_filter->setPlaceholderText(tr("filter…"));
	m_filter->setClearButtonEnabled(true);
	m_filter->setMaximumWidth(260);
	logHead->addWidget(m_filter);
	logHead->addStretch();
	m_follow = new QCheckBox(tr("Follow"));
	m_follow->setChecked(true);
	m_follow->setToolTip(tr("Shows new lines as they come. Turns off when you scroll up or select text, and on again when "
							"you scroll back to the end."));
	auto* copy = new QPushButton(tr("Copy"));
	auto* save = new QPushButton(tr("Save…"));
	logHead->addWidget(m_follow);
	logHead->addWidget(copy);
	logHead->addWidget(save);
	page->addLayout(logHead);
	m_log = new QPlainTextEdit;
	m_log->setReadOnly(true);
	m_log->setMaximumBlockCount(6000);
	m_log->setLineWrapMode(QPlainTextEdit::NoWrap);
	QFont mono(QStringLiteral("Cascadia Mono"));
	mono.setStyleHint(QFont::Monospace);
	mono.setPointSizeF(8.5);
	m_log->setFont(mono);
	page->addWidget(m_log, 1);
	// following the log ends when the user scrolls away from its end, and starts again there
	connect(m_log->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
		if (!m_logUpdating)
			syncFollow();
	});
	connect(m_follow, &QCheckBox::clicked, this, [this](bool on) {
		if (on) {
			QTextCursor c = m_log->textCursor();
			c.clearSelection(); // a selection holds the log still
			m_log->setTextCursor(c);
			scrollLogToEnd();
		}
	});

	connect(m_filter, &QLineEdit::textChanged, this, &PdServerPage::rebuildLog);
	connect(copy, &QPushButton::clicked, this,
			[this] { QApplication::clipboard()->setText(m_ctx->server->lines().join('\n')); });
	connect(save, &QPushButton::clicked, this, [this] {
		const QString p = QFileDialog::getSaveFileName(this, tr("Save log"), "llama-server.log", tr("Log (*.log *.txt)"));
		if (p.isEmpty())
			return;
		QFile f(p);
		if (f.open(QIODevice::WriteOnly | QIODevice::Text))
			f.write(m_ctx->server->lines().join('\n').toUtf8());
	});
	connect(m_open, &QPushButton::clicked, this,
			[this] { QDesktopServices::openUrl(QUrl(m_ctx->publicUrl())); });
	connect(m_stop, &QPushButton::clicked, ctx->server, &PdServerProcess::stop);
	connect(m_restart, &QPushButton::clicked, this, [this] {
		if (!m_lastExe.isEmpty())
			m_ctx->restartServer();
	});
	connect(ctx, &PdAppContext::gatewayChanged, this, &PdServerPage::refreshHeader);
	connect(ctx->server, &PdServerProcess::stateChanged, this, &PdServerPage::onState);
	connect(ctx->server, &PdServerProcess::lineAppended, this, &PdServerPage::onLine);
	connect(ctx->hw, &PdHardwareMonitor::sampled, this, &PdServerPage::onSample);

	auto* tick = new QTimer(this);
	tick->setInterval(1000);
	connect(tick, &QTimer::timeout, this, &PdServerPage::refreshHeader);
	tick->start();
	onState(ctx->server->state());
	onSample();
}

void PdServerPage::refreshHeader() {
	const auto st = m_ctx->server->state();
	QColor c = PdTheme::kDim;
	if (st == PdServerProcess::State::Running)
		c = PdTheme::kOk;
	else if (st == PdServerProcess::State::Starting || st == PdServerProcess::State::Stopping)
		c = PdTheme::kWarn;
	else if (st == PdServerProcess::State::Crashed)
		c = PdTheme::kError;
	const bool idle = st == PdServerProcess::State::Stopped && m_ctx->gateway->isListening() && m_ctx->gateway->armed();
	PdTheme::setBadge(m_state, idle ? tr("Idle") : PdServerProcess::stateName(st), c, PdTheme::headingFont());
	if (m_ctx->server->isActive()) {
		const qint64 up = m_ctx->server->startedAt().secsTo(QDateTime::currentDateTime());
		m_info->setText(tr("PID %1 · up %2 · <a style='color:%3' href='%4'>%4</a> · llama-server commit %5, in RAM "
						   "%6")
							.arg(m_ctx->server->pid())
							.arg(PdFormat::duration(up))
							.arg(PdTheme::colorHex(PdTheme::kAccent), m_ctx->publicUrl())
							.arg(bytes(double(m_ctx->server->privateBytes())),
								 bytes(double(m_ctx->server->workingSetBytes()))) +
						speedText());
	} else if (st == PdServerProcess::State::Stopped && m_ctx->gateway->isListening() && m_ctx->gateway->armed()) {
		m_info->setText(tr("Idle. Paddock answers on %1 and loads the model when a request comes in.")
							.arg(m_ctx->publicUrl()));
	} else if (st == PdServerProcess::State::Stopped && m_ctx->server->lines().isEmpty()) {
		m_info->setText(tr("Not running. Start a model from the Configure or Models page."));
	}
	m_open->setEnabled(st == PdServerProcess::State::Running);
	m_web->setVisible(m_ctx->activeConfig.webAccess);
	m_stop->setEnabled(m_ctx->server->isActive());
	m_stop->setText(m_ctx->stopText());
	m_stop->setToolTip(m_ctx->server->isActive() ? m_ctx->stopToolTip() : QString());
	m_restart->setEnabled(!m_lastExe.isEmpty() && st != PdServerProcess::State::Stopping);
}

void PdServerPage::onState(PdServerProcess::State s) {
	if (s == PdServerProcess::State::Starting) {
		m_stats = {};
		m_stats.started = QDateTime::currentDateTime();
		m_stats.vramTotal = m_ctx->hw->snapshot().vramTotal();
		m_lowCommitStrikes = 0;
		m_lastExe = PdSettings::llamaServerExe();
		m_lastArgs = m_ctx->runningConfig.buildArgs();
		m_log->clear();
		m_diagCard->hide();
	}
	if (s == PdServerProcess::State::Crashed) {
		m_stats.ended = QDateTime::currentDateTime();
		diagnose(m_ctx->server->exitCode());
	} else if (s == PdServerProcess::State::Stopped) {
		m_stats.ended = QDateTime::currentDateTime();
		if (m_stats.watchdogStopped)
			diagnose(m_ctx->server->exitCode());
	}
	refreshHeader();
	onSample();
}

void PdServerPage::onLine(const QString& line) {
	// llama-server logs "n_gen = ..., tg = ..." every ~3 s while it writes, and "eval time" when it is done
	if (line.contains(QLatin1String("n_gen =")))
		m_lastProgress.start();
	else if (line.contains(QLatin1String(" eval time =")))
		m_lastProgress.invalidate();
	const QString f = m_filter->text();
	if (!f.isEmpty() && !line.contains(f, Qt::CaseInsensitive))
		return;
	auto* bar = m_log->verticalScrollBar();
	const bool selecting = m_log->textCursor().hasSelection() ||
						   ((QApplication::mouseButtons() & Qt::LeftButton) && m_log->viewport()->underMouse());
	const bool follow = m_follow->isChecked() && !selecting;
	const int at = bar->value();
	const int before = m_log->blockCount();
	const bool wasEmpty = m_log->document()->isEmpty();
	m_logUpdating = true;
	QTextCursor selection = m_log->textCursor();
	const bool atEnd = selection.hasSelection() && selection.selectionEnd() >= m_log->document()->characterCount() - 1;
	QTextCursor from(m_log->document()), to(m_log->document()); // its two ends, kept where they are
	from.setPosition(selection.anchor());
	to.setPosition(selection.position());
	from.setKeepPositionOnInsert(true);
	to.setKeepPositionOnInsert(true);
	m_log->appendHtml(lineHtml(line)); // scrolls by itself when at the end
	if (atEnd) { // a selection up to the end would take in the new line
		selection.setPosition(from.position());
		selection.setPosition(to.position(), QTextCursor::KeepAnchor);
		m_log->setTextCursor(selection);
	}
	// a full log drops its first lines: move along, so the text being read stays where it is
	const int dropped = wasEmpty ? 0 : std::max(0, before + 1 - m_log->blockCount());
	bar->setValue(follow ? bar->maximum() : std::max(0, at - dropped));
	m_logUpdating = false;
	if (!follow && m_follow->isChecked())
		syncFollow();
}

void PdServerPage::syncFollow() {
	const auto* bar = m_log->verticalScrollBar();
	m_follow->setChecked(bar->value() >= bar->maximum());
}

void PdServerPage::scrollLogToEnd() {
	m_logUpdating = true;
	m_log->verticalScrollBar()->setValue(m_log->verticalScrollBar()->maximum());
	m_logUpdating = false;
	m_follow->setChecked(true);
}

void PdServerPage::rebuildLog() {
	m_logUpdating = true;
	m_log->clear();
	const QString f = m_filter->text();
	QStringList html;
	const auto& lines = m_ctx->server->lines();
	for (int i = std::max(0, int(lines.size()) - 6000); i < lines.size(); ++i)
		if (f.isEmpty() || lines[i].contains(f, Qt::CaseInsensitive))
			html << lineHtml(lines[i]);
	m_log->appendHtml(html.join("<br>"));
	scrollLogToEnd();
}

void PdServerPage::onSample() {
	auto* mon = m_ctx->hw;
	const auto& s = mon->snapshot();
	m_gpuUtil->setSeries(mon->gpuUtilHistory());
	m_gpuTemp->setSeries(mon->gpuTempHistory());
	m_vram->setSeries(mon->vramUsedHistory());
	m_vram->setMaximum(double(s.vramTotal()));
	m_cpu->setSeries(mon->cpuLoadHistory());
	m_ram->setSeries(mon->ramUsedHistory());
	m_ram->setMaximum(double(s.mem.totalPhys));
	m_commit->setSeries(mon->commitUsedHistory());
	m_commit->setMaximum(double(s.mem.commitLimit) * 1.02);
	m_commit->setLimit(double(s.mem.commitLimit));

	int gpuTemp = 0, gpuUtil = 0;
	double power = 0;
	qint64 vramUsed = 0;
	for (const auto& g : s.gpus) {
		gpuTemp = std::max(gpuTemp, g.tempC);
		gpuUtil = std::max(gpuUtil, g.utilPct);
		power += g.powerW;
		vramUsed += g.vramUsed;
	}
	m_gpuUtil->setValueText(power > 0 ? QStringLiteral("%1% · %2 W").arg(gpuUtil).arg(power, 0, 'f', 0)
									  : QStringLiteral("%1%").arg(gpuUtil));
	m_gpuTemp->setValueText(gpuTemp > 0 ? QStringLiteral("%1 °C").arg(gpuTemp) : tr("not reported"));
	m_vram->setValueText(tr("%1 / %2").arg(bytes(double(vramUsed)), bytes(double(s.vramTotal()))));
	m_cpu->setValueText(QStringLiteral("%1%").arg(mon->cpuLoadPct(), 0, 'f', 0));
	m_ram->setValueText(tr("%1 free").arg(bytes(double(s.mem.availPhys))));
	m_commit->setValueText(tr("%1 headroom").arg(bytes(double(s.mem.commitAvail))));

	// ── live health / prediction ────────────────────────────────────────────
	QStringList warn;
	int level = 0;
	QList<int> levels;
	auto add = [&](int lvl, const QString& text) {
		level = std::max(level, lvl);
		levels << lvl;
		warn << QStringLiteral("<span style='color:%1'>%2 %3</span>")
					.arg(PdTheme::colorHex(lvl == 2	  ? PdTheme::kError
										   : lvl == 1 ? PdTheme::kWarn
													  : PdTheme::kDim),
						 lvl == 2 ? "✖" : lvl == 1 ? "⚠" : "ℹ", text.toHtmlEscaped());
	};
	// how much of the running model the plan said won't fit in RAM (then a full RAM is expected)
	qint64 plannedOverflow = 0;
	qint64 plannedWeightOverflow = 0;
	if (m_ctx->server->isActive())
		for (const auto& m : m_ctx->scan.models)
			if (m.id == m_ctx->activeConfig.modelPath) {
				PdPlannerInput in;
				in.model = &m;
				in.hw = &s;
				in.cfg = m_ctx->activeConfig;
				in.llamaExe = QStringLiteral("x");
				in.serverRunning = true;
				in.baselineGpuUsed = m_ctx->baselineGpuUsed;
				in.baselineRamAvail = m_ctx->baselineRamAvail;
				in.baselineCommitAvail = m_ctx->baselineCommitAvail;
				const PdPlan p = PdPlanner::plan(in);
				plannedOverflow = p.weightOverflow + p.tableOverflow;
				plannedWeightOverflow = p.weightOverflow;
				break;
			}
	const qint64 commitAvail = s.mem.commitAvail;
	if (commitAvail < 1 * GiB)
		add(2, tr("Commit headroom is %1 — Windows is about to refuse memory").arg(bytes(double(commitAvail))));
	else if (commitAvail < 3 * GiB)
		add(1, tr("Commit headroom down to %1").arg(bytes(double(commitAvail))));
	if (s.mem.availPhys < 768 * MiB) {
		if (plannedOverflow > 0 && commitAvail >= 3 * GiB)
			// file-backed model pages: Windows drops and re-reads them, nothing can run out
			add(0, tr("RAM is full of model data, as planned: %1 of the model doesn't fit and is re-read from the "
					  "SSD. That costs speed, not stability.")
					   .arg(bytes(double(plannedOverflow))));
		else
			add(1, tr("Free RAM is %1: Windows is paging, generation will stall").arg(bytes(double(s.mem.availPhys))));
	}
	for (const auto& g : s.gpus)
		if (g.vramTotal > 0 && !g.simulated && g.vramFree < 256 * MiB)
			add(1, (s.gpus.size() > 1 ? tr("VRAM almost full on GPU %1 (%2 free): a spike can crash llama-server or the driver")
											.arg(g.index)
									  : tr("VRAM almost full (%2 free): a spike can crash llama-server or the driver"))
					   .arg(bytes(double(g.vramFree))));
	// Only with a full card: a model waking from sleep also has more allocated than is in VRAM yet
	if (const qint64 spilled = m_ctx->gpuWatch->spilledBytes(); spilled > 0 && m_ctx->server->isActive() &&
		std::any_of(s.gpus.cbegin(), s.gpus.cend(),
					[](const PdGpuInfo& g) { return g.vramTotal > 0 && !g.simulated && g.vramFree < 1 * GiB; }))
		add(1, tr("Windows moved about %1 of the model from VRAM to RAM to make room for another program, so replies "
				  "can be many times slower. Close programs that use the GPU, and the model moves back with its next "
				  "replies. Or leave more VRAM free on the Configure page (smaller expert cache or context).")
				   .arg(bytes(double(spilled))));
	if (gpuTemp >= 90)
		add(2, tr("GPU at %1 °C: check cooling, it will throttle").arg(gpuTemp));
	else if (gpuTemp >= 83)
		add(1, tr("GPU running hot (%1 °C)").arg(gpuTemp));
	// The driver lowers the memory clock of a GPU that mostly waits (P3 and below on Windows). P2, the normal
	// state for CUDA, is within a few percent of the maximum. Only while a reply is being written: an idle
	// GPU is meant to clock down.
	const PdGpuInfo* slow = nullptr;
	if (m_ctx->server->isActive() && m_lastProgress.isValid() && m_lastProgress.elapsed() < 6000) {
		const QList<int> use = m_ctx->activeConfig.gpuList();
		for (const auto& g : s.gpus)
			if (!slow && !g.simulated && (use.isEmpty() || use.contains(g.index)) && g.memClockMHz > 0 &&
				g.memClockMHz < g.memClockMaxMHz * 0.7)
				slow = &g;
	}
	if (!slow)
		m_slowClocks.invalidate();
	else if (!m_slowClocks.isValid())
		m_slowClocks.start();
	if (slow && m_slowClocks.elapsed() >= 5000) {
		const QString what = tr("%1 runs at a reduced memory clock while writing (P%2, %3 of %4 MHz)")
								 .arg(PdHardware::shortGpuName(slow->name))
								 .arg(slow->pstate)
								 .arg(slow->memClockMHz)
								 .arg(slow->memClockMaxMHz);
		if (plannedWeightOverflow > 0)
			add(1, tr("%1: it is waiting for weights that don't fit in RAM (%2). Use a shorter context, fewer CPU "
					  "expert layers or close programs.")
					   .arg(what, bytes(double(plannedWeightOverflow))));
		else if (mon->cpuLoadPct() >= 85)
			add(1, tr("%1: it is waiting for the CPU, which is at %2%. Other programs, such as a compiler, slow the "
					  "part of the model that runs there.")
					   .arg(what)
					   .arg(mon->cpuLoadPct(), 0, 'f', 0));
		else
			add(1, tr("%1: the driver treats it as idle between its turns. Put more of the model on one GPU.").arg(what));
	}
	if (s.pageFile.missing())
		add(1, tr("No page file: memory overshoot fails hard"));

	if (m_ctx->server->isActive()) {
		// run statistics for the crash report
		if (m_stats.minCommitAvail < 0 || commitAvail < m_stats.minCommitAvail)
			m_stats.minCommitAvail = commitAvail;
		if (m_stats.minRamAvail < 0 || s.mem.availPhys < m_stats.minRamAvail)
			m_stats.minRamAvail = s.mem.availPhys;
		m_stats.peakVramUsed = std::max(m_stats.peakVramUsed, vramUsed);
		m_stats.peakGpuTempC = std::max(m_stats.peakGpuTempC, gpuTemp);
		m_stats.peakPrivateBytes = std::max(m_stats.peakPrivateBytes, m_ctx->server->privateBytes());

		// watchdog
		const qint64 limit = qint64(PdSettings::watchdogMinCommitMiB()) * MiB;
		m_lowCommitStrikes = commitAvail < limit ? m_lowCommitStrikes + 1 : 0;
		if (m_watchdog->isChecked() && m_lowCommitStrikes >= 3 && !m_stats.watchdogStopped) {
			m_stats.watchdogStopped = true;
			m_stats.watchdogReason =
				tr("Free commit memory stayed below %1 for 3 seconds (llama-server was using %2). Stopping it "
				   "prevents Windows from failing allocations across the whole system.")
					.arg(bytes(double(limit)), bytes(double(m_ctx->server->privateBytes())));
			m_ctx->server->appendNote(tr("Watchdog: ") + m_stats.watchdogReason);
			m_ctx->disarm(tr("Paddock's watchdog stopped llama-server because Windows was running out of memory. "
							 "Start it again in Paddock."));
			m_ctx->server->stop();
		}
	}

	if (warn.isEmpty())
		m_health->setText(QStringLiteral("<span style='color:%1'>✔ %2</span>")
							  .arg(PdTheme::colorHex(PdTheme::kOk),
								   m_ctx->server->isActive() ? tr("All resources within safe limits")
															 : tr("System ready")));
	else
		m_health->setText(warn.join("<br>"));
	// status bar: the most serious line; information alone stays out of it
	QString summary;
	if (level > 0)
		summary = QString(warn.at(int(levels.indexOf(level)))).remove(QRegularExpression("<[^>]*>"));
	if (summary != m_healthSummary) {
		m_healthSummary = summary;
		emit healthChanged(summary, level);
	}
}

void PdServerPage::diagnose(int exitCode) {
	const QStringList lines = m_ctx->server->lines();
	const PdRunStats stats = m_stats;
	m_diagCard->show();
	m_diag->setText(tr("Analysing the crash (log, memory trend, Windows event log)…"));
	auto* w = new QFutureWatcher<QList<PdWindowsEvent>>(this);
	connect(w, &QFutureWatcher<QList<PdWindowsEvent>>::finished, this, [=, this] {
		const auto events = w->result();
		w->deleteLater();
		const PdDiagnosis d = PdDiagnostics::analyze(exitCode, lines, stats, events);
		// write a report next to the settings
		const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/crash-reports";
		QDir().mkpath(dir);
		const QString path = dir + "/llama-server-" + stats.ended.toString("yyyyMMdd-HHmmss") + ".txt";
		QFile f(path);
		if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
			QStringList r;
			r << "Paddock crash report" << stats.ended.toString(Qt::ISODate) << QString() << "Diagnosis: " + d.title
			  << d.explanation << QString() << "Suggested fixes:";
			for (const auto& x : d.fixes)
				r << "  - " + x;
			r << QString() << "Evidence:";
			for (const auto& x : d.evidence)
				r << "  " + x;
			r << QString() << "Command: " + m_lastExe + " " + m_lastArgs.join(' ').replace(
																QRegularExpression("--api-key \\S+"), "--api-key ***")
			  << QString() << "Log:" << lines;
			f.write(r.join('\n').toUtf8());
		}
		showDiagnosis(d, path);
		emit crashDiagnosed(d.title);
	});
	w->setFuture(QtConcurrent::run(
		[from = stats.started, to = stats.ended] { return PdDiagnostics::recentEvents(from, to); }));
}

void PdServerPage::showDiagnosis(const PdDiagnosis& d, const QString& reportPath) {
	QString html = QStringLiteral("<b style='color:%1; font-size:11pt'>%2</b><br>%3")
					   .arg(PdTheme::colorHex(PdTheme::kError), d.title.toHtmlEscaped(), d.explanation.toHtmlEscaped());
	if (!d.fixes.isEmpty()) {
		html += tr("<p style='margin:8px 0 2px 0'><b>Try:</b></p>");
		for (const auto& f : d.fixes)
			html += "• " + f.toHtmlEscaped() + "<br>";
	}
	if (!d.evidence.isEmpty()) {
		html += QStringLiteral("<p style='margin:8px 0 2px 0; color:%1'>").arg(PdTheme::colorHex(PdTheme::kDim));
		for (const auto& e : d.evidence)
			html += e.toHtmlEscaped() + "<br>";
		html += "</p>";
	}
	html += tr("<a style='color:%1' href='%2'>Open full report</a>")
				.arg(PdTheme::colorHex(PdTheme::kAccent), reportPath.toHtmlEscaped());
	m_diag->setText(html);
}

QString PdServerPage::speedText() const {
	const PdSpeedSample& sp = m_ctx->server->lastSpeed();
	if (!sp.at.isValid())
		return tr("<br>Speed: send a prompt and the measured speed shows here.");
	QString t = tr("<br>Last reply: <b style='color:%1'>%2 tok/s</b> (%3 tokens) · prompt %4 tok/s (%5 tokens)")
					.arg(PdTheme::colorHex(PdTheme::kOk))
					.arg(sp.genTps, 0, 'f', 1)
					.arg(sp.genTokens)
					.arg(sp.promptTps, 0, 'f', 0)
					.arg(sp.promptTokens);
	if (sp.draftAccept >= 0)
		t += tr(" · draft acceptance %1%").arg(sp.draftAccept * 100, 0, 'f', 0);
	return t;
}
