#include "core/PdLlamaUpdater.h"

#include "core/PdAppUpdater.h"
#include "core/PdSettings.h"

#include "core/PdHardware.h"
#include "core/PdVersion.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>

#include <algorithm>
#include <QStandardPaths>
#include <QVersionNumber>

bool PdLlamaInstall::driverTooOld() const {
	if (buildCuda.isEmpty() || driverCuda.isEmpty())
		return false;
	return QVersionNumber::fromString(driverCuda) < QVersionNumber::fromString(buildCuda);
}

PdLlamaUpdater::PdLlamaUpdater(QObject* parent) : QObject(parent) {}

PdLlamaInstall PdLlamaUpdater::inspect(const QString& llamaDir) {
	PdLlamaInstall in;
	in.dir = llamaDir;
	in.exe = QDir(llamaDir).filePath(QStringLiteral("llama-server.exe"));
	in.exists = !llamaDir.isEmpty() && QFileInfo::exists(in.exe);
	if (!in.exists)
		return in;

	QProcess p;
	p.setWorkingDirectory(llamaDir);
	p.setProcessChannelMode(QProcess::MergedChannels);
	p.start(in.exe, {QStringLiteral("--version")});
	if (p.waitForFinished(15000)) {
		const QString out = QString::fromUtf8(p.readAll());
		static const QRegularExpression buildRe(QStringLiteral("build (\\d+)"));
		const auto m = buildRe.match(out);
		if (m.hasMatch())
			in.build = m.captured(1).toInt();
		QStringList lines;
		for (const auto& l : out.split('\n'))
			if (l.contains("version") || l.contains("built with"))
				lines << l.trimmed();
		in.versionText = lines.join('\n');
	} else {
		p.kill();
	}
	// what this build can do, from its options
	QProcess help;
	help.setWorkingDirectory(llamaDir);
	help.setProcessChannelMode(QProcess::MergedChannels);
	help.start(in.exe, {QStringLiteral("--help")});
	if (help.waitForFinished(15000)) {
		const QByteArray out = help.readAll();
		in.hasRouter = out.contains("--models-preset") && out.contains("--models-autoload");
		in.hasSleep = out.contains("--sleep-idle-seconds");
		in.hasCors = out.contains("--cors-origins");
	} else {
		help.kill();
	}

	// variant from the release folder name: llama-b13026-bin-win-cuda-13.5-x64
	static const QRegularExpression varRe(QStringLiteral("bin-win-(.+)-(x64|arm64)"));
	const auto vm = varRe.match(QFileInfo(llamaDir).fileName());
	if (vm.hasMatch())
		in.variant = vm.captured(1);

	const QDir d(llamaDir);
	in.hasGgmlCuda = d.exists(QStringLiteral("ggml-cuda.dll"));
	for (const char* pat : {"cudart64_*.dll", "cublas64_*.dll", "cublasLt64_*.dll"}) {
		const QStringList hits = d.entryList({QString::fromLatin1(pat)}, QDir::Files);
		if (hits.isEmpty())
			in.missingCudaDlls << QString::fromLatin1(pat);
		in.cudaDlls << hits;
	}
	if (in.variant.startsWith(QLatin1String("cuda-")))
		in.buildCuda = in.variant.mid(5);
	else if (in.hasGgmlCuda && in.variant.isEmpty())
		in.variant = QStringLiteral("cuda");
	else if (in.variant.isEmpty() && d.exists(QStringLiteral("ggml-vulkan.dll")))
		in.variant = QStringLiteral("vulkan");
	if (!in.hasGgmlCuda)
		in.missingCudaDlls.clear();

	in.driverCuda = driverCudaVersion();
	return in;
}

QString PdLlamaUpdater::driverCudaVersion() {
	// the driver's supported CUDA version from the nvidia-smi banner
	const QString smi = PdHardware::nvidiaSmiPath();
	if (smi.isEmpty())
		return {};
	QProcess s;
	s.start(smi, {});
	if (!s.waitForFinished(8000)) {
		s.kill();
		return {};
	}
	static const QRegularExpression cudaRe(QStringLiteral("CUDA (?:UMD )?Version:\\s*([0-9.]+)"));
	const auto cm = cudaRe.match(QString::fromUtf8(s.readAllStandardOutput()));
	return cm.hasMatch() ? cm.captured(1) : QString();
}

