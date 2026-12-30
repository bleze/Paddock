#include "core/PdHardware.h"

#include "core/PdFormat.h"
#include "core/PdWinGpu.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QThread>

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

double PdDiskInfo::readGBs() const {
	if (bus.compare(QLatin1String("NVMe"), Qt::CaseInsensitive) == 0) {
		// Gen4/Gen5 drives commonly carry these model families in their names
		static const QRegularExpression fast(QStringLiteral("990|980 PRO|SN850|SN8100|T700|T705|FireCuda 530|KC3000|"
														   "P5 Plus|Gen ?4|Gen ?5|9100"),
											 QRegularExpression::CaseInsensitiveOption);
		return fast.match(name).hasMatch() ? 6.0 : 3.0;
	}
	if (media.compare(QLatin1String("HDD"), Qt::CaseInsensitive) == 0)
		return 0.15;
	if (bus.compare(QLatin1String("USB"), Qt::CaseInsensitive) == 0)
		return 0.35;
	return 0.5; // SATA SSD / unknown
}

double PdHardwareSnapshot::ramBandwidthGBs() const {
	if (storage.ram.mtps <= 0)
		return 40.0;
	// desktop boards are dual channel; one module per channel at most counts
	const int channels = std::clamp(storage.ram.count, 1, 2);
	return storage.ram.mtps * 8.0 * channels / 1000.0;
}

const PdVolumeInfo* PdHardwareSnapshot::volumeForPath(const QString& path) const {
	const QString abs = QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()).toUpper();
	const PdVolumeInfo* best = nullptr;
	for (const auto& v : storage.volumes)
		if (abs.startsWith(v.root.toUpper()) && (!best || v.root.size() > best->root.size()))
			best = &v;
	return best;
}

const PdDiskInfo* PdHardwareSnapshot::diskForPath(const QString& path) const {
	const auto* v = volumeForPath(path);
	if (!v)
		return nullptr;
	for (const auto& d : storage.disks)
		if (d.number == v->diskNumber)
			return &d;
	return nullptr;
}

qint64 PdHardwareSnapshot::vramTotal() const {
	qint64 t = 0;
	for (const auto& g : gpus)
		t += g.vramTotal;
	return t;
}

PdPageFileAdvice PdHardwareSnapshot::pageFileAdvice() const {
	constexpr qint64 GiB = 1024LL * 1024 * 1024;
	PdPageFileAdvice a;
	// as large as RAM (16-64 GB): room for a model load spike on top of everything else
	a.recommendedBytes = std::clamp<qint64>((mem.totalPhys + 4 * GiB - 1) / (4 * GiB) * 4 * GiB, 16 * GiB, 64 * GiB);

	// drive: where the page file already is if it has room, else the roomiest SSD
	auto isHdd = [this](const PdVolumeInfo& v) {
		for (const auto& d : storage.disks)
			if (d.number == v.diskNumber)
				return d.media == QLatin1String("HDD");
		return false;
	};
	const PdVolumeInfo* pick = nullptr;
	// 1. the drive the page file is already on, if it is an SSD with room
	for (const QString& c : pageFile.configured)
		for (const auto& v : storage.volumes)
			if (!c.startsWith(QLatin1String("?:")) && c.left(2).compare(v.root.left(2), Qt::CaseInsensitive) == 0 &&
				!isHdd(v) && v.freeBytes >= a.recommendedBytes + 20 * GiB)
				pick = &v;
	// 2. the roomiest SSD, 3. the roomiest drive of any kind
	for (const bool allowHdd : {false, true}) {
		if (pick)
			break;
		for (const auto& v : storage.volumes)
			if ((allowHdd || !isHdd(v)) && (!pick || v.freeBytes > pick->freeBytes))
				pick = &v;
	}
	a.drive = pick ? pick->root.left(2).toUpper() : QStringLiteral("C:");
	if (pick)
		a.recommendedBytes = std::max<qint64>(4 * GiB, std::min(a.recommendedBytes, pick->freeBytes / 4 / GiB * GiB));

	const QString gb = QString::number(a.recommendedBytes / GiB);
	const QString cur = QString::number(double(pageFile.effectiveBytes) / double(GiB), 'f', 1);
	if (pageFile.configuredBytes >= a.recommendedBytes * 3 / 4 && pageFile.effectiveBytes < pageFile.configuredBytes * 3 / 4) {
		// already set, waiting for the reboot
		a.level = PdPageFileAdvice::Level::Suggest;
		a.headline = QStringLiteral("A %1 GB page file is configured but only %2 GB is active.")
						 .arg(pageFile.configuredBytes / GiB)
						 .arg(cur);
		a.steps = QStringLiteral("Reboot to activate it.");
		return a;
	}
	if (pageFile.missing()) {
		a.level = PdPageFileAdvice::Level::Risk;
		a.headline = QStringLiteral("No page file: when memory runs out, allocations fail and programs crash.");
	} else if (pageFile.effectiveBytes < a.recommendedBytes * 3 / 4) {
		a.level = PdPageFileAdvice::Level::Suggest;
		a.headline = pageFile.systemManaged
						 ? QStringLiteral("The page file is system managed and currently %1 GB. Windows only grows it "
										  "when memory is nearly full, which is too slow for a model load that asks "
										  "for gigabytes within seconds.")
							   .arg(cur)
						 : QStringLiteral("The page file is only %1 GB; a model load can need more headroom.").arg(cur);
	}
	a.steps = QStringLiteral("Set a fixed %1 GB page file on %2. In Virtual memory → Change → untick “Automatically "
							 "manage paging file size” → select %2 → Custom size: initial and maximum %3 MB → Set "
							 "→ OK, then reboot.")
				  .arg(gb, a.drive)
				  .arg(a.recommendedBytes / (1024 * 1024));
	return a;
}

