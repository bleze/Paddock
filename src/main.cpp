#include "core/PdWebTools.h"
#include "ui/PdWebActivity.h"
#include "core/PdAppUpdater.h"
#include "core/PdCodingTools.h"
#include "core/PdDownloadManager.h"
#include "core/PdFormat.h"
#include "core/PdGateway.h"
#include "core/PdGguf.h"
#include "core/PdNetwork.h"
#include "core/PdPlanner.h"
#include "core/PdSettings.h"
#include "core/PdVersion.h"
#include "ui/PdAppContext.h"
#include "ui/PdHubPage.h"
#include "ui/PdLaunchPage.h"
#include "ui/PdMainWindow.h"
#include "ui/PdMosavoPage.h"
#include "ui/PdToolsPage.h"
#include "ui/PdSetupDialog.h"
#include "ui/PdAboutDialog.h"
#include "ui/PdDonateDialog.h"
#include "ui/PdTheme.h"

#include <QApplication>
#include <QCheckBox>
#include <QTextEdit>
#include <QListWidget>
#include <QTreeWidgetItemIterator>
#include <QSysInfo>
#include <QRegularExpression>
#include <QPlainTextEdit>
#include <QLineEdit>
#include <QLabel>
#include <QMessageBox>
#include <QComboBox>
#include <QAbstractButton>
#include <functional>
#include <QTreeWidget>
#include <QTabBar>
#include <QElapsedTimer>
#include <QImage>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSystemTrayIcon>
#include <QSvgRenderer>
#include <QDataStream>
#include <QBuffer>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextStream>
#include <QTimer>

namespace {

QImage renderIcon(int size) {
	QImage img(size, size, QImage::Format_ARGB32_Premultiplied);
	img.fill(Qt::transparent);
	// small sizes have a drawing of their own: a bigger head and one thick rail instead of two thin ones
	QSvgRenderer svg(size <= 36 ? QStringLiteral(":/icons/paddock-small.svg") : QStringLiteral(":/icons/paddock.svg"));
	QPainter p(&img);
	p.setRenderHint(QPainter::Antialiasing);
	svg.render(&p, QRectF(0, 0, size, size));
	return img;
}

QIcon appIcon() {
	QIcon icon;
	for (int size : {16, 20, 24, 32, 36, 40, 48, 64, 128, 256})
		icon.addPixmap(QPixmap::fromImage(renderIcon(size)));
	return icon;
}

// Multi-size .ico (PNG-compressed entries, Vista+) for the exe resource.
bool writeIco(const QString& path) {
	const QList<int> sizes = {16, 20, 24, 32, 40, 48, 64, 256};
	QList<QByteArray> pngs;
	for (int size : sizes) {
		QByteArray png;
		QBuffer buf(&png);
		buf.open(QIODevice::WriteOnly);
		renderIcon(size).save(&buf, "PNG");
		pngs << png;
	}
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly))
		return false;
	QDataStream out(&f);
	out.setByteOrder(QDataStream::LittleEndian);
	out << quint16(0) << quint16(1) << quint16(sizes.size());
	quint32 offset = 6 + 16 * quint32(sizes.size());
	for (int i = 0; i < sizes.size(); ++i) {
		const quint8 dim = sizes[i] >= 256 ? 0 : quint8(sizes[i]);
		out << dim << dim << quint8(0) << quint8(0) << quint16(1) << quint16(32) << quint32(pngs[i].size())
			<< offset;
		offset += quint32(pngs[i].size());
	}
	for (const auto& png : pngs)
		out.writeRawData(png.constData(), int(png.size()));
	return true;
}

