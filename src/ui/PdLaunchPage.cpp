#include "ui/PdLaunchPage.h"

#include "core/PdFormat.h"
#include "core/PdSettings.h"
#include "core/PdShortcut.h"
#include "core/PdWebTools.h"
#include "ui/PdAppContext.h"
#include "ui/PdMakerIcons.h"
#include "ui/PdMemoryBar.h"
#include "ui/PdTheme.h"

#include <QIcon>
#include <algorithm>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRandomGenerator>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QTcpServer>
#include <QVBoxLayout>

using PdFormat::bytes;
using PdFormat::GiB;
using PdFormat::MiB;

namespace {

QComboBox* combo(const QStringList& items, QWidget* parent = nullptr) {
	auto* c = new QComboBox(parent);
	c->addItems(items);
	return c;
}

QSpinBox* spin(int min, int max, int step = 1, const QString& special = {}) {
	auto* s = new QSpinBox;
	s->setRange(min, max);
	s->setSingleStep(step);
	if (!special.isEmpty())
		s->setSpecialValueText(special);
	return s;
}

QDoubleSpinBox* dspin(double min, double max, double step, int decimals) {
	auto* s = new QDoubleSpinBox;
	s->setRange(min, max);
	s->setSingleStep(step);
	s->setDecimals(decimals);
	return s;
}

const QStringList kCacheTypes = {"f16", "q8_0", "q4_0", "q4_1", "q5_0", "q5_1", "iq4_nl", "bf16", "f8_e4m3", "f32"};

QList<int> contextSteps(qint64 maxCtx) {
	QList<int> steps;
	for (int c = 2048; c <= 1048576; c *= 2) {
		if (maxCtx > 0 && c > maxCtx)
			break;
		steps << c;
	}
	if (maxCtx > 0 && (steps.isEmpty() || steps.last() < maxCtx) && maxCtx <= 1048576)
		steps << int(maxCtx);
	if (steps.isEmpty())
		steps << 4096;
	return steps;
}

QString generateKey() {
	QString k = QStringLiteral("sk-llama-");
	for (int i = 0; i < 40; ++i)
		k += QStringLiteral("0123456789abcdef").at(QRandomGenerator::system()->bounded(16));
	return k;
}

} // namespace

PdLaunchPage::PdLaunchPage(PdAppContext* ctx, QWidget* parent) : QWidget(parent), m_ctx(ctx) {
	auto* page = new QVBoxLayout(this);
	page->setContentsMargins(24, 20, 24, 16);
	page->setSpacing(10);
	auto* head = new QHBoxLayout;
	head->addWidget(PdTheme::heading(tr("Configure")));
	head->addStretch();
	head->addWidget(new QLabel(tr("✨ Recommended settings:")));
	const struct {
		PdProfile profile;
		QString label;
		QString tip;
	} presets[] = {
		{PdProfile::Fast, tr("Fast"),
		 tr("Fastest replies: a smaller context window (about 6% of VRAM) leaves the most VRAM for the model. "
			"Resets every option.")},
		{PdProfile::Balanced, tr("Balanced"),
		 tr("A large context window (about 12% of VRAM) with nearly the full speed. Resets every option.")},
		{PdProfile::LongContext, tr("Long context"),
		 tr("The biggest context window that still runs well (up to about 35% of VRAM). Writing is slower, "
			"since less VRAM is left for the model. Resets every option.")},
	};
	for (const auto& pr : presets) {
		auto* b = new QPushButton(pr.label);
		b->setCheckable(true);
		b->setToolTip(pr.tip);
		b->setProperty("profile", PdPlanner::profileToString(pr.profile));
		connect(b, &QPushButton::clicked, this, [this, p = pr.profile] { applyRecommendation(p); });
		head->addWidget(b);
		m_profileButtons << b;
	}
	page->addLayout(head);

	auto* split = new QSplitter(Qt::Horizontal);
	// keep the form's scrollbar off the splitter grip (layout margins only move content, not the scrollbar)
	auto* formWrap = new QWidget;
	auto* fwl = new QHBoxLayout(formWrap);
	fwl->setContentsMargins(0, 0, 6, 0);
	fwl->addWidget(buildForm());
	split->addWidget(formWrap);
	split->addWidget(buildPlanPanel());
	split->setStretchFactor(0, 3);
	split->setStretchFactor(1, 2);
	split->setSizes({620, 480});
	page->addWidget(split, 1);

	m_saveTimer.setSingleShot(true);
	m_saveTimer.setInterval(600);
	connect(&m_saveTimer, &QTimer::timeout, this, [this] {
		if (!m_cfg.modelPath.isEmpty())
			PdSettings::setLaunchConfig(m_cfg.modelPath, m_cfg);
	});
	m_recomputeTimer.setSingleShot(true);
	m_recomputeTimer.setInterval(150);
	connect(&m_recomputeTimer, &QTimer::timeout, this, &PdLaunchPage::recompute);


	connect(ctx, &PdAppContext::modelsChanged, this, &PdLaunchPage::populateModels);
	connect(ctx->hw, &PdHardwareMonitor::sampled, this, [this] {
		const auto n = m_ctx->hw->snapshot().gpus.size();
		if ((n > 1 ? n : 0) != m_gpuChecks.size())
			rebuildGpuChoices();
	});
	connect(ctx->hw, &PdHardwareMonitor::staticInfoReady, this, [this] {
		rebuildGpuChoices();
		if (m_provisional)
			applyRecommendation(PdPlanner::profileFromString(m_profile)); // redo with the full hardware picture
		m_recomputeTimer.start();
	});
	connect(ctx, &PdAppContext::llamaChanged, this, [this] { m_recomputeTimer.start(); });
	connect(ctx, &PdAppContext::gatewayChanged, this, &PdLaunchPage::updateServerButtons);
	connect(ctx->server, &PdServerProcess::stateChanged, this, [this] {
		updateServerButtons();
		m_recomputeTimer.start();
	});
	// keep the plan honest as free memory changes, but not every second
	auto* slow = new QTimer(this);
	slow->setInterval(5000);
	connect(slow, &QTimer::timeout, this, [this] {
		if (isVisible())
			recompute();
	});
	slow->start();
	populateModels();
	updateServerButtons();
}

