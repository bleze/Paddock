#pragma once

#include "core/PdGguf.h"
#include "core/PdHardware.h"
#include "core/PdLaunchConfig.h"

#include <QList>
#include <QString>

#include <algorithm>

struct PdCheck {
	enum class Level { Ok, Info, Warn, Error };
	Level level = Level::Info;
	QString title;
	QString detail;
};

// One GPU's part of a plan. With several GPUs llama.cpp splits the layers (split mode "layer"): each GPU
// holds a run of consecutive layers with their KV cache, the first GPU starts, the last one ends with the
// output layer, and a token passes through them one after another.
struct PdGpuShare {
	int index = 0; // nvidia-smi number
	QString name;
	double bandwidthGBs = 0;
	qint64 total = 0;
	qint64 other = 0; // used by other programs
	qint64 margin = 0;
	qint64 weights = 0;
	qint64 kv = 0;
	qint64 compute = 0;
	qint64 moeCache = 0; // this GPU's part of --moe-cache-mib
	int firstLayer = -1;
	int layers = 0; // layers placed here, the output layer not counted
	bool output = false;
	[[nodiscard]] qint64 used() const { return weights + kv + compute + moeCache; }
	[[nodiscard]] qint64 budget() const { return std::max<qint64>(0, total - other - margin); }
};

// Estimated outcome of a launch configuration on this machine. All numbers are
// estimates; llama-server's own -fit decides the final placement in auto mode.
struct PdPlan {
	bool valid = false;

	// VRAM
	qint64 vramTotal = 0;
	qint64 vramOther = 0; // used by other programs right now
	qint64 vramMargin = 0;
	qint64 vramBudget = 0;
	qint64 gpuWeights = 0;
	qint64 gpuKv = 0;
	qint64 gpuCompute = 0;
	qint64 gpuMoeCache = 0; // VRAM cache for the experts kept on the CPU
	[[nodiscard]] qint64 gpuTotal() const { return gpuWeights + gpuKv + gpuCompute + gpuMoeCache; }
	QList<PdGpuShare> gpus; // the GPUs llama-server will use, in llama.cpp's order; totals above are their sums
	QList<int> layerSplit;	// layers (output counted) per GPU, as -ts takes them

	// placement
	int nLayer = 0;
	int ngl = 0;
	int expertLayers = 0;
	int expertLayersOnGpu = 0;
	int nCpuMoe = 0;
	bool outputOnGpu = false;
	double moeCacheHit = 0; // share of CPU expert reads the expert cache serves from VRAM (estimate)

	// system RAM / commit
	qint64 cpuWeights = 0;	  // weights computed on the CPU
	qint64 lookupBytes = 0;	  // embedding tables (row lookups, CPU)
	qint64 repackCommit = 0;  // CPU weights copied into private memory by repacking
	qint64 cacheRam = 0;	  // prompt cache budget (-cram)
	qint64 overhead = 0;	  // runtime, host buffers, recurrent state
	qint64 commitNeed = 0;	  // private memory llama-server will commit
	qint64 commitAvail = 0;
	qint64 ramAvail = 0;
	qint64 residentNeed = 0;  // file-backed (mmap) bytes that want to stay in RAM
	qint64 diskOverflow = 0;  // part of residentNeed that will be re-read from disk
	qint64 weightOverflow = 0; // ...of which hot CPU weights (slow)
	qint64 tableOverflow = 0;  // ...of which sparse lookup tables (mild)
	QString diskName;

	// KV
	double kvBytesPerToken = 0;
	qint64 kvTotal = 0;

	// speed (decode, single stream)
	double tokPerSec = 0;
	double tokPerSecSpec = 0; // with speculative decoding (rough)
	QString bottleneck;
	double gpuMsPerTok = 0, ramMsPerTok = 0, diskMsPerTok = 0, tableMsPerTok = 0;

	QList<PdCheck> checks;
	[[nodiscard]] bool hasErrors() const;
};

struct PdPlannerInput {
	const PdLocalModel* model = nullptr;
	PdLaunchConfig cfg;
	const PdHardwareSnapshot* hw = nullptr;
	QString llamaExe;
	bool serverRunning = false; // our own server is up: use the pre-launch baselines below
	QList<qint64> baselineGpuUsed; // VRAM in use per GPU (hw.gpus order) before our server started
	qint64 baselineRamAvail = -1;
	qint64 baselineCommitAvail = -1;
	bool portBusy = false;
};

// What "Recommended settings" optimises for. They differ in how much VRAM the context gets and in the
// prompt batch size; the expert cache takes whatever VRAM is left.
enum class PdProfile { Fast, Balanced, LongContext };

namespace PdPlanner {

[[nodiscard]] double cacheTypeBytes(const QString& type);
[[nodiscard]] double kvBytesPerToken(const PdModelSummary& s, const QString& k, const QString& v);
[[nodiscard]] PdPlan plan(const PdPlannerInput& in);
// Fill a config with settings that suit this model on this machine. `base`
// supplies host/port/api key and other user preferences that are kept.
[[nodiscard]] PdLaunchConfig recommend(const PdLocalModel& model, const PdHardwareSnapshot& hw,
									   const PdLaunchConfig& base, QStringList* reasons = nullptr,
									   PdProfile profile = PdProfile::Balanced);
[[nodiscard]] PdProfile profileFromString(const QString& s);
[[nodiscard]] QString profileToString(PdProfile p);

} // namespace PdPlanner