QString PdLlamaUpdater::recommendVariant(const QStringList& variants, const QString& driverCuda,
										 const QStringList& adapters, QString* why) {
	auto say = [why](const QString& w) {
		if (why)
			*why = w;
	};
	if (!driverCuda.isEmpty()) {
		// newest CUDA build the driver can run
		const QVersionNumber drv = QVersionNumber::fromString(driverCuda);
		QString best;
		QVersionNumber bestV;
		for (const auto& v : variants) {
			if (!v.startsWith(QLatin1String("cuda-")))
				continue;
			const QVersionNumber cv = QVersionNumber::fromString(v.mid(5));
			if (cv <= drv && cv > bestV) {
				best = v;
				bestV = cv;
			}
		}
		if (!best.isEmpty()) {
			say(QStringLiteral("NVIDIA GPU; the driver supports CUDA %1, so the CUDA %2 build is the fastest option.")
					.arg(driverCuda, bestV.toString()));
			return best;
		}
		if (variants.contains(QLatin1String("vulkan"))) {
			say(QStringLiteral("NVIDIA GPU, but the driver (CUDA %1) is older than every CUDA build. Vulkan works "
							   "now; updating the NVIDIA driver allows the faster CUDA build.")
					.arg(driverCuda));
			return QStringLiteral("vulkan");
		}
	}
	for (const auto& a : adapters) {
		const bool amd = a.contains(QLatin1String("Radeon"), Qt::CaseInsensitive) ||
						 a.contains(QLatin1String("AMD"), Qt::CaseInsensitive);
		const bool intel = a.contains(QLatin1String("Arc"), Qt::CaseInsensitive) ||
						   (a.contains(QLatin1String("Intel"), Qt::CaseInsensitive) &&
							!a.contains(QLatin1String("UHD"), Qt::CaseInsensitive));
		if ((amd || intel) && variants.contains(QLatin1String("vulkan"))) {
			say(QStringLiteral("%1: the Vulkan build runs on AMD and Intel graphics without extra drivers.").arg(a));
			return QStringLiteral("vulkan");
		}
	}
	say(QStringLiteral("No supported graphics card found, so the CPU build is used. Small models still run well."));
	return variants.contains(QLatin1String("cpu")) ? QStringLiteral("cpu") : variants.value(0);
}

QString PdLlamaUpdater::findLlamaDir() {
	QStringList roots = {PdSettings::defaultLlamaRoot(),
						 QStandardPaths::writableLocation(QStandardPaths::DownloadLocation),
						 QStandardPaths::writableLocation(QStandardPaths::HomeLocation),
						 QStringLiteral("C:/llama.cpp"), QStringLiteral("D:/llama.cpp")};
	QString best;
	int bestBuild = -1;
	static const QRegularExpression bRe(QStringLiteral("llama-b(\\d+)"));
	for (const auto& r : roots) {
		QDirIterator it(r, {QStringLiteral("llama-server.exe")}, QDir::Files, QDirIterator::Subdirectories);
		int guard = 0;
		while (it.hasNext() && ++guard < 50) {
			const QString dir = QFileInfo(it.next()).absolutePath();
			const auto m = bRe.match(dir);
			const int b = m.hasMatch() ? m.captured(1).toInt() : 0;
			if (b > bestBuild) {
				bestBuild = b;
				best = dir;
			}
		}
	}
	const QString onPath = QStandardPaths::findExecutable(QStringLiteral("llama-server"));
	if (best.isEmpty() && !onPath.isEmpty())
		best = QFileInfo(onPath).absolutePath();
	return best;
}

