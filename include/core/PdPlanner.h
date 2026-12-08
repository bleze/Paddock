#pragma once

#include "core/PdGguf.h"
#include "core/PdHardware.h"
#include "core/PdLaunchConfig.h"

#include <QList>
#include <QString>

struct PdCheck {
	enum class Level { Ok, Info, Warn, Error };
	Level level = Level::Info;
	QString title;
	QString detail;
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
	[[nodiscard]] qint64 gpuTotal() const { return gpuWeights + gpuKv + gpuCompute; }

	// placement
	int nLayer = 0;
	int ngl = 0;
	int expertLayers = 0;
	int expertLayersOnGpu = 0;
	int nCpuMoe = 0;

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
	qint64 baselineVramUsed = -1;
	qint64 baselineRamAvail = -1;
	qint64 baselineCommitAvail = -1;
	bool portBusy = false;
};

namespace PdPlanner {

[[nodiscard]] double cacheTypeBytes(const QString& type);
[[nodiscard]] double kvBytesPerToken(const PdModelSummary& s, const QString& k, const QString& v);
[[nodiscard]] PdPlan plan(const PdPlannerInput& in);
// Fill a config with settings that suit this model on this machine. `base`
// supplies host/port/api key and other user preferences that are kept.
[[nodiscard]] PdLaunchConfig recommend(const PdLocalModel& model, const PdHardwareSnapshot& hw,
									   const PdLaunchConfig& base, QStringList* reasons = nullptr);

} // namespace PdPlanner