// Text report of what the app sees and recommends (for support / verification).
void writeReport(PdAppContext& ctx, const QString& path) {
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
		return;
	QTextStream out(&f);
	const auto& s = ctx.hw->snapshot();
	using PdFormat::bytes;
	out << "Paddock " << PD_VERSION_STRING << " report\n\n";
	out << "CPU: " << s.cpu.name << " | " << s.cpu.physicalCores << " cores / " << s.cpu.logicalCores
		<< " threads | AVX2 " << s.cpu.avx2 << "\n";
	for (const auto& g : s.gpus)
		out << "GPU" << g.index << ": " << g.name << " | VRAM " << bytes(double(g.vramUsed)) << " / "
			<< bytes(double(g.vramTotal)) << " | " << g.bandwidthGBs << " GB/s | driver " << g.driver << "\n";
	out << "RAM: " << bytes(double(s.mem.availPhys)) << " free of " << bytes(double(s.mem.totalPhys))
		<< " | commit " << bytes(double(s.mem.commitUsed())) << " / " << bytes(double(s.mem.commitLimit))
		<< " | page file " << (s.pageFile.missing() ? "MISSING" : bytes(double(s.pageFile.effectiveBytes)))
		<< " configured [" << s.pageFile.configured.join("; ") << "]\n";
	out << "RAM modules: " << s.storage.ram.count << " x " << s.storage.ram.mtps << " MT/s -> "
		<< s.ramBandwidthGBs() << " GB/s\n";
	for (const auto& d : s.storage.disks)
		out << "Disk " << d.number << ": " << d.name << " | " << d.bus << " " << d.media << " | "
			<< d.letters.join(",") << " | ~" << d.readGBs() << " GB/s\n";
	out << "llama devices: " << s.llamaDevices.join(" ; ") << "\n";
	const auto& l = ctx.llama;
	out << "llama.cpp: " << l.dir << " | build " << l.build << " | " << l.variant << " | CUDA DLLs "
		<< l.cudaDlls.join(",") << " missing [" << l.missingCudaDlls.join(",") << "] | driver CUDA " << l.driverCuda
		<< "\n";
	out << "Download dir: " << PdSettings::downloadDir() << "\n\n";

	for (const auto& m : ctx.scan.models) {
		if (m.kind != PdModelKind::Model)
			continue;
		const auto& sm = m.summary;
		out << "MODEL " << m.displayName << " | " << bytes(double(m.sizeBytes)) << " | " << sm.arch << " | layers "
			<< sm.nLayer << " (kv " << sm.nKvLayers << ") | experts " << sm.nExpertUsed << "/" << sm.nExpert
			<< " | ctx " << sm.ctxTrain << " | nextn " << sm.nextnLayers << " | vocab " << sm.nVocab << "\n";
		out << "  files: " << m.files.join(", ") << "\n  sidecars: " << m.sidecarFiles.join(", ")
			<< "\n  missing parts: " << m.missingParts << " | " << m.note << "\n";
		out << "  bytes: dense " << bytes(double(sm.layerDenseBytes)) << " experts " << bytes(double(sm.expertBytes))
			<< " lookup " << bytes(double(sm.lookupBytes)) << " output " << bytes(double(sm.outputBytes)) << "\n";
		for (PdProfile prof : {PdProfile::Balanced, PdProfile::Fast, PdProfile::LongContext}) {
			QStringList reasons;
			PdLaunchConfig c = PdPlanner::recommend(m, s, PdSettings::serverDefaults(), &reasons, prof);
			c.alias = sm.name.toLower();
			PdPlannerInput in;
			in.model = &m;
			in.cfg = c;
			in.hw = &s;
			in.llamaExe = PdSettings::llamaServerExe();
			const PdPlan p = PdPlanner::plan(in);
			out << "  recommended (" << PdPlanner::profileToString(prof) << "): "
				<< c.buildArgs().join(' ').replace(QRegularExpression("--api-key \\S+"), "--api-key ***") << "\n";
			for (const auto& r : reasons)
				out << "    why: " << r << "\n";
			out << "  plan: VRAM " << bytes(double(p.gpuTotal())) << " (weights " << bytes(double(p.gpuWeights)) << ", kv "
				<< bytes(double(p.gpuKv)) << ", compute " << bytes(double(p.gpuCompute)) << ") budget "
				<< bytes(double(p.vramBudget)) << " | ngl " << p.ngl << " | experts on GPU " << p.expertLayersOnGpu << "/"
				<< p.expertLayers << " (n-cpu-moe " << p.nCpuMoe << ") | expert cache " << bytes(double(p.gpuMoeCache))
				<< " hit " << p.moeCacheHit << "\n";
			out << "  plan: CPU weights " << bytes(double(p.cpuWeights)) << " lookup " << bytes(double(p.lookupBytes))
				<< " repack " << bytes(double(p.repackCommit)) << " cache " << bytes(double(p.cacheRam)) << " | commit need "
				<< bytes(double(p.commitNeed)) << " avail " << bytes(double(p.commitAvail)) << " | disk overflow "
				<< bytes(double(p.diskOverflow)) << "\n";
			out << "  speed: " << p.tokPerSec << " tok/s (spec " << p.tokPerSecSpec << ") gpu " << p.gpuMsPerTok
				<< " ms ram " << p.ramMsPerTok << " ms disk " << p.diskMsPerTok << " ms | " << p.bottleneck << "\n";
			for (const auto& ch : p.checks)
				out << "  check[" << int(ch.level) << "] " << ch.title << " — " << ch.detail << "\n";
		}
		out << "\n";
	}
	for (const auto& e : ctx.scan.errors)
		out << "scan error: " << e << "\n";
}