QWidget* PdLaunchPage::buildForm() {
	auto* scroll = new QScrollArea;
	scroll->setWidgetResizable(true);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scroll->setFrameShape(QFrame::NoFrame);
	auto* w = new QWidget;
	scroll->setWidget(w);
	auto* v = new QVBoxLayout(w);
	v->setContentsMargins(0, 0, 14, 0);
	v->setSpacing(10);

	auto group = [&](const QString& title) {
		auto* g = new QGroupBox(title);
		auto* f = new QFormLayout(g);
		f->setLabelAlignment(Qt::AlignRight);
		f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
		f->setHorizontalSpacing(12);
		v->addWidget(g);
		return f;
	};

	// model
	auto* f = group(tr("Model"));
	m_model = new QComboBox;
	m_model->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	f->addRow(tr("Model"), m_model);
	m_ple = new QComboBox;
	m_ple->setToolTip(tr("Extra shard passed with --ple, e.g. an Unsloth engram table that replaces the quant's "
						 "own table file"));
	f->addRow(tr("Table file (--ple)"), m_ple);
	m_vision = new QComboBox;
	m_vision->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	m_vision->setToolTip(tr("Vision projector (--mmproj): lets the model read images you paste into the chat. "
							"Costs about its file size in VRAM, which then holds fewer experts."));
	f->addRow(tr("Vision (--mmproj)"), m_vision);
	m_visionHd = new QCheckBox(tr("High-detail images"));
	m_visionHd->setToolTip(
		tr("Qwen-VL projectors: adds --image-min-tokens %1 --image-max-tokens %2.\n"
		   "Needed for grounding (asking where things are in an image, with boxes) and helps with fine print in "
		   "big images.\nEvery image then takes at least %1 tokens of context, encoding is slower, and the "
		   "image encoder needs about 250 MB more VRAM. Plain chat about pasted images doesn't need it.")
			.arg(PdLaunchConfig::kVisionHdMinTokens)
			.arg(PdLaunchConfig::kVisionHdMaxTokens));
	f->addRow({}, m_visionHd);
	m_modelForm = f;
	m_lookupCpu = new QCheckBox(tr("Keep lookup table in system RAM"));
	m_lookupCpu->setToolTip(tr("Adds -ot per_layer_token_embd=CPU: the table is read a few rows per token, so VRAM "
							   "is better spent on experts."));
	f->addRow({}, m_lookupCpu);
	m_alias = new QLineEdit;
	m_alias->setPlaceholderText(tr("name clients use, e.g. qwen4-35b-a3b"));
	m_alias->setToolTip(tr("--alias: the model id the server reports. Coding tools use this name."));
	f->addRow(tr("Alias"), m_alias);

	// context
	f = group(tr("Context window"));
	auto* ctxRow = new QHBoxLayout;
	m_ctxSlider = new QSlider(Qt::Horizontal);
	// in thousands of tokens (1k = 1024), like llama.cpp's own sizes (32k = 32768)
	m_ctxSpin = spin(1, 1024, 1);
	m_ctxSpin->setSuffix(tr("k tokens"));
	ctxRow->addWidget(m_ctxSlider, 1);
	ctxRow->addWidget(m_ctxSpin);
	f->addRow(tr("Size"), ctxRow);
	m_ctxInfo = PdTheme::dim({});
	f->addRow({}, m_ctxInfo);
	auto* kvRow = new QHBoxLayout;
	m_cacheK = combo(kCacheTypes);
	m_cacheV = combo(kCacheTypes);
	kvRow->addWidget(new QLabel(tr("K")));
	kvRow->addWidget(m_cacheK);
	kvRow->addWidget(new QLabel(tr("V")));
	kvRow->addWidget(m_cacheV);
	kvRow->addStretch();
	f->addRow(tr("KV cache type"), kvRow);
	m_parallel = spin(0, 16, 1, tr("auto"));
	m_parallel->setToolTip(tr("-np: parallel request slots. 1 is best for a single user or coding agent."));
	f->addRow(tr("Parallel slots"), m_parallel);
	m_fa = combo({"on", "auto", "off"});
	f->addRow(tr("Flash attention"), m_fa);
	auto* bRow = new QHBoxLayout;
	m_ubatch = spin(0, 8192, 256, tr("default (512)"));
	m_ubatch->setToolTip(tr("-ub: prompt tokens processed per step. Bigger is faster for long prompts, above all "
							"when experts sit in RAM, but costs VRAM (about 1 MB per token with a large vocabulary)."));
	m_batch = spin(0, 8192, 256, tr("default (2048)"));
	m_batch->setToolTip(tr("-b: prompt tokens per batch; must be at least the micro-batch"));
	bRow->addWidget(new QLabel(tr("micro")));
	bRow->addWidget(m_ubatch);
	bRow->addWidget(new QLabel(tr("batch")));
	bRow->addWidget(m_batch);
	bRow->addStretch();
	f->addRow(tr("Prompt batch"), bRow);

	// placement
	f = group(tr("GPU placement"));
	m_placeForm = f;
	m_gpuRow = new QWidget;
	m_gpuRowLayout = new QHBoxLayout(m_gpuRow);
	m_gpuRowLayout->setContentsMargins(0, 0, 0, 0);
	m_gpuRowLayout->setSpacing(14);
	m_gpuRow->setToolTip(tr("-dev: the GPUs llama-server may use. With several, it gives each a run of layers "
							"with their KV cache, so their VRAM adds up."));
	f->addRow(tr("Use GPUs"), m_gpuRow);
	f->setRowVisible(m_gpuRow, false);
	m_autoFit = new QRadioButton(tr("Automatic (-fit): llama.cpp fills VRAM, experts spill to RAM"));
	m_manualFit = new QRadioButton(tr("Manual layers"));
	f->addRow(m_autoFit);
	m_fitt = spin(256, 8192, 256);
	m_fitt->setSuffix(tr(" MiB free"));
	m_fitt->setToolTip(tr("-fitt: VRAM left untouched for the desktop, browser and driver"));
	f->addRow(tr("Fit margin"), m_fitt);
	f->addRow(m_manualFit);
	m_ngl = spin(-1, 999, 1, tr("all"));
	f->addRow(tr("GPU layers (-ngl)"), m_ngl);
	m_ncmoe = spin(0, 999);
	m_ncmoe->setToolTip(tr("--n-cpu-moe: keep the experts of the first N layers in system RAM"));
	f->addRow(tr("Expert layers on CPU"), m_ncmoe);
	m_moeCache = spin(0, 262144, 256, tr("off"));
	m_moeCache->setSuffix(tr(" MiB"));
	m_moeCache->setToolTip(tr("--moe-cache-mib: VRAM that keeps the most used of the experts held in RAM. With "
							  "all experts on the CPU and the free VRAM given to this cache, MoE models write "
							  "much faster than with the experts of fixed layers on the GPU."));
	f->addRow(tr("Expert cache"), m_moeCache);
	m_tsplit = new QLineEdit;
	m_tsplit->setPlaceholderText(tr("by free VRAM"));
	m_tsplit->setToolTip(tr("-ts: how many layers each GPU gets, in order, e.g. 18,24. “Recommended settings” works "
							"it out; leave empty to split by free VRAM."));
	f->addRow(tr("Layers per GPU"), m_tsplit);
	f->setRowVisible(m_tsplit, false);

	// CPU & memory
	f = group(tr("CPU && memory"));
	auto* thRow = new QHBoxLayout;
	m_threads = spin(0, 256, 1, tr("default"));
	m_threadsBatch = spin(0, 256, 1, tr("default"));
	thRow->addWidget(new QLabel(tr("generate")));
	thRow->addWidget(m_threads);
	thRow->addWidget(new QLabel(tr("prompt")));
	thRow->addWidget(m_threadsBatch);
	thRow->addStretch();
	f->addRow(tr("Threads"), thRow);
	m_repack = new QCheckBox(tr("Repack CPU weights"));
	m_repack->setToolTip(tr("Faster CPU math, but copies the CPU-side weights into private memory (counts against "
							"commit). Off = --no-repack."));
	f->addRow({}, m_repack);
	m_cram = new QComboBox;
	m_cram->addItem(tr("Default (up to 8 GB)"), -2);
	m_cram->addItem(tr("Off"), 0);
	m_cram->addItem(tr("1 GB"), 1024);
	m_cram->addItem(tr("2 GB"), 2048);
	m_cram->addItem(tr("4 GB"), 4096);
	m_cram->addItem(tr("Unlimited"), -1);
	m_cram->setToolTip(tr("-cram: RAM used to keep earlier prompts for fast re-use"));
	f->addRow(tr("Prompt cache"), m_cram);
	m_loadMode = combo({"auto", "mmap", "none", "mlock", "mmap+mlock", "dio"});
	m_loadMode->setToolTip(tr("auto/mmap maps the file (RAM can drop pages and re-read them); none/mlock read "
							  "everything into private memory"));
	f->addRow(tr("Load mode"), m_loadMode);

	// chat
	f = group(tr("Chat behaviour"));
	m_jinja = new QCheckBox(tr("Use the model's chat template (--jinja)"));
	f->addRow({}, m_jinja);
	m_webAccess = new QCheckBox(tr("Web access in Llama Chat: search and read pages"));
	m_webAccess->setToolTip(tr("Gives Llama Chat two tools, built into Paddock: a DuckDuckGo search and a page reader. The model "
								 "decides when to use them, so what you ask can lead to searches and page visits. "
								 "Only public sites can be read, not this PC or your network. Coding tools are not affected; "
								 "they have their own web features."));
	auto* webLog = new QPushButton(tr("Web activity…"));
	webLog->setToolTip(tr("What Llama Chat searched and read, and which sites it may open"));
	connect(webLog, &QPushButton::clicked, m_ctx, &PdAppContext::showWebActivity);
	auto* wRow = new QHBoxLayout;
	wRow->addWidget(m_webAccess);
	wRow->addWidget(webLog);
	wRow->addStretch();
	f->addRow({}, wRow);
	m_reasoning = combo({"default", "minimal", "low", "medium", "high", "xhigh", "max"});
	f->addRow(tr("Reasoning effort"), m_reasoning);
	m_reasoning->setToolTip(tr("How long the model thinks before it answers; the levels are the ones this model "
							   "knows. A coding tool that sets its own effort (Claude Code's /effort) overrides this "
							   "for its requests while Paddock answers on the server port."));
	m_reasoningPreserve = new QCheckBox(tr("Keep reasoning of earlier turns in history"));
	f->addRow({}, m_reasoningPreserve);
	m_setSampling = new QCheckBox(tr("Set sampling parameters"));
	f->addRow({}, m_setSampling);
	auto* sRow = new QHBoxLayout;
	m_temp = dspin(0, 2, 0.05, 2);
	m_topP = dspin(0, 1, 0.01, 2);
	m_topK = spin(0, 500);
	m_minP = dspin(0, 1, 0.01, 2);
	delete sRow;
	auto* sGrid = new QGridLayout;
	sGrid->setHorizontalSpacing(8);
	int si = 0;
	for (auto [label, sw] : std::initializer_list<std::pair<const char*, QWidget*>>{
			 {"temp", m_temp}, {"top-p", m_topP}, {"top-k", m_topK}, {"min-p", m_minP}}) {
		sGrid->addWidget(new QLabel(QString::fromLatin1(label)), si / 2, (si % 2) * 2);
		sGrid->addWidget(sw, si / 2, (si % 2) * 2 + 1);
		++si;
	}
	sGrid->setColumnStretch(4, 1);
	f->addRow(tr("Sampling"), sGrid);

	// speculative
	f = group(tr("Speculative decoding"));
	m_specType = combo({"none", "draft-mtp", "ngram-mod", "ngram-simple", "draft-simple", "draft-eagle3"});
	m_specType->setToolTip(tr("draft-mtp: multi-token prediction. Uses the head file below if set, otherwise the "
							  "head built into the model"));
	f->addRow(tr("Type"), m_specType);
	m_specNMax = spin(1, 16);
	f->addRow(tr("Draft tokens"), m_specNMax);
	auto* dRow = new QHBoxLayout;
	m_draftModel = new QLineEdit;
	m_draftModel->setPlaceholderText(tr("empty = built-in MTP head; or an mtp-*.gguf head file (-md)"));
	auto* browse = new QPushButton(tr("…"));
	browse->setFixedWidth(34);
	connect(browse, &QPushButton::clicked, this, [this] {
		const QString p = QFileDialog::getOpenFileName(this, tr("Draft model"), {}, tr("GGUF (*.gguf)"));
		if (!p.isEmpty())
			m_draftModel->setText(QDir::toNativeSeparators(p));
	});
	dRow->addWidget(m_draftModel);
	dRow->addWidget(browse);
	f->addRow(tr("Draft model"), dRow);

	// server
	f = group(tr("Server"));
	m_host = combo({"127.0.0.1", "0.0.0.0"});
	m_host->setEditable(true);
	m_host->setToolTip(tr("127.0.0.1 = this PC only; 0.0.0.0 = reachable from your network"));
	f->addRow(tr("Host"), m_host);
	m_port = spin(1, 65535);
	f->addRow(tr("Port"), m_port);
	auto* kRow = new QHBoxLayout;
	m_apiKey = new QLineEdit;
	m_apiKey->setEchoMode(QLineEdit::Password);
	m_apiKey->setPlaceholderText(tr("optional"));
	auto* show = new QPushButton(tr("Show"));
	show->setCheckable(true);
	connect(show, &QPushButton::toggled, this,
			[this](bool on) { m_apiKey->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password); });
	auto* gen = new QPushButton(tr("Generate"));
	connect(gen, &QPushButton::clicked, this, [this] { m_apiKey->setText(generateKey()); });
	kRow->addWidget(m_apiKey, 1);
	kRow->addWidget(show);
	kRow->addWidget(gen);
	f->addRow(tr("API key"), kRow);
	m_extra = new QLineEdit;
	m_extra->setPlaceholderText(tr("anything else, passed as-is (e.g. --verbose)"));
	f->addRow(tr("Extra arguments"), m_extra);
	v->addStretch();

	// change tracking
	auto changed = [this] { onChanged(); };
	for (auto* c : {m_model, m_ple, m_vision, m_cacheK, m_cacheV, m_fa, m_cram, m_loadMode, m_reasoning, m_specType})
		connect(c, &QComboBox::currentIndexChanged, this, changed);
	connect(m_host, &QComboBox::currentTextChanged, this, changed);
	// the config names this Paddock.exe; written whenever it is ticked, so copied commands work too
	connect(m_webAccess, &QCheckBox::toggled, this, [](bool on) {
		if (on)
			PdWebTools::writeConfig(nullptr);
	});
	connect(m_vision, &QComboBox::currentIndexChanged, this, [this] { updateVisionHd(); });
	for (auto* c : {m_visionHd, m_lookupCpu, m_repack, m_jinja, m_webAccess, m_reasoningPreserve, m_setSampling})
		connect(c, &QCheckBox::toggled, this, changed);
	for (auto* s : {m_ctxSpin, m_parallel, m_batch, m_ubatch, m_fitt, m_ngl, m_ncmoe, m_moeCache, m_threads, m_threadsBatch, m_topK, m_specNMax,
					m_port})
		connect(s, &QSpinBox::valueChanged, this, changed);
	for (auto* s : {m_temp, m_topP, m_minP})
		connect(s, &QDoubleSpinBox::valueChanged, this, changed);
	for (auto* e : {m_alias, m_draftModel, m_apiKey, m_extra, m_tsplit})
		connect(e, &QLineEdit::textChanged, this, changed);
	connect(m_autoFit, &QRadioButton::toggled, this, changed);
	connect(m_ctxSlider, &QSlider::valueChanged, this, [this](int i) {
		if (m_updating)
			return;
		const auto steps = m_ctxSlider->property("steps").value<QList<int>>();
		if (i >= 0 && i < steps.size())
			m_ctxSpin->setValue(std::max(1, steps[i] / 1024));
	});
	connect(m_model, &QComboBox::currentIndexChanged, this, [this] {
		if (m_updating)
			return;
		selectModel(m_model->currentData().toString());
	});
	// long file names must not make the form wider than its column
	for (auto* cb : w->findChildren<QComboBox*>()) {
		cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		cb->setMinimumContentsLength(8);
	}
	w->setMinimumWidth(0);
	return scroll;
}