qint64 PdHardwareSnapshot::vramFree() const {
	qint64 t = 0;
	for (const auto& g : gpus)
		t += g.vramFree;
	return t;
}

namespace PdHardware {

PdCpuInfo queryCpu() {
	PdCpuInfo c;
#ifdef Q_OS_WIN
	QSettings reg(QStringLiteral("HKEY_LOCAL_MACHINE\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0"),
				  QSettings::NativeFormat);
	c.name = reg.value(QStringLiteral("ProcessorNameString")).toString().trimmed();
	// "AMD Ryzen 7 5800X3D 8-Core Processor" -> "AMD Ryzen 7 5800X3D"
	// "Intel(R) Core(TM) i7-9700K CPU @ 3.60GHz" -> "Intel Core i7-9700K"
	static const QRegularExpression noise(
		QStringLiteral(R"(\((?:R|TM|C)\)|\s+\d+-Core Processor|\s+(?:CPU|Processor)\b|\s+@\s*[\d.]+\s*GHz)"),
		QRegularExpression::CaseInsensitiveOption);
	c.name = c.name.replace(noise, QString()).simplified();

	DWORD len = 0;
	GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
	QByteArray buf(int(len), 0);
	if (len && GetLogicalProcessorInformationEx(
				   RelationAll, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()), &len)) {
		const char* p = buf.constData();
		const char* end = p + len;
		while (p < end) {
			auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(p);
			if (info->Relationship == RelationProcessorCore) {
				++c.physicalCores;
				for (WORD g = 0; g < info->Processor.GroupCount; ++g) {
					KAFFINITY mask = info->Processor.GroupMask[g].Mask;
					while (mask) {
						c.logicalCores += int(mask & 1);
						mask >>= 1;
					}
				}
			} else if (info->Relationship == RelationCache && info->Cache.Level == 3) {
				c.l3Bytes += info->Cache.CacheSize;
			}
			p += info->Size;
		}
	}
	c.avx2 = IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE);
	c.avx512 = IsProcessorFeaturePresent(PF_AVX512F_INSTRUCTIONS_AVAILABLE);
#endif
	if (c.logicalCores == 0)
		c.logicalCores = QThread::idealThreadCount();
	if (c.physicalCores == 0)
		c.physicalCores = c.logicalCores;
	return c;
}

PdMemoryStatus queryMemory() {
	PdMemoryStatus m;
#ifdef Q_OS_WIN
	MEMORYSTATUSEX s{};
	s.dwLength = sizeof(s);
	if (GlobalMemoryStatusEx(&s)) {
		m.totalPhys = qint64(s.ullTotalPhys);
		m.availPhys = qint64(s.ullAvailPhys);
		m.commitLimit = qint64(s.ullTotalPageFile);
		m.commitAvail = qint64(s.ullAvailPageFile);
	}
#endif
	return m;
}

