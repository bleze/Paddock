#include "ui/PdSystemPage.h"

#include "core/PdFormat.h"
#include "core/PdSettings.h"
#include "ui/PdAppContext.h"
#include "ui/PdMemoryBar.h"
#include "ui/PdMakerIcons.h"
#include "ui/PdTheme.h"

#include <QDir>
#include <QFrame>
#include <QGridLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
// the colour the Server page graphs use for this resource, darker: memory other programs use
QColor dimmed(const QColor& c) {
	const QColor& b = PdTheme::kCard;
	auto mix = [](int x, int y) { return (x * 45 + y * 55) / 100; };
	return QColor(mix(c.red(), b.red()), mix(c.green(), b.green()), mix(c.blue(), b.blue()));
}
} // namespace

using PdFormat::bytes;

PdSystemPage::PdSystemPage(PdAppContext* ctx, QWidget* parent) : QWidget(parent), m_ctx(ctx) {
	auto* outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	auto* scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scroll->setFrameShape(QFrame::NoFrame);
	outer->addWidget(scroll);
	auto* content = new QWidget;
	scroll->setWidget(content);
	auto* page = new QVBoxLayout(content);
	page->setContentsMargins(24, 20, 30, 24);
	page->setSpacing(14);
	page->addWidget(PdTheme::heading(tr("This PC")));
	page->addWidget(PdTheme::dim(tr("What llama.cpp has to work with. Live values refresh every second.")));

	auto* grid = new QGridLayout;
	grid->setSpacing(14);
	page->addLayout(grid);

	// GPU
	QVBoxLayout* b = nullptr;
	m_gpuCard = PdTheme::card(tr("Graphics card"), content, &b);
	grid->addWidget(m_gpuCard, 0, 0);
	m_gpuName = new QLabel(tr("Detecting…"));
	m_gpuName->setObjectName("bigNumber");
	m_gpuName->setWordWrap(true);
	b->addWidget(m_gpuName);
	m_vramBar = new PdMemoryBar;
	m_vramBar->setTitle(tr("VRAM"));
	b->addWidget(m_vramBar);
	m_gpuDetail = PdTheme::dim({});
	b->addWidget(m_gpuDetail);
	m_gpuDevices = PdTheme::dim({});
	b->addWidget(m_gpuDevices);
	b->addStretch();

	// CPU
	m_cpuCard = PdTheme::card(tr("Processor"), content, &b);
	grid->addWidget(m_cpuCard, 0, 1);
	m_cpuName = new QLabel;
	m_cpuName->setObjectName("bigNumber");
	m_cpuName->setWordWrap(true);
	b->addWidget(m_cpuName);
	m_cpuDetail = PdTheme::dim({});
	m_cpuDetail->setTextFormat(Qt::RichText);
	b->addWidget(m_cpuDetail);
	b->addStretch();

	// Memory
	QFrame* memCard = PdTheme::card(tr("Memory"), content, &b);
	PdTheme::setCardIcon(memCard, QIcon(QStringLiteral(":/icons/memory.svg")).pixmap(22, 22));
	grid->addWidget(memCard, 1, 0);
	m_ramBar = new PdMemoryBar;
	m_ramBar->setTitle(tr("RAM"));
	b->addWidget(m_ramBar);
	m_commitBar = new PdMemoryBar;
	m_commitBar->setTitle(tr("Commit (RAM + page file)"));
	b->addWidget(m_commitBar);
	m_ramDetail = PdTheme::dim({});
	b->addWidget(m_ramDetail);
	m_pageFile = new QLabel;
	m_pageFile->setWordWrap(true);
	m_pageFile->setTextFormat(Qt::RichText);
	b->addWidget(m_pageFile);
	m_pageFileBtn = new QPushButton(tr("Open virtual memory settings…"));
	connect(m_pageFileBtn, &QPushButton::clicked, this,
			[] { QProcess::startDetached(QStringLiteral("SystemPropertiesPerformance.exe"), {}); });
	b->addWidget(m_pageFileBtn, 0, Qt::AlignLeft);
	b->addStretch();

	// llama.cpp
	QFrame* llamaCard = PdTheme::card(tr("llama.cpp & CUDA"), content, &b);
	PdTheme::setCardIcon(llamaCard, m_ctx->icons->pixmap({QStringLiteral("ggml-org"), QStringLiteral("ggml")}, 22));
	grid->addWidget(llamaCard, 1, 1);
	m_llama = new QLabel;
	m_llama->setTextFormat(Qt::RichText);
	m_llama->setWordWrap(true);
	b->addWidget(m_llama);
	m_cuda = new QLabel;
	m_cuda->setTextFormat(Qt::RichText);
	m_cuda->setWordWrap(true);
	b->addWidget(m_cuda);
	m_updatesBtn = new QPushButton(tr("Updates && settings…"));
	connect(m_updatesBtn, &QPushButton::clicked, this, [this] { emit m_ctx->showPage("settings"); });
	b->addWidget(m_updatesBtn, 0, Qt::AlignLeft);
	b->addStretch();

	// Storage
	QFrame* diskCard = PdTheme::card(tr("Storage"), content, &b, tr("Model files stream from here when RAM runs short"));
	PdTheme::setCardIcon(diskCard, QIcon(QStringLiteral(":/icons/storage.svg")).pixmap(22, 22));
	grid->addWidget(diskCard, 2, 0, 1, 2);
	m_disks = new QTableWidget(0, 4);
	m_disks->setHorizontalHeaderLabels({tr("Disk"), tr("Type"), tr("Read speed (est.)"), tr("Partitions")});
	// columns fit their content; Partitions takes the rest
	m_disks->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
	m_disks->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
	m_disks->setWordWrap(false);
	m_disks->verticalHeader()->hide();
	m_disks->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_disks->setSelectionMode(QAbstractItemView::NoSelection);
	m_disks->setMinimumHeight(150);
	b->addWidget(m_disks);

	// tip
	QFrame* tipsCard = PdTheme::card(tr("Stability tips"), content, &b);
	PdTheme::setCardIcon(tipsCard, QIcon(QStringLiteral(":/icons/tips.svg")).pixmap(22, 22));
	grid->addWidget(tipsCard, 3, 0, 1, 2);
	auto* tips = new QLabel(
		tr("<ul style='margin-left:-20px'>"
		   "<li><b>NVIDIA Control Panel → Manage 3D settings → CUDA - Sysmem Fallback Policy → Prefer No Sysmem "
		   "Fallback.</b> When VRAM runs out, llama.cpp then fails cleanly instead of the driver silently moving "
		   "memory into system RAM.</li>"
		   "<li>Keep a page file on an SSD (system managed is fine). Without one, the commit limit equals your RAM "
		   "and an overshoot crashes programs or freezes Windows.</li>"
		   "<li>Leave 1.5–2 GB of VRAM for the desktop and browser (the <i>fit margin</i> on the Configure page).</li>"
		   "</ul>"));
	tips->setWordWrap(true);
	tips->setTextFormat(Qt::RichText);
	b->addWidget(tips);
	page->addStretch();

	connect(ctx->hw, &PdHardwareMonitor::sampled, this, &PdSystemPage::refreshLive);
	connect(ctx->hw, &PdHardwareMonitor::staticInfoReady, this, &PdSystemPage::refreshStatic);
	connect(ctx->hw, &PdHardwareMonitor::staticInfoReady, this, &PdSystemPage::refreshLlama);
	connect(ctx, &PdAppContext::llamaChanged, this, &PdSystemPage::refreshLlama);
	refreshStatic();
	refreshLive();
	refreshLlama();
}