QWidget* PdLaunchPage::buildPlanPanel() {
	auto* scroll = new QScrollArea;
	scroll->setWidgetResizable(true);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scroll->setFrameShape(QFrame::NoFrame);
	auto* w = new QWidget;
	scroll->setWidget(w);
	auto* v = new QVBoxLayout(w);
	v->setContentsMargins(6, 0, 14, 0);
	v->setSpacing(12);

	QVBoxLayout* b = nullptr;
	v->addWidget(PdTheme::card(tr("Expected on this PC"), w, &b));
	auto* speedRow = new QHBoxLayout;
	m_speed = new QLabel(QStringLiteral("–"));
	m_speed->setObjectName("bigNumber");
	speedRow->addWidget(m_speed);
	m_speedDetail = PdTheme::dim({});
	speedRow->addWidget(m_speedDetail, 1);
	b->addLayout(speedRow);
	m_placement = PdTheme::dim({});
	m_placement->setTextFormat(Qt::RichText);
	b->addWidget(m_placement);
	m_vramBar = new PdMemoryBar;
	m_vramBar->setTitle(tr("VRAM"));
	b->addWidget(m_vramBar);
	m_expectLayout = b;
	m_ramBar = new PdMemoryBar;
	m_ramBar->setTitle(tr("System RAM"));
	b->addWidget(m_ramBar);
	m_commitBar = new PdMemoryBar;
	m_commitBar->setTitle(tr("Commit (RAM + page file)"));
	b->addWidget(m_commitBar);

	v->addWidget(PdTheme::card(tr("Pre-flight checks"), w, &b));
	m_checks = new QLabel;
	m_checks->setTextFormat(Qt::RichText);
	m_checks->setWordWrap(true);
	b->addWidget(m_checks);

	v->addWidget(PdTheme::card(tr("Command"), w, &b));
	m_command = new QPlainTextEdit;
	m_command->setReadOnly(true);
	QFont mono(QStringLiteral("Cascadia Mono"));
	mono.setStyleHint(QFont::Monospace);
	mono.setPointSizeF(8.5);
	m_command->setFont(mono);
	m_command->setMinimumHeight(150);
	m_command->setLineWrapMode(QPlainTextEdit::NoWrap);
	b->addWidget(m_command);
	auto* row = new QHBoxLayout;
	auto* copy = new QPushButton(tr("Copy"));
	auto* bat = new QPushButton(tr("Save .bat"));
	auto* lnk = new QPushButton(tr("Desktop shortcut"));
	row->addWidget(copy);
	row->addWidget(bat);
	row->addWidget(lnk);
	row->addStretch();
	b->addLayout(row);
	connect(copy, &QPushButton::clicked, this, [this] {
		QApplication::clipboard()->setText(
			PdCommandLine::powershell(PdSettings::llamaServerExe(), m_cfg.buildArgs(), false));
	});
	connect(bat, &QPushButton::clicked, this, &PdLaunchPage::saveBat);
	connect(lnk, &QPushButton::clicked, this, &PdLaunchPage::makeShortcut);

	v->addWidget(PdTheme::card(tr("Why these settings"), w, &b));
	m_why = PdTheme::dim({});
	m_why->setTextFormat(Qt::RichText);
	b->addWidget(m_why);
	v->addStretch();

	m_start = new QPushButton(PdAppContext::startText());
	m_start->setIconSize(QSize(16, 16));
	m_start->setIcon(QIcon(QStringLiteral(":/icons/play.svg")));
	m_start->setObjectName("primary");
	m_start->setMinimumHeight(40);
	connect(m_start, &QPushButton::clicked, this, &PdLaunchPage::startOrStop);
	connect(m_ctx, &PdAppContext::requestServerStart, this, [this] { startServer(false); });
	connect(m_ctx, &PdAppContext::modelSettingsChanged, this, [this](const QString& id) {
		const PdLocalModel* m = currentModel();
		if (m && m->id.compare(id, Qt::CaseInsensitive) == 0)
			loadConfig(PdSettings::launchConfig(id)); // the alias, or parts chosen on the Models page
	});
	connect(m_ctx, &PdAppContext::followModel, this, [this](const QString& id) {
		const PdLocalModel* m = currentModel();
		if (!m || m->id.compare(id, Qt::CaseInsensitive) != 0)
			selectModel(id);
	});

	auto* outer = new QWidget;
	auto* ov = new QVBoxLayout(outer);
	ov->setContentsMargins(0, 0, 0, 0);
	ov->addWidget(scroll, 1);
	ov->addWidget(m_start);
	return outer;
}