// Screenshots must not show who took them: the home folder, user name and PC name in any visible
// text become neutral placeholders right before each capture.
void anonymize(QWidget* root) {
	const QString home = QDir::toNativeSeparators(QDir::homePath());
	const QString user = QString::fromLocal8Bit(qgetenv("USERNAME"));
	const QString host = QSysInfo::machineHostName();
	auto clean = [&](QString t) {
		for (const QString& h : {home, QDir::fromNativeSeparators(home)})
			t.replace(h, h.contains(QLatin1Char('/')) ? QStringLiteral("C:/Users/you") : QStringLiteral(R"(C:\Users\you)"),
					  Qt::CaseInsensitive);
		if (user.size() > 2)
			t.replace(user, QStringLiteral("you"), Qt::CaseInsensitive);
		if (host.size() > 2)
			t.replace(QRegularExpression(QStringLiteral(R"(\b%1\b)").arg(QRegularExpression::escape(host)),
										 QRegularExpression::CaseInsensitiveOption),
					  QStringLiteral("PC"));
		return t;
	};
	for (auto* w : root->findChildren<QLabel*>())
		w->setText(clean(w->text()));
	for (auto* w : root->findChildren<QLineEdit*>()) {
		w->setText(clean(w->text()));
		w->setPlaceholderText(clean(w->placeholderText()));
	}
	for (auto* w : root->findChildren<QAbstractButton*>())
		w->setText(clean(w->text()));
	for (auto* w : root->findChildren<QComboBox*>())
		for (int i = 0; i < w->count(); ++i)
			w->setItemText(i, clean(w->itemText(i)));
	for (auto* w : root->findChildren<QListWidget*>())
		for (int i = 0; i < w->count(); ++i)
			w->item(i)->setText(clean(w->item(i)->text()));
	for (auto* w : root->findChildren<QTextEdit*>())
		if (w->toPlainText().contains(user, Qt::CaseInsensitive) || w->toPlainText().contains(home, Qt::CaseInsensitive))
			w->setHtml(clean(w->toHtml()));
	for (auto* w : root->findChildren<QPlainTextEdit*>())
		w->setPlainText(clean(w->toPlainText()));
	for (auto* w : root->findChildren<QTreeWidget*>()) {
		for (QTreeWidgetItemIterator it(w); *it; ++it)
			for (int c = 0; c < (*it)->columnCount(); ++c)
				(*it)->setText(c, clean((*it)->text(c)));
	}
	root->setWindowTitle(clean(root->windowTitle()));
}

QPixmap grabClean(QWidget* w) {
	anonymize(w);
	return w->grab();
}

// Hugging Face page with a repository open (needs network): files tab and model card.
void waitFor(const std::function<bool()>& done, int ms) {
	QElapsedTimer t;
	t.start();
	while (!done() && t.elapsed() < ms)
		QApplication::processEvents(QEventLoop::AllEvents, 50);
}