void PdLlamaUpdater::checkForUpdates(const PdLlamaInstall& local) {
	QNetworkRequest req(QUrl(QStringLiteral("https://api.github.com/repos/ggml-org/llama.cpp/releases?per_page=60")));
	req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral(PD_APP_NAME "/" PD_VERSION_STRING));
	req.setRawHeader("Accept", "application/vnd.github+json");
	req.setTransferTimeout(30000);
	QNetworkReply* reply = m_net.get(req);
	const QString variant = local.variant.isEmpty() ? QStringLiteral("cuda-13.5") : local.variant;
	const int localBuild = local.build;
	connect(reply, &QNetworkReply::finished, this, [this, reply, variant, localBuild] {
		reply->deleteLater();
		m_newer.clear();
		m_variants.clear();
		if (reply->error() != QNetworkReply::NoError) {
			emit updatesChecked(PdAppUpdater::networkError(reply));
			return;
		}
		static const QRegularExpression tagRe(QStringLiteral("^b(\\d+)$"));
		const QString zipPattern = QStringLiteral("-bin-win-%1-x64.zip").arg(variant);
		const QString cudartName = QStringLiteral("cudart-llama-bin-win-%1-x64.zip").arg(variant);
		for (const auto& v : QJsonDocument::fromJson(reply->readAll()).array()) {
			const auto r = v.toObject();
			const auto tm = tagRe.match(r.value("tag_name").toString());
			if (!tm.hasMatch())
				continue;
			const int build = tm.captured(1).toInt();
			if (build == localBuild)
				m_localDate = QDateTime::fromString(r.value("published_at").toString(), Qt::ISODate);
			if (build <= localBuild)
				continue;
			PdLlamaRelease rel;
			rel.build = build;
			rel.tag = r.value("tag_name").toString();
			rel.published = QDateTime::fromString(r.value("published_at").toString(), Qt::ISODate);
			// first meaningful line of the notes, which sit inside <details>
			for (QString line : r.value("body").toString().split('\n')) {
				line = line.trimmed();
				if (line.isEmpty() || line.startsWith('<') || line.startsWith("**") || line.startsWith("- "))
					continue;
				rel.summary = line;
				break;
			}
			static const QRegularExpression variantRe(QStringLiteral("^llama-b\\d+-bin-win-(.+)-x64\\.zip$"));
			const bool collectVariants = m_variants.isEmpty();
			for (const auto& av : r.value("assets").toArray()) {
				const auto a = av.toObject();
				const QString name = a.value("name").toString();
				if (collectVariants)
					if (const auto vm = variantRe.match(name); vm.hasMatch())
						m_variants << vm.captured(1);
				if (name.startsWith("llama-" + rel.tag) && name.endsWith(zipPattern)) {
					rel.zipName = name;
					rel.zipUrl = QUrl(a.value("browser_download_url").toString());
					rel.zipSize = qint64(a.value("size").toDouble());
				} else if (name == cudartName) {
					rel.cudartName = name;
					rel.cudartUrl = QUrl(a.value("browser_download_url").toString());
					rel.cudartSize = qint64(a.value("size").toDouble());
				}
			}
			if (!rel.zipUrl.isEmpty())
				m_newer << rel;
		}
		std::sort(m_newer.begin(), m_newer.end(),
				  [](const PdLlamaRelease& a, const PdLlamaRelease& b) { return a.build > b.build; });
		emit updatesChecked({});
	});
}

QStringList PdLlamaUpdater::pruneOldBuilds(const QString& currentDir, const QString& inUseDir, int keep,
										   qint64* freed) {
	if (freed)
		*freed = 0;
	QStringList removed;
	if (currentDir.isEmpty() || keep < 1)
		return removed;
	static const QRegularExpression re(QStringLiteral(R"(^llama-b(\d+)-bin-win-.+$)"),
									   QRegularExpression::CaseInsensitiveOption);
	const QFileInfo cur(QDir::cleanPath(currentDir)); // no trailing slash, or the parent is the folder itself
	const QDir parent = cur.absoluteDir();
	auto same = [](const QString& a, const QString& b) {
		return !a.isEmpty() && !b.isEmpty() &&
			   QDir::cleanPath(QFileInfo(a).absoluteFilePath()).compare(QDir::cleanPath(QFileInfo(b).absoluteFilePath()),
																		Qt::CaseInsensitive) == 0;
	};
	struct Build {
		int number;
		QString path;
	};
	QList<Build> builds;
	for (const QFileInfo& d : parent.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
		const auto m = re.match(d.fileName());
		if (!m.hasMatch() || same(d.absoluteFilePath(), currentDir))
			continue;
		const QDir dir(d.absoluteFilePath());
		// a plain release build: the server and its DLLs, nothing of the user's
		if (!dir.exists(QStringLiteral("llama-server.exe")) ||
			!dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty())
			continue;
		builds.append({m.captured(1).toInt(), d.absoluteFilePath()});
	}
	std::sort(builds.begin(), builds.end(), [](const Build& a, const Build& b) { return a.number > b.number; });
	int kept = 1; // the current build
	for (const Build& b : builds) {
		if (kept < keep) {
			++kept;
			continue;
		}
		if (same(b.path, inUseDir))
			continue;
		qint64 size = 0;
		for (const QFileInfo& f : QDir(b.path).entryInfoList(QDir::Files))
			size += f.size();
		// rename first: it fails while any file is in use, so a build in use is never half deleted
		const QString trash = b.path + QStringLiteral(".removing");
		if (!QDir().rename(b.path, trash))
			continue;
		if (!QDir(trash).removeRecursively()) {
			QDir().rename(trash, b.path);
			continue;
		}
		removed << b.path;
		if (freed)
			*freed += size;
	}
	return removed;
}