PdPageFileInfo queryPageFile(const PdMemoryStatus& mem) {
	PdPageFileInfo p;
#ifdef Q_OS_WIN
	QSettings reg(QStringLiteral("HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Control\\Session "
								 "Manager\\Memory Management"),
				  QSettings::NativeFormat);
	for (const QString& s : reg.value(QStringLiteral("PagingFiles")).toStringList())
		if (!s.trimmed().isEmpty())
			p.configured.append(s.trimmed());
	// "?:\pagefile.sys" = automatic for all drives; "D:\pagefile.sys 0 0" (or no sizes) = system managed on D:
	for (const QString& s : p.configured) {
		const QStringList parts = s.split(QLatin1Char(' '), Qt::SkipEmptyParts);
		if (s.startsWith(QLatin1String("?:")) || parts.size() < 3 || (parts[1] == QLatin1String("0") && parts[2] == QLatin1String("0")))
			p.systemManaged = true;
		else
			p.configuredBytes += parts[2].toLongLong() * 1024 * 1024;
	}
#endif
	p.effectiveBytes = std::max<qint64>(0, mem.commitLimit - mem.totalPhys);
	return p;
}

namespace {
bool& nvidiaSmiIgnored() {
	static bool ignored = false;
	return ignored;
}
QStringList& llamaNames() {
	static QStringList names; // by GPU index
	return names;
}
} // namespace

void ignoreNvidiaSmi() {
	nvidiaSmiIgnored() = true;
}

QString nvidiaSmiPath() {
	if (nvidiaSmiIgnored())
		return {};
	QString exe = QStandardPaths::findExecutable(QStringLiteral("nvidia-smi"));
	if (exe.isEmpty() && QFileInfo::exists(QStringLiteral("C:/Windows/System32/nvidia-smi.exe")))
		exe = QStringLiteral("C:/Windows/System32/nvidia-smi.exe");
	return exe;
}

QStringList nvidiaSmiArgs() {
	return {QStringLiteral("--query-gpu=index,name,memory.total,memory.used,memory.free,driver_version,compute_cap,"
						   "pcie.link.gen.max,pcie.link.width.current,utilization.gpu,temperature.gpu,power.draw,"
						   "pstate,clocks.mem,clocks.max.mem"),
			QStringLiteral("--format=csv,noheader,nounits")};
}

namespace {
QList<PdGpuInfo>& simulatedGpus() {
	static QList<PdGpuInfo> list;
	return list;
}
} // namespace

QList<PdGpuInfo> parseNvidiaSmi(const QByteArray& csv) {
	QList<PdGpuInfo> out;
	for (const QByteArray& rawLine : csv.split('\n')) {
		const QString line = QString::fromUtf8(rawLine).trimmed();
		if (line.isEmpty())
			continue;
		const QStringList f = line.split(',');
		if (f.size() < 12)
			continue;
		auto num = [&](int i) { return f[i].trimmed().toDouble(); };
		PdGpuInfo g;
		g.index = f[0].trimmed().toInt();
		g.name = f[1].trimmed();
		g.vramTotal = qint64(num(2) * PdFormat::MiB);
		g.vramUsed = qint64(num(3) * PdFormat::MiB);
		g.vramFree = qint64(num(4) * PdFormat::MiB);
		g.driver = f[5].trimmed();
		g.computeCap = f[6].trimmed();
		g.pcieGen = int(num(7));
		g.pcieWidth = int(num(8));
		g.utilPct = int(num(9));
		g.tempC = int(num(10));
		g.powerW = num(11);
		if (f.size() >= 15) {
			bool ok = false;
			const int state = f[12].trimmed().mid(1).toInt(&ok); // "P2"
			g.pstate = ok ? state : -1;
			g.memClockMHz = int(num(13));
			g.memClockMaxMHz = int(num(14));
		}
		g.bandwidthGBs = gpuBandwidthGBs(g.name, g.vramTotal);
		out.append(g);
	}
	if (!out.isEmpty())
		for (PdGpuInfo g : simulatedGpus()) {
			g.index = out.last().index + 1;
			g.driver = out.first().driver;
			out.append(g);
		}
	return out;
}

QString shortGpuName(const QString& name) {
	QString n = name;
	n.remove(QStringLiteral("NVIDIA ")).remove(QStringLiteral("GeForce "));
	n.remove(QStringLiteral("AMD Radeon ")).remove(QStringLiteral("Intel(R) ")).remove(QStringLiteral("(TM)"));
	return n.trimmed();
}

QString llamaDeviceName(int gpuIndex) {
	const QString known = llamaNames().value(gpuIndex);
	return known.isEmpty() ? QStringLiteral("CUDA%1").arg(gpuIndex) : known;
}