const PdLocalModel* PdLaunchPage::currentModel() const {
	return m_ctx->model(m_model->currentData().toString());
}

bool PdLaunchPage::visionHdAvailable() const {
	const QString path = m_vision->currentData().toString();
	if (path.isEmpty())
		return false;
	for (const auto& m : m_ctx->scan.models)
		if (m.kind == PdModelKind::Projector && m.id.compare(path, Qt::CaseInsensitive) == 0)
			return m.summary.isQwenVlProjector();
	return false;
}

void PdLaunchPage::updateVisionHd() {
	m_modelForm->setRowVisible(m_visionHd, visionHdAvailable());
}

void PdLaunchPage::populateModels() {
	const QString keep = m_model->currentData().toString().isEmpty() ? PdSettings::lastModel()
																	 : m_model->currentData().toString();
	m_updating = true;
	m_model->clear();
	for (const auto& m : m_ctx->scan.models)
		if (m.kind == PdModelKind::Model)
			m_model->addItem(m_ctx->icons->icon(PdAppContext::makerOf(m)),
							 QStringLiteral("%1  ·  %2").arg(m.displayName, bytes(double(m.sizeBytes))), m.id);
	m_updating = false;
	int idx = m_model->findData(keep, Qt::UserRole, Qt::MatchFixedString);
	if (idx < 0 && m_model->count() > 0)
		idx = 0;
	if (idx >= 0)
		selectModel(m_model->itemData(idx).toString());
	else
		recompute();
}