void PdLlamaUpdater::install(const QString& zipPath, const QString& cudartZip, const PdLlamaInstall& current,
							 const QString& targetRoot) {
	// target: a folder named after the zip, inside targetRoot or next to the current install
	const QString parent = !targetRoot.isEmpty()	? targetRoot
						   : current.dir.isEmpty() ? QFileInfo(zipPath).absolutePath()
												   : QFileInfo(QDir::cleanPath(current.dir)).absolutePath();
	QDir().mkpath(parent);
	const QString target = QDir(parent).filePath(QFileInfo(zipPath).completeBaseName());
	if (QFileInfo::exists(QDir(target).filePath("llama-server.exe"))) {
		emit installFinished(target, {});
		return;
	}
	QDir().mkpath(target);
	emit installProgress(QStringLiteral("Extracting %1…").arg(QFileInfo(zipPath).fileName()));

	// Windows' own bsdtar (reads zip); a GNU tar earlier on PATH (Git, MSYS) misreads "C:" as a host
	const QString sysTar = QDir(QString::fromLocal8Bit(qgetenv("SystemRoot"))).filePath("System32/tar.exe");
	const QString tarExe = QFileInfo::exists(sysTar) ? QDir::toNativeSeparators(sysTar) : QStringLiteral("tar.exe");
	auto* tar = new QProcess(this);
	tar->setProgram(tarExe);
	connect(tar, &QProcess::errorOccurred, this, [=, this](QProcess::ProcessError e) {
		if (e != QProcess::FailedToStart)
			return;
		tar->deleteLater();
		emit installFinished({}, QStringLiteral("Could not run %1: %2").arg(tarExe, tar->errorString()));
	});
	tar->setArguments({QStringLiteral("-xf"), QDir::toNativeSeparators(zipPath), QStringLiteral("-C"),
					   QDir::toNativeSeparators(target)});
	tar->setProcessChannelMode(QProcess::MergedChannels);
	connect(tar, &QProcess::finished, this, [=, this](int code, QProcess::ExitStatus) {
		const QString out = QString::fromUtf8(tar->readAll());
		tar->deleteLater();
		if (code != 0) {
			emit installFinished({}, QStringLiteral("tar failed (%1): %2").arg(code).arg(out.left(400)));
			return;
		}
		// some zips contain a top-level folder; flatten it
		const QDir t(target);
		if (!t.exists("llama-server.exe")) {
			const auto subs = t.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
			if (subs.size() == 1 && QDir(t.filePath(subs.first())).exists("llama-server.exe")) {
				const QDir sub(t.filePath(subs.first()));
				for (const auto& f : sub.entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot))
					QFile::rename(sub.filePath(f), t.filePath(f));
				t.rmdir(subs.first());
			}
		}
		auto finish = [=, this] {
			// carry CUDA runtime DLLs over from the current install if still missing
			const PdLlamaInstall fresh = inspect(target);
			if (!fresh.cudaOk() && !current.cudaDlls.isEmpty()) {
				for (const auto& dll : current.cudaDlls)
					QFile::copy(QDir(current.dir).filePath(dll), QDir(target).filePath(dll));
				emit installProgress(QStringLiteral("Copied %1 CUDA runtime DLLs from the previous install")
										 .arg(current.cudaDlls.size()));
			}
			const bool ok = QFileInfo::exists(QDir(target).filePath("llama-server.exe"));
			emit installFinished(ok ? target : QString(),
								 ok ? QString() : QStringLiteral("llama-server.exe not found after extracting"));
		};
		if (cudartZip.isEmpty()) {
			finish();
			return;
		}
		emit installProgress(QStringLiteral("Extracting CUDA runtime…"));
		auto* tar2 = new QProcess(this);
		connect(tar2, &QProcess::errorOccurred, this, [=](QProcess::ProcessError e) {
			if (e == QProcess::FailedToStart) {
				tar2->deleteLater();
				finish();
			}
		});
		tar2->start(tarExe, {QStringLiteral("-xf"), QDir::toNativeSeparators(cudartZip),
												QStringLiteral("-C"), QDir::toNativeSeparators(target)});
		connect(tar2, &QProcess::finished, this, [=](int, QProcess::ExitStatus) {
			tar2->deleteLater();
			finish();
		});
	});
	tar->start();
}