void captureHub(PdMainWindow& win, const QDir& dir) {
	win.showPage(QStringLiteral("hub"));
	auto* hub = win.findChild<PdHubPage*>();
	if (!hub)
		return;
	QTreeWidget* repos = nullptr;
	QTreeWidget* files = nullptr;
	for (auto* t : hub->findChildren<QTreeWidget*>()) {
		const QString h = t->headerItem()->text(0);
		if (h == QLatin1String("Repository"))
			repos = t;
		else if (h.startsWith(QLatin1String("Quant")))
			files = t;
	}
	if (!repos || !files)
		return;
	waitFor([&] { return repos->topLevelItemCount() > 0; }, 15000);
	QTreeWidgetItem* pick = repos->topLevelItemCount() ? repos->topLevelItem(0) : nullptr;
	for (int i = 0; i < repos->topLevelItemCount(); ++i)
		if (repos->topLevelItem(i)->text(0).endsWith(QLatin1String("Qwen4-35B-A3B-GGUF"), Qt::CaseInsensitive))
			pick = repos->topLevelItem(i);
	if (!pick)
		return;
	waitFor([] { return false; }, 6000); // let the fit check fill in
	repos->setCurrentItem(pick);
	pick->setSelected(true);
	repos->scrollToItem(pick);
	waitFor([&] { return files->topLevelItemCount() > 1; }, 10000);
	waitFor([] { return false; }, 1500);
	grabClean(&win).save(dir.filePath(QStringLiteral("hub-get.png"))); // "Get it": version and features
	if (auto* tabs = hub->findChild<QTabBar*>()) {
		tabs->setCurrentIndex(1);
		waitFor([] { return false; }, 1000);
		grabClean(&win).save(dir.filePath(QStringLiteral("hub-files.png")));
		tabs->setCurrentIndex(2);
		waitFor([] { return false; }, 1500);
		grabClean(&win).save(dir.filePath(QStringLiteral("hub-card.png")));
	}
}

// every step of the setup screen (the llama.cpp and model steps need network)
void captureSetup(PdAppContext& ctx, PdMainWindow& win, const QDir& dir) {
	PdSetupDialog dlg(&ctx, &win);
	dlg.show();
	const int waits[] = {1500, 1500, 9000, 30000, 1500};
	for (int i = 0; i < PdSetupDialog::StepCount; ++i) {
		dlg.goTo(i);
		waitFor([] { return false; }, waits[i]);
		grabClean(&dlg).save(dir.filePath(QStringLiteral("setup-%1.png").arg(i + 1)));
		// the llama.cpp step again with a reinstall chosen, so the build picker shows
		if (i == 2)
			for (auto* cb : dlg.findChildren<QCheckBox*>())
				if (cb->isVisible() && cb->text().contains(QLatin1String("anyway"))) {
					cb->setChecked(true);
					waitFor([] { return false; }, 3000);
					grabClean(&dlg).save(dir.filePath(QStringLiteral("setup-3-build.png")));
					cb->setChecked(false);
				}
	}
	dlg.close();
}

// the tool start dialog is modal: grab it once it is up, then cancel it
void captureStartDialog(PdMainWindow& win, const QDir& dir) {
	QTimer::singleShot(800, [dir] {
		if (QWidget* w = QApplication::activeModalWidget()) {
			grabClean(w).save(dir.filePath(QStringLiteral("tool-start.png")));
			w->close();
		}
	});
	PdSession mode;
	QString folder;
	(void)PdToolsPage::chooseStart(&win, QStringLiteral("claude"), &mode, &folder);
}

} // namespace


