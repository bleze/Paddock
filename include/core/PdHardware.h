#pragma once

#include <QList>
#include <QString>
#include <QStringList>

struct PdCpuInfo {
	QString name;
	int physicalCores = 0;
	int logicalCores = 0;
	qint64 l3Bytes = 0;
	bool avx2 = false;
	bool avx512 = false;
};

struct PdMemoryStatus {
	qint64 totalPhys = 0;
	qint64 availPhys = 0;
	qint64 commitLimit = 0; // RAM + page file(s)
	qint64 commitAvail = 0;
	[[nodiscard]] qint64 commitUsed() const { return commitLimit - commitAvail; }
	[[nodiscard]] qint64 usedPhys() const { return totalPhys - availPhys; }
};

struct PdPageFileInfo {
	QStringList configured; // registry PagingFiles entries ("D:\pagefile.sys 0 0")
	bool systemManaged = false; // Windows sizes it (grows only when commit is nearly exhausted)
	qint64 effectiveBytes = 0;	// commit limit minus RAM
	qint64 configuredBytes = 0; // fixed sizes in the registry (maximum); active after a reboot
	[[nodiscard]] bool missing() const { return effectiveBytes < 512LL * 1024 * 1024; }
};

struct PdGpuInfo {
	int index = 0;
	QString name;
	qint64 vramTotal = 0;
	qint64 vramUsed = 0;
	qint64 vramFree = 0;
	QString driver;
	QString computeCap;
	int pcieGen = 0;
	int pcieWidth = 0;
	int utilPct = 0;
	int tempC = 0;
	double powerW = 0;
	int pstate = -1;	 // performance state: 0 = fastest, 8 = idle, -1 = unknown
	int memClockMHz = 0; // now and at most; 0 if unknown
	int memClockMaxMHz = 0;
	double bandwidthGBs = 0; // spec-sheet memory bandwidth, 0 if unknown
	QString luid;			 // set when Windows reported the card, not nvidia-smi: no temperature, power or clocks
	bool simulated = false;	 // added with --simulate-gpu, for testing without the card
};

struct PdDiskInfo {
	int number = -1;
	QString name;
	QString media; // SSD / HDD / Unspecified
	QString bus;   // NVMe / SATA / USB / ...
	qint64 size = 0;
	QStringList letters;
	[[nodiscard]] double readGBs() const; // rough sequential read speed
};

struct PdVolumeInfo {
	QString root; // "D:/"
	QString label;
	qint64 freeBytes = 0;
	qint64 totalBytes = 0;
	int diskNumber = -1;
};

struct PdRamModules {
	int count = 0;
	int mtps = 0; // configured MT/s
	qint64 perModuleBytes = 0;
};

struct PdStorageInfo {
	QList<PdDiskInfo> disks;
	QList<PdVolumeInfo> volumes;
	PdRamModules ram;
	QString error;
};

// What Paddock suggests for the page file
struct PdPageFileAdvice {
	enum class Level { Ok, Suggest, Risk };
	Level level = Level::Ok;
	qint64 recommendedBytes = 0; // fixed size, initial = maximum
	QString drive;				 // "D:"
	QString headline;			 // one sentence: what is wrong
	QString steps;				 // how to set it (plain text)
};

struct PdHardwareSnapshot {
	bool staticReady = false;
	PdCpuInfo cpu;
	PdMemoryStatus mem;
	PdPageFileInfo pageFile;
	QList<PdGpuInfo> gpus;
	PdStorageInfo storage;
	QStringList llamaDevices; // as reported by llama-server --list-devices

	[[nodiscard]] double ramBandwidthGBs() const;
	[[nodiscard]] const PdDiskInfo* diskForPath(const QString& path) const;
	[[nodiscard]] const PdVolumeInfo* volumeForPath(const QString& path) const;
	[[nodiscard]] qint64 vramTotal() const;
	[[nodiscard]] qint64 vramFree() const;
	[[nodiscard]] PdPageFileAdvice pageFileAdvice() const;
};

namespace PdHardware {

[[nodiscard]] PdCpuInfo queryCpu();
[[nodiscard]] PdMemoryStatus queryMemory();
[[nodiscard]] PdPageFileInfo queryPageFile(const PdMemoryStatus& mem);
// blocking helpers, call from a worker thread
[[nodiscard]] QList<PdGpuInfo> queryGpus();
[[nodiscard]] PdStorageInfo queryStorage();
[[nodiscard]] QStringList queryLlamaDevices(const QString& llamaServerExe);

[[nodiscard]] QString nvidiaSmiPath();
// names of all display adapters (any vendor), blocking (PowerShell CIM)
[[nodiscard]] QStringList queryDisplayAdapters();
[[nodiscard]] QStringList nvidiaSmiArgs();
[[nodiscard]] QList<PdGpuInfo> parseNvidiaSmi(const QByteArray& csv);
[[nodiscard]] double gpuBandwidthGBs(const QString& name, qint64 vramTotal = 0);
// llama.cpp's name for a GPU ("CUDA0", "Vulkan1"). Paddock starts llama.cpp with CUDA_DEVICE_ORDER=PCI_BUS_ID,
// so CUDA numbers its GPUs the way nvidia-smi does. Other builds name them as setLlamaDevices was told.
[[nodiscard]] QString llamaDeviceName(int gpuIndex);
// what queryLlamaDevices found, for llamaDeviceName; UI thread
void setLlamaDevices(const QList<PdGpuInfo>& gpus, const QStringList& devices);
// the device in `devices` ("Vulkan0: AMD Radeon ...") each GPU is; empty = not found
[[nodiscard]] QStringList matchLlamaDevices(const QList<PdGpuInfo>& gpus, const QStringList& devices);
// cards Windows reported, in the order llama.cpp numbers them, so -ts and -dev mean the same cards
void sortLikeLlama(QList<PdGpuInfo>& gpus, const QStringList& devices);
// "RTX 3080" for "NVIDIA GeForce RTX 3080": for places that list several GPUs
[[nodiscard]] QString shortGpuName(const QString& name);
// testing aid: as on a PC without nvidia-smi, so cards are read from Windows
void ignoreNvidiaSmi();
// testing aid: an extra GPU that nvidia-smi results are padded with ("NAME,MiB")
void simulateGpu(const QString& spec);

} // namespace PdHardware