void PdLaunchPage::fillCompanions(const PdLocalModel* m) {
	const bool was = m_updating;
	m_updating = true;
	m_ple->clear();
	m_ple->addItem(tr("None"), QString());
	m_vision->clear();
	m_vision->addItem(tr("Off"), QString());
	if (m) {
		for (const auto& p : m_ctx->scan.models)
			if (p.kind == PdModelKind::Projector && PdAppContext::projectorFits(*m, p))
				m_vision->addItem(QStringLiteral("%1  ·  %2").arg(p.displayName, bytes(double(p.sizeBytes))), p.id);
		for (const auto& t : m_ctx->scan.sidecars)
			if (PdAppContext::tableFits(*m, t))
				m_ple->addItem(QStringLiteral("%1  ·  %2").arg(t.displayName, bytes(double(t.sizeBytes))), t.id);
	}
	m_modelForm->setRowVisible(m_ple, m_ple->count() > 1);
	m_updating = was;
}

void PdLaunchPage::selectModel(const QString& id) {
	const PdLocalModel* m = m_ctx->model(id);
	if (!m)
		return;
	m_updating = true;
	m_model->setCurrentIndex(m_model->findData(id, Qt::UserRole, Qt::MatchFixedString));
	m_updating = false;
	fillCompanions(m);
	PdSettings::setLastModel(id);
	m_reasons.clear();
	if (PdSettings::hasLaunchConfig(id)) {
		PdLaunchConfig c = PdSettings::launchConfig(id);
		c.modelPath = m->id;
		loadConfig(c);
		(void)PdPlanner::recommend(*m, planningSnapshot(), c, &m_reasons, PdPlanner::profileFromString(c.profile));
	} else {
		applyRecommendation(PdProfile::Balanced);
	}
}

PdHardwareSnapshot PdLaunchPage::planningSnapshot() const {
	return m_ctx->planningSnapshot();
}

void PdLaunchPage::applyRecommendation(PdProfile profile) {
	const PdLocalModel* m = currentModel();
	if (!m)
		return;
	m_reasons.clear();
	PdLaunchConfig base = PdSettings::serverDefaults();
	base.webAccess = m_cfg.webAccess;
	base.gpus = m_cfg.gpus;
	base.reasoningEffort = m_cfg.modelPath == m->id ? m_cfg.reasoningEffort : QStringLiteral("default");
	PdLaunchConfig c = PdPlanner::recommend(*m, planningSnapshot(), base, &m_reasons, profile);
	m_provisional = !m_ctx->hw->snapshot().staticReady;
	if (c.alias.isEmpty())
		c.alias = PdAppContext::defaultAlias(*m);
	loadConfig(c);
}

void PdLaunchPage::updateContextRange() {
	const PdLocalModel* m = currentModel();
	const qint64 maxCtx = m && m->summary.ctxTrain > 0 ? m->summary.ctxTrain : 131072;
	const auto steps = contextSteps(maxCtx);
	m_ctxSlider->setProperty("steps", QVariant::fromValue(steps));
	m_ctxSlider->setRange(0, int(steps.size()) - 1);
	m_ctxSpin->setMaximum(int(std::min<qint64>(maxCtx, 1048576) / 1024));
}

void PdLaunchPage::rebuildGpuChoices() {
	const auto& gpus = m_ctx->hw->snapshot().gpus;
	qDeleteAll(m_gpuChecks);
	m_gpuChecks.clear();
	if (gpus.size() > 1) {
		PdLaunchConfig chosen;
		chosen.gpus = m_cfg.gpus.isEmpty() ? m_loadedGpus : m_cfg.gpus;
		const QList<int> use = chosen.gpuList();
		for (const auto& g : gpus) {
			auto* cb = new QCheckBox(tr("%1 · %2").arg(PdHardware::shortGpuName(g.name), bytes(double(g.vramTotal))));
			cb->setProperty("gpu", g.index);
			cb->setChecked(use.isEmpty() || use.contains(g.index));
			connect(cb, &QCheckBox::toggled, this, [this, cb](bool on) {
				if (m_updating)
					return;
				if (!on && std::none_of(m_gpuChecks.cbegin(), m_gpuChecks.cend(),
										[](const QCheckBox* c) { return c->isChecked(); })) {
					cb->setChecked(true); // at least one
					return;
				}
				m_tsplit->clear(); // the old split was for other GPUs
				onChanged();
			});
			m_gpuRowLayout->insertWidget(m_gpuRowLayout->count(), cb);
			m_gpuChecks << cb;
		}
	}
	m_placeForm->setRowVisible(m_gpuRow, gpus.size() > 1);
	onChanged();
}

void PdLaunchPage::loadConfig(const PdLaunchConfig& c) {
	m_updating = true;
	updateContextRange();
	m_ple->setCurrentIndex(std::max(0, m_ple->findData(c.pleFiles.value(0), Qt::UserRole, Qt::MatchFixedString)));
	// a projector chosen by hand from outside the model folders stays; one Paddock knows not to fit is dropped
	if (!c.mmprojPath.isEmpty() && m_vision->findData(c.mmprojPath, Qt::UserRole, Qt::MatchFixedString) < 0 &&
		!m_ctx->model(c.mmprojPath) && QFileInfo::exists(c.mmprojPath))
		m_vision->addItem(QFileInfo(c.mmprojPath).fileName(), c.mmprojPath);
	m_vision->setCurrentIndex(
		std::max(0, m_vision->findData(c.mmprojPath, Qt::UserRole, Qt::MatchFixedString)));
	m_visionHd->setChecked(c.visionHighDetail);
	updateVisionHd();
	m_lookupCpu->setChecked(c.lookupOnCpu);
	m_alias->setText(c.alias);
	m_ctxSpin->setValue(std::max(1, (c.ctx + 512) / 1024));
	m_cacheK->setCurrentText(c.cacheK);
	m_cacheV->setCurrentText(c.cacheV);
	m_parallel->setValue(c.parallel);
	m_fa->setCurrentText(c.flashAttn);
	m_batch->setValue(c.batch);
	m_ubatch->setValue(c.ubatch);
	m_autoFit->setChecked(c.autoFit);
	m_manualFit->setChecked(!c.autoFit);
	m_fitt->setValue(c.fitTargetMiB);
	m_ngl->setValue(c.ngl);
	m_ncmoe->setValue(c.nCpuMoe);
	m_moeCache->setValue(c.moeCacheMiB);
	m_profile = c.profile;
	for (auto* b : m_profileButtons)
		b->setChecked(b->property("profile").toString() == (c.profile.isEmpty() ? QStringLiteral("balanced") : c.profile));
	m_tsplit->setText(c.tensorSplit);
	m_loadedGpus = c.gpus;
	{
		const QList<int> use = c.gpuList();
		for (auto* cb : m_gpuChecks)
			cb->setChecked(use.isEmpty() || use.contains(cb->property("gpu").toInt()));
	}
	m_threads->setValue(c.threads);
	m_threadsBatch->setValue(c.threadsBatch);
	m_repack->setChecked(c.repack);
	m_cram->setCurrentIndex(std::max(0, m_cram->findData(c.cacheRamMiB)));
	m_loadMode->setCurrentText(c.loadMode);
	m_jinja->setChecked(c.jinja);
	m_webAccess->setChecked(c.webAccess);
	{
		// only the levels this model's chat template accepts: another one makes every request fail
		const PdLocalModel* m = currentModel();
		QStringList levels = m && !m->summary.reasoningEfforts.isEmpty()
								 ? m->summary.reasoningEfforts
								 : QStringList{"minimal", "low", "medium", "high", "xhigh", "max"};
		static const QStringList order = {"off", "minimal", "low", "medium", "high", "xhigh", "max"};
		std::sort(levels.begin(), levels.end(),
				  [](const QString& a, const QString& b) { return order.indexOf(a) < order.indexOf(b); });
		levels.prepend(QStringLiteral("default"));
		QStringList now;
		for (int i = 0; i < m_reasoning->count(); ++i)
			now << m_reasoning->itemText(i);
		if (now != levels) {
			const QSignalBlocker block(m_reasoning);
			m_reasoning->clear();
			m_reasoning->addItems(levels);
		}
		QString want = c.reasoningEffort;
		if (!levels.contains(want))
			want = PdGateway::mapEffort(want, levels.mid(1));
		m_reasoning->setCurrentText(want.isEmpty() ? QStringLiteral("default") : want);
	}
	m_reasoningPreserve->setChecked(c.reasoningPreserve);
	m_setSampling->setChecked(c.setSampling);
	m_temp->setValue(c.temp);
	m_topP->setValue(c.topP);
	m_topK->setValue(c.topK);
	m_minP->setValue(c.minP);
	m_specType->setCurrentText(c.specType);
	m_specNMax->setValue(c.specNMax);
	m_draftModel->setText(QDir::toNativeSeparators(c.draftModel));
	m_host->setCurrentText(c.host);
	m_port->setValue(c.port);
	m_apiKey->setText(c.apiKey);
	m_extra->setText(c.extraArgs);
	m_updating = false;
	onChanged();
}