void PdSystemPage::refreshStatic() {
	const auto& s = m_ctx->hw->snapshot();
	m_cpuName->setText(s.cpu.name.isEmpty() ? tr("Unknown CPU") : s.cpu.name);
	// the makers' logos in the card titles
	const auto vendor = [](const QString& name) -> PdMaker {
		const QString n = name.toLower();
		if (n.contains(QLatin1String("nvidia")) || n.contains(QLatin1String("geforce")) ||
			n.contains(QLatin1String("quadro")) || n.contains(QLatin1String("rtx")))
			return {QStringLiteral("nvidia"), QStringLiteral("NVIDIA")};
		if (n.contains(QLatin1String("amd")) || n.contains(QLatin1String("radeon")) || n.contains(QLatin1String("ryzen")) ||
			n.contains(QLatin1String("epyc")) || n.contains(QLatin1String("threadripper")))
			return {QStringLiteral("amd"), QStringLiteral("AMD")};
		if (n.contains(QLatin1String("intel")) || n.contains(QLatin1String("core(tm)")) || n.contains(QLatin1String("xeon")))
			return {QStringLiteral("intel"), QStringLiteral("Intel")};
		if (n.contains(QLatin1String("snapdragon")) || n.contains(QLatin1String("qualcomm")))
			return {QStringLiteral("qualcomm"), QStringLiteral("Qualcomm")};
		return {};
	};
	if (const PdMaker cpu = vendor(s.cpu.name); cpu.known())
		PdTheme::setCardIcon(m_cpuCard, m_ctx->icons->pixmap(cpu, 22));
	if (!s.gpus.isEmpty())
		if (const PdMaker gpu = vendor(s.gpus.first().name); gpu.known())
			PdTheme::setCardIcon(m_gpuCard, m_ctx->icons->pixmap(gpu, 22));
	const int phys = s.cpu.physicalCores;
	const int rec = phys >= 6 ? phys - 1 : phys;
	QStringList ext;
	if (s.cpu.avx2)
		ext << "AVX2";
	if (s.cpu.avx512)
		ext << "AVX-512";
	m_cpuDetail->setText(
		tr("<b>%1</b> physical cores, <b>%2</b> threads · L3 cache %3%4<br><br>"
		   "Recommended: <b>-t %5 -tb %6</b>. Generating tokens is limited by memory bandwidth, so SMT threads "
		   "don't help and one core is left for Windows and the thread that feeds the GPU.")
			.arg(phys)
			.arg(s.cpu.logicalCores)
			.arg(bytes(double(s.cpu.l3Bytes), 0))
			.arg(ext.isEmpty() ? QString() : " · " + ext.join(", "))
			.arg(rec)
			.arg(phys));

	if (!s.gpus.isEmpty()) {
		QStringList names, details;
		for (const auto& g : s.gpus) {
			// the vendor once, at the start, so it fits one line: "NVIDIA RTX 4080 SUPER + RTX 3080"
			names << (s.gpus.size() == 1	? g.name
					  : names.isEmpty() ? QString(g.name).remove(QStringLiteral("GeForce ")).trimmed()
										: PdHardware::shortGpuName(g.name));
			const QString d = !g.luid.isEmpty() || g.pcieGen == 0
								  ? tr("%1 VRAM at %2")
										.arg(bytes(double(g.vramTotal)),
											 g.bandwidthGBs > 0 ? QStringLiteral("%1&nbsp;GB/s").arg(g.bandwidthGBs)
																: tr("unknown speed"))
								  : tr("%1 VRAM at %2 · PCIe %3.0 x%4 · compute %5")
								  .arg(bytes(double(g.vramTotal)),
									   g.bandwidthGBs > 0 ? QStringLiteral("%1&nbsp;GB/s").arg(g.bandwidthGBs)
														  : tr("unknown speed"))
								  .arg(g.pcieGen)
								  .arg(g.pcieWidth)
								  .arg(g.computeCap);
			const QString sim = g.simulated ? tr(" (simulated)") : QString();
			details << (s.gpus.size() > 1 ? QStringLiteral("<b>GPU %1</b>%2 · %3").arg(g.index).arg(sim, d) : d + sim);
		}
		m_gpuName->setText(names.join(QStringLiteral(" + ")));
		m_gpuDetail->setTextFormat(Qt::RichText);
		m_gpuDetail->setText(tr("Driver %1").arg(s.gpus.first().driver) +
							 (s.gpus.size() > 1 ? QStringLiteral("<br>") : QStringLiteral(" · ")) +
							 details.join(QStringLiteral("<br>")) +
							 (s.gpus.size() > 1 ? tr("<br>llama.cpp splits a model's layers across them; choose "
													 "which to use under GPU placement on the Configure page.")
												: QString()));
	} else if (s.staticReady) {
		m_gpuName->setText(tr("No graphics card with its own memory"));
	}
	m_gpuDevices->setText(s.llamaDevices.isEmpty()
							  ? (s.staticReady ? tr("llama-server reported no GPU devices.") : QString())
							  : tr("llama.cpp sees: ") + s.llamaDevices.join(" · "));

	const auto& st = s.storage;
	m_disks->setRowCount(0);
	// one row per physical disk; C: and D: on the same NVMe share its bandwidth
	for (const auto& d : st.disks) {
		QStringList parts;
		qint64 free = 0, total = 0;
		for (const auto& v : st.volumes) {
			if (v.diskNumber != d.number)
				continue;
			free += v.freeBytes;
			total += v.totalBytes;
			parts << tr("%1%2  %3 free of %4")
						 .arg(v.root.left(2), v.label.isEmpty() ? QString() : " " + v.label,
							  bytes(double(v.freeBytes), 0), bytes(double(v.totalBytes), 0));
		}
		const int row = m_disks->rowCount();
		m_disks->insertRow(row);
		auto set = [&](int col, const QString& t) { m_disks->setItem(row, col, new QTableWidgetItem(t)); };
		set(0, d.name);
		set(1, QStringLiteral("%1 %2").arg(d.bus, d.media));
		set(2, QStringLiteral("~%1 GB/s").arg(d.readGBs(), 0, 'f', 1));
		set(3, parts.isEmpty() ? tr("(no drive letters)") : parts.join(QStringLiteral("   ·   ")));
		m_disks->item(row, 3)->setToolTip(parts.join(QStringLiteral("<br>")));
	}
	refreshLive();
}