QStringList matchLlamaDevices(const QList<PdGpuInfo>& gpus, const QStringList& devices) {
	QStringList out;
	QList<bool> taken(devices.size(), false);
	for (const PdGpuInfo& g : gpus) {
		QString found;
		for (qsizetype i = 0; i < devices.size() && found.isEmpty(); ++i) {
			const qsizetype colon = devices[i].indexOf(QLatin1String(": "));
			// the name, then " (16375 MiB, ...)": "RX 7900 XT" is not the start of "RX 7900 XTX"
			if (taken[i] || colon < 0 ||
				!devices[i].mid(colon + 2).startsWith(g.name + QLatin1String(" ("), Qt::CaseInsensitive))
				continue;
			taken[i] = true;
			found = devices[i].left(colon);
		}
		out << found;
	}
	return out;
}

void sortLikeLlama(QList<PdGpuInfo>& gpus, const QStringList& devices) {
	const QStringList names = matchLlamaDevices(gpus, devices);
	QList<QPair<qsizetype, PdGpuInfo>> order;
	for (qsizetype i = 0; i < gpus.size(); ++i) {
		qsizetype at = devices.size() + i; // unknown ones last, in their own order
		for (qsizetype d = 0; d < devices.size() && !names[i].isEmpty(); ++d)
			if (devices[d].startsWith(names[i] + QLatin1Char(':')))
				at = d;
		order.append({at, gpus[i]});
	}
	std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	for (qsizetype i = 0; i < gpus.size(); ++i) {
		gpus[i] = order[i].second;
		gpus[i].index = int(i);
	}
}

void setLlamaDevices(const QList<PdGpuInfo>& gpus, const QStringList& devices) {
	const QStringList found = matchLlamaDevices(gpus, devices);
	static const QRegularExpression kindRe(QStringLiteral("^([A-Za-z]+)\\d+:"));
	const QString kind = devices.isEmpty() ? QString() : kindRe.match(devices.first()).captured(1);
	QStringList names;
	for (qsizetype i = 0; i < gpus.size(); ++i) {
		const int index = gpus[i].index;
		while (names.size() <= index)
			names << QString();
		names[index] = !found[i].isEmpty() ? found[i]
					   : kind.isEmpty()	   ? QString()
										   : kind + QString::number(index);
	}
	llamaNames() = names;
}

void simulateGpu(const QString& spec) {
	const int comma = spec.lastIndexOf(QLatin1Char(','));
	PdGpuInfo g;
	g.name = spec.left(comma).trimmed();
	g.vramTotal = qint64(spec.mid(comma + 1).trimmed().toDouble() * PdFormat::MiB);
	if (comma <= 0 || g.name.isEmpty() || g.vramTotal <= 0)
		return;
	g.vramUsed = 300 * PdFormat::MiB; // the driver's own share on an idle card
	g.vramFree = g.vramTotal - g.vramUsed;
	g.computeCap = QStringLiteral("8.6");
	g.pcieGen = 4;
	g.pcieWidth = 16;
	g.bandwidthGBs = gpuBandwidthGBs(g.name, g.vramTotal);
	g.simulated = true;
	simulatedGpus().append(g);
}

QList<PdGpuInfo> queryGpus() {
	if (const QString exe = nvidiaSmiPath(); !exe.isEmpty()) {
		QProcess p;
		p.start(exe, nvidiaSmiArgs());
		if (p.waitForFinished(8000) && p.exitCode() == 0)
			if (const auto gpus = parseNvidiaSmi(p.readAllStandardOutput()); !gpus.isEmpty())
				return gpus;
	}
	QList<PdGpuInfo> gpus = PdWinGpu::cards();
	PdWinGpu().update(gpus);
	for (PdGpuInfo g : simulatedGpus()) {
		g.index = int(gpus.size());
		g.computeCap.clear();
		g.pcieGen = 0;
		gpus << g;
	}
	return gpus;
}