PdLaunchConfig PdLaunchPage::readConfig() const {
	PdLaunchConfig c;
	c.modelPath = m_model->currentData().toString();
	const QString ple = m_ple->currentData().toString();
	if (!ple.isEmpty())
		c.pleFiles = {ple};
	c.mmprojPath = m_vision->currentData().toString();
	c.visionHighDetail = visionHdAvailable() && m_visionHd->isChecked();
	c.lookupOnCpu = m_lookupCpu->isChecked();
	c.alias = m_alias->text().trimmed();
	c.ctx = m_ctxSpin->value() * 1024;
	c.cacheK = m_cacheK->currentText();
	c.cacheV = m_cacheV->currentText();
	c.parallel = m_parallel->value();
	c.flashAttn = m_fa->currentText();
	c.batch = m_batch->value();
	c.ubatch = m_ubatch->value();
	c.autoFit = m_autoFit->isChecked();
	c.fitTargetMiB = m_fitt->value();
	c.ngl = m_ngl->value();
	c.nCpuMoe = m_ncmoe->value();
	c.moeCacheMiB = m_moeCache->value();
	c.profile = m_profile;
	c.tensorSplit = m_tsplit->text().trimmed();
	c.gpus = m_loadedGpus;
	if (!m_gpuChecks.isEmpty()) {
		QStringList use;
		for (auto* cb : m_gpuChecks)
			if (cb->isChecked())
				use << cb->property("gpu").toString();
		c.gpus = use.size() == m_gpuChecks.size() ? QString() : use.join(',');
	}
	c.threads = m_threads->value();
	c.threadsBatch = m_threadsBatch->value();
	c.repack = m_repack->isChecked();
	c.cacheRamMiB = m_cram->currentData().toInt();
	c.loadMode = m_loadMode->currentText();
	c.jinja = m_jinja->isChecked();
	c.webAccess = m_webAccess->isChecked();
	c.reasoningEffort = m_reasoning->currentText();
	c.reasoningPreserve = m_reasoningPreserve->isChecked();
	c.setSampling = m_setSampling->isChecked();
	c.temp = m_temp->value();
	c.topP = m_topP->value();
	c.topK = m_topK->value();
	c.minP = m_minP->value();
	c.specType = m_specType->currentText();
	c.specNMax = m_specNMax->value();
	c.draftModel = QDir::fromNativeSeparators(m_draftModel->text().trimmed());
	c.host = m_host->currentText().trimmed();
	c.port = m_port->value();
	c.apiKey = m_apiKey->text().trimmed();
	c.extraArgs = m_extra->text();
	return c;
}

void PdLaunchPage::onChanged() {
	if (m_updating)
		return;
	m_cfg = readConfig();
	// sync slider with spin box
	m_updating = true;
	const auto steps = m_ctxSlider->property("steps").value<QList<int>>();
	int best = 0;
	for (int i = 0; i < steps.size(); ++i)
		if (steps[i] <= m_cfg.ctx)
			best = i;
	m_ctxSlider->setValue(best);
	m_updating = false;

	const bool manual = !m_cfg.autoFit;
	m_fitt->setEnabled(!manual);
	m_ngl->setEnabled(manual);
	m_ncmoe->setEnabled(manual);
	m_moeCache->setEnabled(manual);
	m_tsplit->setEnabled(manual);
	{
		int used = 0;
		for (auto* cb : m_gpuChecks)
			used += cb->isChecked() ? 1 : 0;
		m_placeForm->setRowVisible(m_tsplit, used > 1);
	}
	for (QWidget* w : std::initializer_list<QWidget*>{m_temp, m_topP, m_topK, m_minP})
		w->setEnabled(m_cfg.setSampling);
	m_specNMax->setEnabled(m_cfg.specType != "none");
	m_draftModel->setEnabled(m_cfg.specType != "none");

	m_ctx->activeConfig = m_cfg;
	if (const auto* m = currentModel())
		m_ctx->activeModelName = m->summary.name.isEmpty() ? m->displayName : m->summary.name;
	emit m_ctx->activeConfigChanged();
	if (!m_provisional)
		m_saveTimer.start();
	m_recomputeTimer.start();
}

bool PdLaunchPage::portBusy(const PdLaunchConfig& c) const {
	if (m_ctx->server->isActive())
		return false;
	if (m_ctx->gateway->isListening() && m_ctx->gateway->port() == c.port)
		return false; // Paddock's own listener: llama-server runs behind it
	QTcpServer probe;
	const QHostAddress addr(c.host == "0.0.0.0" || c.host.isEmpty() ? QStringLiteral("127.0.0.1") : c.host);
	if (!probe.listen(addr, quint16(c.port)))
		return probe.serverError() == QAbstractSocket::AddressInUseError;
	probe.close();
	return false;
}