void PdSystemPage::refreshLive() {
	const auto& s = m_ctx->hw->snapshot();
	if (!s.gpus.isEmpty()) {
		qint64 total = 0, used = 0;
		int temp = 0, util = 0;
		for (const auto& g : s.gpus) {
			total += g.vramTotal;
			used += g.vramUsed;
			temp = std::max(temp, g.tempC);
			util = std::max(util, g.utilPct);
		}
		qint64 ours = 0;
		if (m_ctx->server->isActive() && !m_ctx->baselineGpuUsed.isEmpty()) {
			qint64 before = 0;
			for (qint64 b : m_ctx->baselineGpuUsed)
				before += b;
			ours = std::max<qint64>(0, used - before);
		}
		m_vramBar->setCapacity(double(total));
		m_vramBar->setSegments({{tr("llama-server"), double(ours), PdTheme::kKv},
								{tr("other programs"), double(used - ours), dimmed(PdTheme::kKv)},
								{tr("free"), double(total - used), PdTheme::kFree}});
		QString caption = tr("%1 of %2 · %3% busy").arg(bytes(double(used)), bytes(double(total))).arg(util);
		if (temp > 0)
			caption += tr(" · %1 °C").arg(temp);
		m_vramBar->setCaption(caption);
	}

	const auto& m = s.mem;
	const qint64 serverWs = m_ctx->server->workingSetBytes();
	const qint64 serverPriv = m_ctx->server->privateBytes();
	m_ramBar->setCapacity(double(m.totalPhys));
	m_ramBar->setSegments({{tr("llama-server"), double(serverWs), PdTheme::kRam},
						   {tr("other"), double(m.usedPhys() - serverWs), dimmed(PdTheme::kRam)},
						   {tr("available"), double(m.availPhys), PdTheme::kFree}});
	m_ramBar->setCaption(tr("%1 of %2 in use").arg(bytes(double(m.usedPhys())), bytes(double(m.totalPhys))));
	m_commitBar->setCapacity(double(m.commitLimit));
	m_commitBar->setSegments({{tr("llama-server"), double(serverPriv), PdTheme::kWarn},
							  {tr("other"), double(m.commitUsed() - serverPriv), dimmed(PdTheme::kWarn)},
							  {tr("headroom"), double(m.commitAvail), PdTheme::kFree}});
	m_commitBar->setCaption(tr("%1 of %2 limit").arg(bytes(double(m.commitUsed())), bytes(double(m.commitLimit))));
	if (s.storage.ram.count > 0)
		m_ramDetail->setText(tr("%1 × %2 at %3 MT/s → ~%4 GB/s bandwidth for CPU-side weights")
								 .arg(s.storage.ram.count)
								 .arg(bytes(double(s.storage.ram.perModuleBytes), 0))
								 .arg(s.storage.ram.mtps)
								 .arg(s.ramBandwidthGBs(), 0, 'f', 1));

	const auto& pf = s.pageFile;
	const auto advice = s.pageFileAdvice();
	if (advice.level == PdPageFileAdvice::Level::Suggest) {
		m_pageFile->setText(tr("%1 %2<br>%3")
								.arg(PdTheme::badge(tr("SUGGESTION"), PdTheme::kWarn), advice.headline.toHtmlEscaped(),
									 advice.steps.toHtmlEscaped()));
		m_pageFileBtn->show();
	} else if (pf.missing()) {
		m_pageFile->setText(
			tr("%1 <b>No page file is active.</b> The commit limit equals physical RAM, so when llama-server, "
			   "the browser and Windows together ask for more, allocations fail: programs crash or the PC "
			   "hangs.%2")
				.arg(PdTheme::badge(tr("RISK"), PdTheme::kError))
				.arg(pf.configured.isEmpty() ? QString()
											 : tr("<br>Configured: %1 (takes effect after a reboot).")
												   .arg(pf.configured.join(", ").toHtmlEscaped())) +
			"<br>" + advice.steps.toHtmlEscaped());
		m_pageFileBtn->show();
	} else {
		m_pageFile->setText(tr("%1 Page file active: %2 extra commit%3")
								.arg(PdTheme::badge(tr("OK"), PdTheme::kOk), bytes(double(pf.effectiveBytes)))
								.arg(pf.configured.isEmpty()
										 ? QString()
										 : " · " + pf.configured.join(", ").toHtmlEscaped()));
		m_pageFileBtn->hide();
	}
}