int main(int argc, char* argv[]) {
	// started by llama-server as Llama Chat's web tools: no window, MCP on stdin/stdout
	for (int i = 1; i < argc; ++i)
		if (qstrcmp(argv[i], PdWebTools::kMcpFlag) == 0) {
			QCoreApplication core(argc, argv);
			return PdWebTools::runMcpServer();
		}
	// started by Paddock itself with administrator rights, for just this
	if (argc == 3 && qstrcmp(argv[1], PdNetwork::kFirewallFlag) == 0) {
		QCoreApplication core(argc, argv);
		return PdNetwork::runFirewallHelper(QByteArray(argv[2]).toInt());
	}
	// llama.cpp (-dev, -ts) then numbers NVIDIA GPUs the way nvidia-smi does; every child process inherits it
	qputenv("CUDA_DEVICE_ORDER", "PCI_BUS_ID");
	QApplication app(argc, argv);
	QApplication::setOrganizationName(QStringLiteral(PD_APP_NAME));
	QApplication::setApplicationName(QStringLiteral(PD_APP_NAME));
	QApplication::setApplicationVersion(QStringLiteral(PD_VERSION_STRING));
	QSettings::setDefaultFormat(QSettings::IniFormat);
	PdTheme::apply(app);
	app.setWindowIcon(appIcon());

	QCommandLineParser cli;
	cli.addHelpOption();
	cli.addVersionOption();
	QCommandLineOption screenshots(QStringLiteral("screenshots"), QStringLiteral("Save a PNG of every page and quit."),
								   QStringLiteral("dir"));
	QCommandLineOption report(QStringLiteral("report"), QStringLiteral("Write a hardware/model report and quit."),
							  QStringLiteral("file"));
	QCommandLineOption fetch(QStringLiteral("fetch"), QStringLiteral("Test: download <url> to <file> and quit."),
							 QStringLiteral("url|file"));
	cli.addOption(fetch);
	QCommandLineOption prune(QStringLiteral("prune-builds"),
							 QStringLiteral("Test: remove old llama.cpp builds next to <dir>, keeping two, and quit."),
							 QStringLiteral("dir"));
	cli.addOption(prune);
	QCommandLineOption writeIcon(QStringLiteral("write-icon"), QStringLiteral("Write the app icon as .ico and quit."),
								 QStringLiteral("file"));
	cli.addOption(writeIcon);
	QCommandLineOption installScripts(QStringLiteral("install-scripts"),
									  QStringLiteral("Test: write the coding-tool install scripts to <dir> and quit."),
									  QStringLiteral("dir"));
	cli.addOption(installScripts);
	QCommandLineOption simulateGpu(QStringLiteral("simulate-gpu"),
								   QStringLiteral("Test: plan as if this GPU were also installed, e.g. \"NVIDIA GeForce "
												  "RTX 3080,12288\" (name, MiB). Can be repeated."),
								   QStringLiteral("name,MiB"));
	cli.addOption(simulateGpu);
	QCommandLineOption testFolder(QStringLiteral("test-folder"),
								  QStringLiteral("Test: keep settings, builds and everything else in <dir>, next to a Paddock that runs."),
								  QStringLiteral("dir"));
	cli.addOption(testFolder);
	QCommandLineOption setUpMosavo(QStringLiteral("set-up-mosavo"),
								   QStringLiteral("Test, with --test-folder: press the button on the Mosavo page, save a PNG before and "
												  "after to <dir>, and keep serving."),
								   QStringLiteral("dir"));
	cli.addOption(setUpMosavo);
	QCommandLineOption noNvidiaSmi(QStringLiteral("without-nvidia-smi"),
								   QStringLiteral("Test: read the graphics cards from Windows, as on a PC with an AMD or Intel "
												  "card."));
	cli.addOption(noNvidiaSmi);
	cli.addOption(screenshots);
	cli.addOption(report);
	QCommandLineOption applyEffort(
		QStringLiteral("apply-effort"),
		QStringLiteral("Test: print the request body <body.json> for <path> as Paddock sends it to <model.gguf>."),
		QStringLiteral("model.gguf|path|body.json"));
	cli.addOption(applyEffort);
	QCommandLineOption tray(QStringLiteral("tray"), QStringLiteral("Start in the notification area, without a window."));
	cli.addOption(tray);
	cli.process(app);
	if (cli.isSet(testFolder))
		PdSettings::useTestFolder(cli.value(testFolder));
	if (cli.isSet(noNvidiaSmi))
		PdHardware::ignoreNvidiaSmi();
	for (const QString& g : cli.values(simulateGpu))
		PdHardware::simulateGpu(g);

	if (cli.isSet(writeIcon))
		return writeIco(cli.value(writeIcon)) ? 0 : 1;
	if (cli.isSet(installScripts)) {
		const QDir dir(cli.value(installScripts));
		QDir().mkpath(dir.path());
		for (const QString id : {"claude", "opencode", "codex", "qwen", "aider"}) {
			QFile f(dir.filePath("install-" + id + ".ps1"));
			if (f.open(QIODevice::WriteOnly))
				f.write("\xEF\xBB\xBF" + PdCodingTools::installScript(id).toUtf8());
		}
		return 0;
	}
	if (cli.isSet(applyEffort)) {
		const QStringList parts = cli.value(applyEffort).split('|');
		const PdModelSummary sum = pdSummarize({pdReadGguf(parts.value(0))});
		PdGatewayModel m;
		m.efforts = sum.reasoningEfforts;
		m.thinkingToggle = sum.thinkingToggle;
		QFile f(parts.value(2));
		if (!f.open(QIODevice::ReadOnly))
			return 1;
		QString applied;
		const QByteArray out = PdGateway::applyEffort(f.readAll(), parts.value(1), m, &applied);
		QTextStream(stdout) << "efforts: " << m.efforts.join(',') << " toggle: " << m.thinkingToggle
							<< " applied: " << applied << "\n" << out << Qt::endl;
		return 0;
	}
	if (cli.isSet(prune)) {
		qint64 freed = 0;
		for (const QString& r : PdLlamaUpdater::pruneOldBuilds(cli.value(prune), {}, 2, &freed))
			QTextStream(stdout) << "removed " << r << Qt::endl;
		QTextStream(stdout) << "freed " << freed << Qt::endl;
		return 0;
	}
	if (cli.isSet(fetch)) {
		const QStringList parts = cli.value(fetch).split('|');
		PdDownloadManager dl;
		QObject::connect(&dl, &PdDownloadManager::itemsChanged, &app, [&] {
			const auto& items = dl.items();
			if (items.isEmpty())
				return;
			const auto& it = items.first();
			if (it.state == PdDownloadItem::State::Done || it.state == PdDownloadItem::State::Failed) {
				QTextStream(stdout) << (it.state == PdDownloadItem::State::Done ? "DONE " : "FAILED ") << it.error
									<< " " << it.received << Qt::endl;
				app.exit(it.state == PdDownloadItem::State::Done ? 0 : 1);
			}
		});
		dl.enqueueUrl(QUrl(parts.value(0)), QStringLiteral("test"), parts.value(1), -1);
		return app.exec();
	}

	// one Paddock per user: a second start (sign-in, shortcut) brings the first one's window up and ends
	const bool testRun = cli.isSet(screenshots) || cli.isSet(report);
	const QString instanceName = QStringLiteral("Paddock-instance-") + QString::fromLocal8Bit(qgetenv("USERNAME")) +
								 (cli.isSet(testFolder) ? QStringLiteral("-test") : QString());
	QLocalServer instance;
	if (!testRun) {
		QLocalSocket other;
		other.connectToServer(instanceName);
		if (other.waitForConnected(500)) {
			other.write(cli.isSet(tray) ? "tray\n" : "show\n");
			other.waitForBytesWritten(1000);
			return 0;
		}
		instance.setSocketOptions(QLocalServer::UserAccessOption);
		QLocalServer::removeServer(instanceName);
		instance.listen(instanceName);
	}
	// closing the window may only hide it; PdMainWindow quits when it really closes
	QApplication::setQuitOnLastWindowClosed(false);

	// a Paddock update downloaded by the window; started below, once everything in this block is gone
	QString installer;
	int rc = 0;
	{
		PdAppContext ctx;
		ctx.ensureDefaults();
		PdMainWindow win(&ctx);
		if (testRun)
			win.setAutoSetup(false);
		QObject::connect(&instance, &QLocalServer::newConnection, &win, [&] {
			while (QLocalSocket* s = instance.nextPendingConnection()) {
				QObject::connect(s, &QLocalSocket::readyRead, &win, [s, &win] {
					if (!s->readAll().startsWith("tray"))
						win.showFromTray();
					s->deleteLater();
				});
				QObject::connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater);
			}
		});
		if (!(cli.isSet(tray) && !testRun && QSystemTrayIcon::isSystemTrayAvailable()))
			win.show();
		ctx.applyBackgroundSettings();

		ctx.hw->refreshStatic(PdSettings::llamaServerExe());
		ctx.refreshLlama();
		ctx.rescanModels();

		if (cli.isSet(setUpMosavo) && cli.isSet(testFolder)) {
			win.setAutoSetup(false);
			const QDir dir(cli.value(setUpMosavo));
			QDir().mkpath(dir.absolutePath());
			QTimer::singleShot(12000, &app, [&win, dir] {
				win.showPage(QStringLiteral("mosavo"));
				waitFor([] { return false; }, 500);
				win.grab().save(dir.filePath(QStringLiteral("mosavo-before.png")));
				QPushButton* go = nullptr;
				for (auto* b : win.findChildren<PdMosavoPage*>().first()->findChildren<QPushButton*>())
					if (b->objectName() == QLatin1String("primary"))
						go = b;
				go->click();
				waitFor([go] { return go->isHidden() || (go->isEnabled() && go->text() != QObject::tr("Set it up")); }, 20 * 60 * 1000);
				waitFor([] { return false; }, 1000);
				win.grab().save(dir.filePath(QStringLiteral("mosavo-after.png")));
			});
			// and says yes to whoever asks for the key, but not to one that's called No
			auto* yes = new QTimer(&app);
			QObject::connect(yes, &QTimer::timeout, &app, [dir] {
				for (QWidget* w : QApplication::topLevelWidgets())
					if (auto* box = qobject_cast<QMessageBox*>(w); box && box->isVisible() && box->objectName() == QLatin1String("pairing")) {
						box->grab().save(dir.filePath(QStringLiteral("pairing.png")));
						box->buttons().at(box->text().contains(QStringLiteral("“No”")) ? 1 : 0)->click();
						return;
					}
			});
			yes->start(3000);
		}
		if (cli.isSet(screenshots) || cli.isSet(report)) {
			// wait for the background probes, then capture and quit
			QTimer::singleShot(14000, &app, [&] {
				if (cli.isSet(report))
					writeReport(ctx, cli.value(report));
				if (cli.isSet(screenshots)) {
					const QDir dir(cli.value(screenshots));
					QDir().mkpath(dir.absolutePath());
					for (const QString& name : win.pageNames()) {
						win.showPage(name);
						QApplication::processEvents();
						grabClean(&win).save(dir.filePath(name + ".png"));
					}
					PdAboutDialog about(ctx.llama, &win);
					PdDonateDialog donate(&win);
					about.show();
					donate.show();
					QApplication::processEvents();
					// not grabClean: it would replace the author's name
					about.grab().save(dir.filePath(QStringLiteral("about.png")));
					grabClean(&donate).save(dir.filePath(QStringLiteral("donate.png")));
					about.close();
					donate.close();
					// Settings scrolled to the "In the background" card (tray, load on demand, idle unload)
					win.showPage(QStringLiteral("settings"));
					for (auto* l : win.findChildren<QLabel*>())
						if (l->text() == QLatin1String("In the background") && l->isVisibleTo(&win))
							for (QWidget* p = l->parentWidget(); p; p = p->parentWidget())
								if (auto* sa = qobject_cast<QScrollArea*>(p)) {
									sa->ensureWidgetVisible(l->parentWidget(), 0, 0);
									sa->verticalScrollBar()->setValue(l->parentWidget()->mapTo(sa->widget(), QPoint(0, 0)).y() - 20);
									break;
								}
					QApplication::processEvents();
					grabClean(&win).save(dir.filePath(QStringLiteral("settings-background.png")));
					// Models: the details scrolled down to the Parts section
					win.showPage(QStringLiteral("models"));
					for (auto* l : win.findChildren<QLabel*>(QStringLiteral("partsTitle")))
						for (QWidget* p = l->parentWidget(); p; p = p->parentWidget())
							if (auto* sa = qobject_cast<QScrollArea*>(p)) {
								sa->verticalScrollBar()->setValue(sa->verticalScrollBar()->maximum());
								break;
							}
					QApplication::processEvents();
					grabClean(&win).save(dir.filePath(QStringLiteral("models-parts.png")));
					// focus look check: a script-started window is never active, so :focus can't apply;
					// give one spin box the same accent border the :focus rule uses
					win.showPage(QStringLiteral("launch"));
					QSpinBox* spin = nullptr;
					for (auto* sb : win.launchPage()->findChildren<QSpinBox*>())
						if (!spin && sb->isVisible())
							spin = sb;
					if (spin) {
						spin->setStyleSheet(QStringLiteral("QSpinBox { border-color: %1; }")
												.arg(PdTheme::colorHex(PdTheme::kAccent)));
						QApplication::processEvents();
						grabClean(&win).save(dir.filePath(QStringLiteral("launch-focus.png")));
					}
				}
				if (cli.isSet(screenshots)) {
					captureHub(win, QDir(cli.value(screenshots)));
					captureSetup(ctx, win, QDir(cli.value(screenshots)));
					captureStartDialog(win, QDir(cli.value(screenshots)));
					PdWebActivityDialog web(&win);
					web.show();
					QApplication::processEvents();
					grabClean(&web).save(QDir(cli.value(screenshots)).filePath(QStringLiteral("web-activity.png")));
				}
				app.quit();
			});
		}
		rc = app.exec();
		installer = win.pendingInstaller();
	}
	// Only now, with the window, llama-server and its job object (and so any Paddock web tools it started)
	// gone, may the installer replace Paddock.exe and the Qt DLLs. The relaunched Paddock must not find
	// this one still answering as the running instance.
	if (!installer.isEmpty()) {
		instance.close();
		QString err;
		if (!PdAppUpdater::launchInstaller(installer, &err))
			QMessageBox::warning(nullptr, QStringLiteral("Paddock update"), err);
	}
	return rc;
}