void PdLaunchPage::recompute() {
	const PdLocalModel* m = currentModel();
	const QString exe = PdSettings::llamaServerExe();
	m_command->setPlainText(m ? PdCommandLine::powershell(exe, m_cfg.buildArgs(), true) : QString());
	if (!m) {
		m_checks->setText(tr("No model selected. Add a model folder on the Models page or download one."));
		m_start->setEnabled(m_ctx->server->isActive());
		return;
	}
	PdPlannerInput in;
	in.model = m;
	in.cfg = m_cfg;
	in.hw = &m_ctx->hw->snapshot();
	in.llamaExe = exe;
	in.serverRunning = m_ctx->server->isActive();
	in.baselineGpuUsed = m_ctx->baselineGpuUsed;
	in.baselineRamAvail = m_ctx->baselineRamAvail;
	in.baselineCommitAvail = m_ctx->baselineCommitAvail;
	in.portBusy = portBusy(m_cfg);
	m_plan = PdPlanner::plan(in);
	// settings made by hand, or saved before Paddock knew the expert cache, may miss its speed
	if (m->summary.isMoe() && m_cfg.moeCacheMiB == 0 && m_plan.tokPerSec > 0 && !m_plan.hasErrors() &&
		in.hw->staticReady) {
		const PdProfile profile = PdPlanner::profileFromString(m_cfg.profile);
		PdPlannerInput better = in;
		better.cfg = PdPlanner::recommend(*m, planningSnapshot(), m_cfg, nullptr, profile);
		if (better.cfg.moeCacheMiB > 0) {
			const double tps = PdPlanner::plan(better).tokPerSec;
			if (tps > m_plan.tokPerSec * 1.05) {
				PdCheck c;
				c.level = PdCheck::Level::Info;
				c.title = tr("Expert cache is off");
				c.detail = tr("The %1 preset keeps the most used experts in a %2 expert cache on the GPU, with a %3 "
							  "context: an estimated %4 tok/s instead of %5.")
							   .arg(profile == PdProfile::Fast			? tr("Fast")
									: profile == PdProfile::LongContext ? tr("Long context")
																		: tr("Balanced"),
									bytes(double(better.cfg.moeCacheMiB) * 1024 * 1024),
									PdFormat::contextTokens(better.cfg.ctx), QString::number(tps, 'f', 0),
									QString::number(m_plan.tokPerSec, 'f', 0));
				m_plan.checks.prepend(c);
			}
		}
	}
	const PdPlan& p = m_plan;
	const auto& hw = m_ctx->hw->snapshot();

	// speed
	m_speed->setText(p.tokPerSec > 0 ? tr("≈ %1 tok/s").arg(p.tokPerSec, 0, 'f', p.tokPerSec < 10 ? 1 : 0)
									 : QStringLiteral("–"));
	QString sd = tr("rough estimate · limited by %1").arg(p.bottleneck);
	if (p.tokPerSecSpec > 0)
		sd += tr("<br>≈ %1 tok/s with MTP speculation (depends on acceptance)").arg(p.tokPerSecSpec, 0, 'f', 0);
	QDateTime measuredAt;
	if (const double real = PdSettings::measuredTps(m_cfg.modelPath, &measuredAt); real > 0)
		sd += tr("<br><span style='color:%1'>measured %2 tok/s</span> on %3 (a real reply; settings may have differed)")
				  .arg(PdTheme::colorHex(PdTheme::kOk))
				  .arg(real, 0, 'f', 0)
				  .arg(measuredAt.toString("yyyy-MM-dd HH:mm"));
	m_speedDetail->setTextFormat(Qt::RichText);
	m_speedDetail->setText(sd);

	QString place;
	if (p.vramTotal <= 0)
		place = tr("No GPU: everything runs on the CPU.");
	else if (m->summary.isMoe() && p.gpuMoeCache > 0)
		place = tr("<b>%1/%2</b> layers on GPU · experts of <b>%3/%4</b> layers on GPU · <b>%5</b> expert cache "
				   "(serves ≈ %6% of the other experts' reads)")
					.arg(p.ngl)
					.arg(m->summary.layerBytes.size())
					.arg(p.expertLayersOnGpu)
					.arg(p.expertLayers)
					.arg(bytes(double(p.gpuMoeCache)))
					.arg(qRound(p.moeCacheHit * 100));
	else if (m->summary.isMoe())
		place = tr("<b>%1/%2</b> layers on GPU · experts of <b>%3/%4</b> layers on GPU (≈ --n-cpu-moe %5)")
					.arg(p.ngl)
					.arg(m->summary.layerBytes.size())
					.arg(p.expertLayersOnGpu)
					.arg(p.expertLayers)
					.arg(p.nCpuMoe);
	else
		place = tr("<b>%1/%2</b> layers on GPU").arg(p.ngl).arg(m->summary.layerBytes.size());
	if (p.weightOverflow > 0)
		place += tr("<br><span style='color:%1'>%2 of weights re-read from %3 for every token</span>")
					 .arg(PdTheme::colorHex(PdTheme::kWarn), bytes(double(p.weightOverflow)),
						  p.diskName.isEmpty() ? tr("disk") : p.diskName.toHtmlEscaped());
	else if (p.tableOverflow > 0)
		place += tr("<br><span style='color:%1'>lookup table partly read from disk (a few rows per token)</span>")
					 .arg(PdTheme::colorHex(PdTheme::kDim));
	m_placement->setText(place);

	// VRAM: one bar per GPU
	while (m_moreVramBars.size() < p.gpus.size() - 1) {
		auto* bar = new PdMemoryBar;
		m_expectLayout->insertWidget(m_expectLayout->indexOf(m_vramBar) + 1 + int(m_moreVramBars.size()), bar);
		m_moreVramBars << bar;
	}
	for (int i = 0; i < m_moreVramBars.size(); ++i)
		m_moreVramBars[i]->setVisible(i < p.gpus.size() - 1);
	if (p.gpus.size() <= 1) {
		m_vramBar->setTitle(tr("VRAM"));
		m_vramBar->setShowLegend(true);
		m_vramBar->setCapacity(double(p.vramTotal));
		m_vramBar->setSegments({{tr("other programs"), double(p.vramOther), PdTheme::kOther},
								{tr("weights"), double(p.gpuWeights), PdTheme::kGpu},
								{tr("expert cache"), double(p.gpuMoeCache), PdTheme::kRam},
								{tr("KV cache"), double(p.gpuKv), PdTheme::kKv},
								{tr("compute"), double(p.gpuCompute), PdTheme::kCompute}});
		m_vramBar->setMarker(double(p.vramTotal - p.vramMargin), tr("fit margin"));
		m_vramBar->setCaption(tr("%1 of %2").arg(bytes(double(p.vramOther + p.gpuTotal())), bytes(double(p.vramTotal))));
	} else {
		for (int d = 0; d < p.gpus.size(); ++d) {
			const PdGpuShare& sh = p.gpus[d];
			PdMemoryBar* bar = d == 0 ? m_vramBar : m_moreVramBars[d - 1];
			bar->setTitle(tr("VRAM · GPU %1 %2").arg(sh.index).arg(PdHardware::shortGpuName(sh.name)));
			bar->setShowLegend(d == p.gpus.size() - 1); // same colours on every bar
			bar->setCapacity(double(sh.total));
			bar->setSegments({{tr("other programs"), double(sh.other), PdTheme::kOther},
							  {tr("weights"), double(sh.weights), PdTheme::kGpu},
							  {tr("expert cache"), double(sh.moeCache), PdTheme::kRam},
							  {tr("KV cache"), double(sh.kv), PdTheme::kKv},
							  {tr("compute"), double(sh.compute), PdTheme::kCompute}});
			bar->setMarker(double(sh.total - sh.margin), tr("fit margin"));
			const QString layers = sh.layers == 0 ? (sh.output ? tr("output layer") : tr("no layers"))
								   : tr("layers %1–%2%3")
										 .arg(sh.firstLayer)
										 .arg(sh.firstLayer + sh.layers - 1)
										 .arg(sh.output ? tr(" + output") : QString());
			bar->setCaption(tr("%1 · %2 of %3").arg(layers, bytes(double(sh.other + sh.used())), bytes(double(sh.total))));
		}
	}

	// RAM
	const qint64 ramTotal = hw.mem.totalPhys;
	const qint64 othersRam = std::max<qint64>(0, ramTotal - p.ramAvail);
	m_ramBar->setCapacity(double(ramTotal));
	m_ramBar->setSegments({{tr("other programs"), double(othersRam), PdTheme::kOther},
						   {tr("CPU weights (mapped)"), double(p.cpuWeights - p.repackCommit), PdTheme::kRam},
						   {tr("repacked"), double(p.repackCommit), PdTheme::kKv},
						   {tr("lookup tables"), double(p.lookupBytes), PdTheme::kDisk},
						   {tr("prompt cache"), double(p.cacheRam), PdTheme::kCompute}});
	m_ramBar->setCaption(p.weightOverflow > 0  ? tr("over by %1 → weights stream from disk")
																 .arg(bytes(double(p.diskOverflow)))
						 : p.tableOverflow > 0 ? tr("table partly cached (%1 on disk)").arg(bytes(double(p.tableOverflow)))
											   : tr("fits"));

	// commit
	const qint64 limit = hw.mem.commitLimit;
	m_commitBar->setCapacity(double(limit));
	m_commitBar->setSegments({{tr("in use now"), double(std::max<qint64>(0, limit - p.commitAvail)), PdTheme::kOther},
							  {tr("llama-server"), double(p.commitNeed), PdTheme::kKv}});
	m_commitBar->setCaption(tr("headroom after start: %1").arg(bytes(double(p.commitAvail - p.commitNeed))));

	// checks
	QStringList rows;
	for (const auto& c : p.checks) {
		rows << QStringLiteral("<p style='margin:0 0 8px 0'><span style='color:%1; font-weight:600'>%2 %3</span>"
							   "<br><span style='color:%4'>%5</span></p>")
					.arg(PdTheme::colorHex(PdTheme::levelColor(c.level)), PdTheme::levelGlyph(c.level),
						 c.title.toHtmlEscaped(), PdTheme::colorHex(PdTheme::kDim), c.detail.toHtmlEscaped());
	}
	m_checks->setText(rows.join(QString()));

	QStringList why;
	for (const auto& r : m_reasons)
		why << "• " + r.toHtmlEscaped();
	m_why->setText(why.isEmpty() ? tr("Press “Recommended settings” to see the reasoning.") : why.join("<br>"));

	// context info
	m_ctxInfo->setText(tr("KV cache %1 (%2 per 1k tokens)%3")
						   .arg(bytes(double(p.kvTotal)), bytes(p.kvBytesPerToken * 1024))
						   .arg(m->summary.ctxTrain > 0
									? tr(" · model supports up to %1").arg(PdFormat::contextTokens(int(m->summary.ctxTrain)))
									: QString()));
	updateServerButtons();
}