void PdSystemPage::refreshLlama() {
	const auto& l = m_ctx->llama;
	if (!l.exists) {
		m_llama->setText(tr("%1 llama-server.exe not found. Choose the llama.cpp folder in Settings.")
							 .arg(PdTheme::badge(tr("MISSING"), PdTheme::kError)));
		m_cuda->clear();
		return;
	}
	m_llama->setText(tr("<b>Build %1</b> · %2<br><span style='color:%3'>%4</span>")
						 .arg(l.build)
						 .arg(l.variant.isEmpty() ? tr("unknown variant") : l.variant)
						 .arg(PdTheme::colorHex(PdTheme::kDim))
						 .arg(QDir::toNativeSeparators(l.dir).toHtmlEscaped()));
	QStringList lines;
	if (l.hasGgmlCuda) {
		lines << (l.missingCudaDlls.isEmpty()
					  ? tr("%1 CUDA runtime: %2").arg(PdTheme::badge("OK", PdTheme::kOk), l.cudaDlls.join(", "))
					  : tr("%1 Missing CUDA DLLs: %2. Download the matching cudart zip from the llama.cpp release "
						   "(Settings → Updates does this).")
							.arg(PdTheme::badge(tr("MISSING"), PdTheme::kError), l.missingCudaDlls.join(", ")));
		if (!l.driverCuda.isEmpty())
			lines << (l.driverTooOld()
						  ? tr("%1 Driver supports CUDA %2 but this build needs %3. Update the NVIDIA driver or use "
							   "an older CUDA build.")
								.arg(PdTheme::badge(tr("DRIVER"), PdTheme::kError), l.driverCuda, l.buildCuda)
						  : tr("%1 Driver supports CUDA %2 (build uses %3)")
								.arg(PdTheme::badge("OK", PdTheme::kOk), l.driverCuda,
									 l.buildCuda.isEmpty() ? tr("?") : l.buildCuda));
	} else {
		const auto& hw = m_ctx->hw->snapshot();
		const bool nvidia = !l.driverCuda.isEmpty();
		if (l.variant == QLatin1String("cpu"))
			lines << tr("%1 This build runs models on the processor only. Settings → Updates or the setup can get one "
						"that uses the graphics card.")
						 .arg(PdTheme::badge(tr("CPU"), PdTheme::kWarn));
		else if (!hw.llamaDevices.isEmpty())
			lines << tr("%1 Models run on the graphics card%2.")
						 .arg(PdTheme::badge(tr("OK"), PdTheme::kOk),
							  l.variant == QLatin1String("vulkan") ? tr(" through Vulkan") : QString()) +
						 (nvidia ? tr(" The CUDA build is usually faster on an NVIDIA card.") : QString());
		else if (hw.staticReady)
			lines << tr("%1 llama.cpp found no graphics card it can use, so models run on the processor. Updating the "
						"graphics driver often helps.")
						 .arg(PdTheme::badge(tr("CPU"), PdTheme::kWarn));
	}
	const auto& newer = m_ctx->updater->newer();
	if (!newer.isEmpty())
		lines << tr("%1 %2 newer builds available (latest b%3)")
					 .arg(PdTheme::badge(tr("UPDATE"), PdTheme::kAccent))
					 .arg(newer.size())
					 .arg(newer.first().build);
	m_cuda->setText(lines.join("<br>"));
}