double gpuBandwidthGBs(const QString& name, qint64 vramTotal) {
	// the RTX 3080 came with 10 GB (760 GB/s) and later 12 GB (912 GB/s)
	if (name.contains(QLatin1String("RTX 3080"), Qt::CaseInsensitive) &&
		!name.contains(QLatin1String("Ti"), Qt::CaseInsensitive) && vramTotal > 11 * PdFormat::GiB)
		return 912;
	// spec-sheet memory bandwidth; first match wins so longer names come first
	static const QList<QPair<QString, double>> table = {
		{"RTX 5090", 1792},		 {"RTX 5080", 960},			{"RTX 5070 Ti", 896},	  {"RTX 5070", 672},
		{"RTX 5060 Ti", 448},	 {"RTX 5060", 448},			{"RTX 4090", 1008},		  {"RTX 4080 SUPER", 736},
		{"RTX 4080", 717},		 {"RTX 4070 Ti SUPER", 672}, {"RTX 4070 Ti", 504},	  {"RTX 4070 SUPER", 504},
		{"RTX 4070", 504},		 {"RTX 4060 Ti", 288},		{"RTX 4060", 272},		  {"RTX 3090 Ti", 1008},
		{"RTX 3090", 936},		 {"RTX 3080 Ti", 912},		{"RTX 3080", 760},		  {"RTX 3070 Ti", 608},
		{"RTX 3070", 448},		 {"RTX 3060 Ti", 448},		{"RTX 3060", 360},		  {"RTX 2080 Ti", 616},
		{"RTX A6000", 768},		 {"RTX 6000 Ada", 960},		{"RTX PRO 6000", 1792},	  {"A100", 1935},
		{"H100", 3350},			 {"L40S", 864},				{"TITAN RTX", 672},
		{"RX 9070 GRE", 432},	 {"RX 9070", 640},			{"RX 9060 XT", 320},	  {"RX 7900 XTX", 960},
		{"RX 7900 XT", 800},	 {"RX 7900 GRE", 576},		{"RX 7800 XT", 624},	  {"RX 7700 XT", 432},
		{"RX 7600", 288},		 {"RX 6950 XT", 576},		{"RX 6900 XT", 512},	  {"RX 6800", 512},
		{"RX 6750 XT", 432},	 {"RX 6700 XT", 384},		{"RX 6700", 320},		  {"RX 6650 XT", 280},
		{"RX 6600 XT", 256},	 {"RX 6600", 224},			{"RX 6500 XT", 144},	  {"Arc(TM) B580", 456},
		{"Arc(TM) B570", 380},	 {"Arc(TM) A770", 560},		{"Arc(TM) A750", 512},	  {"Arc(TM) A580", 512},
	};
	for (const auto& [key, bw] : table)
		if (name.contains(key, Qt::CaseInsensitive))
			return bw;
	return 0;
}

namespace {

QString mediaName(const QJsonValue& v) {
	if (v.isString())
		return v.toString();
	switch (v.toInt()) {
	case 3:
		return QStringLiteral("HDD");
	case 4:
		return QStringLiteral("SSD");
	case 5:
		return QStringLiteral("SCM");
	default:
		return QStringLiteral("Unspecified");
	}
}

QString busName(const QJsonValue& v) {
	if (v.isString())
		return v.toString();
	switch (v.toInt()) {
	case 1:
		return QStringLiteral("SCSI");
	case 3:
		return QStringLiteral("ATA");
	case 7:
		return QStringLiteral("USB");
	case 8:
		return QStringLiteral("RAID");
	case 10:
		return QStringLiteral("SAS");
	case 11:
		return QStringLiteral("SATA");
	case 12:
		return QStringLiteral("SD");
	case 17:
		return QStringLiteral("NVMe");
	default:
		return QStringLiteral("Other");
	}
}

QJsonArray asArray(const QJsonValue& v) {
	if (v.isArray())
		return v.toArray();
	if (v.isObject())
		return QJsonArray{v};
	return {};
}

} // namespace