void PdLaunchPage::updateServerButtons() {
	// about the model shown here: another one may be running
	const PdLocalModel* m = currentModel();
	const bool active = m && !m_ctx->loadState(m->id).isEmpty();
	m_start->setText(active ? tr("Stop model") : PdAppContext::startText());
	m_start->setToolTip(active ? (m_ctx->loadsOnDemand() ? tr("Frees VRAM and RAM. The next request starts the model again "
															  "with these settings.")
														 : tr("Frees VRAM and RAM."))
						: m_ctx->server->isActive()
							? tr("Starts this model with these settings. The running one makes way when both don't fit.")
						: m_ctx->loadsOnDemand() ? tr("Starts the model with these settings now. Without this, the first "
													  "request from a tool starts it.")
												 : QString());
	m_start->setIcon(QIcon(active ? QStringLiteral(":/icons/stop.svg") : QStringLiteral(":/icons/play.svg")));
	m_start->setObjectName(active ? "danger" : "primary");
	m_start->style()->unpolish(m_start);
	m_start->style()->polish(m_start);
	m_start->setEnabled(m != nullptr);
}

void PdLaunchPage::startOrStop() {
	const PdLocalModel* m = currentModel();
	if (m && !m_ctx->loadState(m->id).isEmpty()) {
		m_ctx->stopModel(m->id);
		return;
	}
	if (m && m_ctx->server->isActive()) { // another model runs: next to it, or in its place
		PdSettings::setLaunchConfig(m_cfg.modelPath, m_cfg);
		QString err;
		if (!m_ctx->loadModel(m->id, &err))
			QMessageBox::warning(this, PdAppContext::startText(), err);
		else
			emit m_ctx->showPage("server");
		return;
	}
	startServer(true);
}

void PdLaunchPage::startServer(bool switchPage) {
	if (m_ctx->server->isActive())
		return;
	if (m_ctx->benchmarking) {
		QMessageBox::information(this, PdAppContext::startText(), tr("A benchmark is running. Cancel it on the Benchmark page first."));
		return;
	}
	recompute();
	if (m_plan.hasErrors()) {
		QStringList errs;
		for (const auto& c : m_plan.checks)
			if (c.level == PdCheck::Level::Error)
				errs << "• " + c.title;
		const auto r = QMessageBox::warning(this, tr("Pre-flight check failed"),
											tr("These problems were found:\n\n%1\n\nStart anyway?").arg(errs.join('\n')),
											QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
		if (r != QMessageBox::Yes)
			return;
	}
	PdSettings::setLaunchConfig(m_cfg.modelPath, m_cfg);
	QString err;
	if (!m_ctx->startServer(m_cfg, &err)) {
		QMessageBox::warning(this, PdAppContext::startText(), err);
		return;
	}
	if (switchPage)
		emit m_ctx->showPage("server");
}

QString PdLaunchPage::batPath() const {
	const PdLocalModel* m = currentModel();
	QString name = m ? m->displayName : QStringLiteral("model");
	name.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
	return QDir(PdSettings::llamaDir()).filePath(QStringLiteral("start-%1.bat").arg(name));
}

void PdLaunchPage::saveBat() {
	const QString path = QFileDialog::getSaveFileName(this, tr("Save start script"), batPath(), tr("Batch file (*.bat)"));
	if (path.isEmpty())
		return;
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		QMessageBox::warning(this, tr("Save failed"), f.errorString());
		return;
	}
	const PdLocalModel* m = currentModel();
	f.write(PdCommandLine::batchFile(PdSettings::llamaServerExe(), m_cfg.buildArgs(),
									 QStringLiteral("llama-server - %1").arg(m ? m->displayName : QString()))
				.toLocal8Bit());
	f.close();
	QMessageBox::information(this, tr("Saved"), tr("Saved %1").arg(QDir::toNativeSeparators(path)));
}

void PdLaunchPage::makeShortcut() {
	const QString path = batPath();
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		QMessageBox::warning(this, tr("Save failed"), f.errorString());
		return;
	}
	const PdLocalModel* m = currentModel();
	const QString title = QStringLiteral("llama-server - %1").arg(m ? m->displayName : QString());
	f.write(PdCommandLine::batchFile(PdSettings::llamaServerExe(), m_cfg.buildArgs(), title).toLocal8Bit());
	f.close();
	QString err;
	if (!PdShortcut::createDesktopShortcut(path, title, tr("Start llama-server with Paddock's settings"),
										   PdSettings::llamaServerExe(), &err)) {
		QMessageBox::warning(this, tr("Shortcut failed"), err);
		return;
	}
	QMessageBox::information(this, tr("Shortcut created"),
							 tr("Created \"%1\" on the desktop.\nIt runs %2").arg(title, QDir::toNativeSeparators(path)));
}