PdStorageInfo queryStorage() {
	PdStorageInfo info;
	const QString script = QStringLiteral(
		"$ErrorActionPreference='SilentlyContinue';"
		"$d=@(Get-PhysicalDisk | Select-Object DeviceId,FriendlyName,"
		"@{n='MediaType';e={[string]$_.MediaType}},@{n='BusType';e={[string]$_.BusType}},Size);"
		"$p=@(Get-Partition | Where-Object DriveLetter | Select-Object DiskNumber,"
		"@{n='DriveLetter';e={[string]$_.DriveLetter}});"
		"$m=@(Get-CimInstance Win32_PhysicalMemory | Select-Object Capacity,ConfiguredClockSpeed,Speed);"
		"[pscustomobject]@{disks=$d;parts=$p;mem=$m} | ConvertTo-Json -Depth 4 -Compress");
	QProcess ps;
	ps.start(QStringLiteral("powershell.exe"),
			 {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"), QStringLiteral("-Command"), script});
	if (!ps.waitForFinished(20000)) {
		ps.kill();
		info.error = QStringLiteral("PowerShell storage query timed out");
	} else {
		QJsonParseError err{};
		const auto doc = QJsonDocument::fromJson(ps.readAllStandardOutput(), &err);
		if (doc.isObject()) {
			const auto root = doc.object();
			for (const auto& v : asArray(root.value("disks"))) {
				const auto o = v.toObject();
				PdDiskInfo d;
				d.number = o.value("DeviceId").toVariant().toInt();
				d.name = o.value("FriendlyName").toString();
				d.media = mediaName(o.value("MediaType"));
				d.bus = busName(o.value("BusType"));
				d.size = qint64(o.value("Size").toDouble());
				info.disks.append(d);
			}
			QMap<QString, int> letterToDisk;
			for (const auto& v : asArray(root.value("parts"))) {
				const auto o = v.toObject();
				const QString letter = o.value("DriveLetter").toString().left(1).toUpper();
				const int disk = o.value("DiskNumber").toInt();
				if (letter.isEmpty())
					continue;
				letterToDisk[letter] = disk;
				for (auto& d : info.disks)
					if (d.number == disk)
						d.letters.append(letter + ":");
			}
			const auto mods = asArray(root.value("mem"));
			info.ram.count = int(mods.size());
			for (const auto& v : mods) {
				const auto o = v.toObject();
				const int speed = o.value("ConfiguredClockSpeed").toInt();
				info.ram.mtps = std::max(info.ram.mtps, speed > 0 ? speed : o.value("Speed").toInt());
				info.ram.perModuleBytes = qint64(o.value("Capacity").toDouble());
			}
			for (const QStorageInfo& s : QStorageInfo::mountedVolumes()) {
				if (!s.isValid() || !s.isReady() || s.bytesTotal() <= 0)
					continue;
				PdVolumeInfo vol;
				vol.root = QDir::fromNativeSeparators(s.rootPath());
				if (!vol.root.endsWith('/'))
					vol.root += '/';
				vol.label = s.name();
				vol.freeBytes = s.bytesAvailable();
				vol.totalBytes = s.bytesTotal();
				vol.diskNumber = letterToDisk.value(vol.root.left(1).toUpper(), -1);
				info.volumes.append(vol);
			}
		} else {
			info.error = QStringLiteral("Could not parse storage query: %1").arg(err.errorString());
		}
	}
	return info;
}

QStringList queryLlamaDevices(const QString& llamaServerExe) {
	QStringList out;
	if (llamaServerExe.isEmpty() || !QFileInfo::exists(llamaServerExe))
		return out;
	QProcess p;
	p.setWorkingDirectory(QFileInfo(llamaServerExe).absolutePath());
	p.setProcessChannelMode(QProcess::MergedChannels);
	p.start(llamaServerExe, {QStringLiteral("--list-devices")});
	if (!p.waitForFinished(20000)) {
		p.kill();
		return out;
	}
	// lines look like "  CUDA0: NVIDIA GeForce RTX 4080 SUPER (16375 MiB, 15012 MiB free)"
	static const QRegularExpression dev(QStringLiteral("^\\s*([A-Za-z]+\\d+):\\s*(.+)$"));
	for (const QByteArray& raw : p.readAll().split('\n')) {
		const auto m = dev.match(QString::fromUtf8(raw).trimmed());
		if (m.hasMatch())
			out.append(m.captured(1) + ": " + m.captured(2).trimmed());
	}
	return out;
}


QStringList queryDisplayAdapters() {
	QProcess p;
	p.start(QStringLiteral("powershell.exe"),
			{QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"), QStringLiteral("-Command"),
			 QStringLiteral("Get-CimInstance Win32_VideoController | ForEach-Object { $_.Name }")});
	QStringList out;
	if (!p.waitForFinished(15000)) {
		p.kill();
		return out;
	}
	for (const auto& line : QString::fromLocal8Bit(p.readAllStandardOutput()).split('\n'))
		if (!line.trimmed().isEmpty() && !line.contains(QLatin1String("Basic Display"), Qt::CaseInsensitive) &&
			!line.contains(QLatin1String("Remote Display"), Qt::CaseInsensitive))
			out << line.trimmed();
	return out;
}

} // namespace PdHardware
