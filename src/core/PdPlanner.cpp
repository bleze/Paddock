#include "core/PdPlanner.h"

#include "core/PdFormat.h"
#include "core/PdSettings.h"

#include <QFileInfo>

#include <algorithm>
#include <cmath>

using PdFormat::GiB;
using PdFormat::MiB;
using Level = PdCheck::Level;

bool PdPlan::hasErrors() const {
	return std::any_of(checks.cbegin(), checks.cend(), [](const PdCheck& c) { return c.level == Level::Error; });
}

namespace PdPlanner {

double cacheTypeBytes(const QString& t) {
	const QString s = t.toLower();
	if (s == "f32")
		return 4.0;
	if (s == "f16" || s == "bf16")
		return 2.0;
	if (s == "q8_0")
		return 34.0 / 32.0;
	if (s == "f8_e4m3")
		return 1.0;
	if (s == "q5_1")
		return 24.0 / 32.0;
	if (s == "q5_0")
		return 22.0 / 32.0;
	if (s == "q4_1")
		return 20.0 / 32.0;
	if (s == "q4_0" || s == "iq4_nl")
		return 18.0 / 32.0;
	return 2.0;
}

double kvBytesPerToken(const PdModelSummary& s, const QString& k, const QString& v) {
	return double(s.nKvLayers) * s.nHeadKv * (s.keyLength * cacheTypeBytes(k) + s.valueLength * cacheTypeBytes(v));
}

namespace {

// share of non-lookup weights the x86 CPU backend repacks into private buffers
double repackableFraction(const PdModelSummary& s) {
	const qint64 all = s.totalBytes - s.lookupBytes;
	return all > 0 ? std::clamp(double(s.repackableBytes) / double(all), 0.0, 1.0) : 0.0;
}

// how many GPUs a config uses on this PC
int gpusUsed(const PdHardwareSnapshot& hw, const PdLaunchConfig& c) {
	const QList<int> chosen = c.gpuList();
	return int(std::count_if(hw.gpus.cbegin(), hw.gpus.cend(),
							 [&](const PdGpuInfo& g) { return chosen.isEmpty() || chosen.contains(g.index); }));
}

void add(PdPlan& p, Level l, const QString& title, const QString& detail = {}) {
	p.checks.append({l, title, detail});
}

} // namespace

PdPlan plan(const PdPlannerInput& in) {
	PdPlan p;
	if (!in.model || !in.hw)
		return p;
	const PdLocalModel& m = *in.model;
	const PdModelSummary& s = m.summary;
	const PdLaunchConfig& c = in.cfg;
	const PdHardwareSnapshot& hw = *in.hw;
	p.valid = true;

	// ── VRAM budget, per GPU ─────────────────────────────────────────────────
	const QList<int> chosen = c.gpuList(); // empty = all
	for (int i = 0; i < hw.gpus.size(); ++i) {
		const PdGpuInfo& g = hw.gpus[i];
		if (!chosen.isEmpty() && !chosen.contains(g.index))
			continue;
		PdGpuShare sh;
		sh.index = g.index;
		sh.name = g.name;
		sh.bandwidthGBs = g.bandwidthGBs > 0 ? g.bandwidthGBs : 400;
		sh.total = g.vramTotal;
		sh.other = in.serverRunning && in.baselineGpuUsed.size() == hw.gpus.size() ? in.baselineGpuUsed[i] : g.vramUsed;
		sh.margin = c.autoFit ? qint64(c.fitTargetMiB) * MiB : 512 * MiB; // -fitt is a margin per GPU
		p.gpus.append(sh);
	}
	for (const auto& sh : p.gpus) {
		p.vramTotal += sh.total;
		p.vramOther += sh.other;
		p.vramMargin += sh.margin;
	}
	p.vramBudget = std::max<qint64>(0, p.vramTotal - p.vramOther - p.vramMargin);

	// ── KV cache + compute ───────────────────────────────────────────────────
	p.kvBytesPerToken = kvBytesPerToken(s, c.cacheK, c.cacheV);
	p.kvTotal = qint64(p.kvBytesPerToken * c.ctx) + s.ssmStateBytes * std::max(1, c.parallel);
	const bool useMtp = c.specType == "draft-mtp";
	qint64 draftExtra = 0;
	if (useMtp) {
		// each MTP layer keeps its own KV over the full context; the draft cache types
		// (-ctkd/-ctvd) default to f16 whatever the main cache uses. A separate -md head
		// is approximated with the main model's head geometry.
		const double draftKvPerTok = double(std::max(1, s.nextnLayers)) * double(s.nHeadKv) *
									 (s.keyLength + s.valueLength) * cacheTypeBytes(QStringLiteral("f16"));
		draftExtra = qint64(draftKvPerTok * c.ctx) + 200 * MiB;
	}
	// vision projector and a separate draft head also live in VRAM
	qint64 extrasVram = 0;
	if (!c.mmprojPath.isEmpty())
		// weights + image encoder buffers, which grow with the most tokens an image may take (Qwen3-VL, RTX 4080
		// SUPER: ~245 MiB at llama.cpp's default 2116, ~455 MiB at 4096 with high-detail images)
		extrasVram += QFileInfo(c.mmprojPath).size() + (c.visionHighDetail ? 512 : 256) * MiB;
	if (c.specType != QLatin1String("none") && !c.draftModel.isEmpty())
		extrasVram += QFileInfo(c.draftModel).size();
	// every GPU has its own compute buffer; the logits go with the output layer, the vision projector and a
	// separate draft head to the first GPU, the MTP layer's cache to the last
	// the -ub size moves both: the attention mask is ctx x ubatch f16 values, once for the model and once
	// for the MTP draft context (2 KiB per context token at -ub 512, 8 KiB at 2048), and the output buffer
	// holds one row of logits per token of a micro-batch (~1 MB per token with a 250k vocabulary)
	const qint64 ubatch = c.ubatch > 0 ? c.ubatch : 512;
	const int nDev = int(p.gpus.size());
	QVector<qint64> fixedDev(nDev, 0);
	// plus ~6 KiB per context token that llama-server measurably takes on top (CUDA memory pool, draft
	// context; 128k: +0.65 GB, 256k: +1.65 GB over the rest of this model on an RTX 4080 SUPER)
	for (int d = 0; d < nDev; ++d)
		fixedDev[d] = 350 * MiB + qint64(c.ctx) * (ubatch * 4 + 6 * PdFormat::KiB);
	if (nDev > 0) {
		fixedDev[0] += extrasVram;
		fixedDev[nDev - 1] += draftExtra;
	}
	const qint64 logits = s.nVocab > 0 ? ubatch * s.nVocab * 4 : 300 * MiB * ubatch / 512;

	// ── weight placement (mimics -fit / -ngl / --n-cpu-moe / -ts) ───────────
	const int nBlocks = int(s.layerBytes.size());
	p.nLayer = s.nLayer;
	const bool haveGpu = nDev > 0 && p.vramTotal > 0;
	auto layerDense = [&](int i) { return s.layerBytes[i] - s.layerExpertBytes[i]; };
	const qint64 kvPerLayer = nBlocks > 0 ? p.kvTotal / nBlocks : 0;
	// the GPU of each layer (-1 = CPU) and of the output layer; the experts of layers before firstExpert
	// stay on the CPU (--n-cpu-moe)
	QVector<int> devOf(nBlocks, -1);
	int outDev = -1;
	int firstExpert = nBlocks;

	// llama.cpp hands out consecutive layers, first GPU first. Filling each GPU before moving on is the
	// tightest packing that keeps that order, so if this fails nothing in that order fits.
	auto fill = [&](int start, int k) -> bool {
		QVector<qint64> left(nDev);
		for (int d = 0; d < nDev; ++d)
			left[d] = p.gpus[d].budget() - fixedDev[d];
		QVector<int> dev(nBlocks, -1);
		int d = 0;
		auto place = [&](qint64 need) {
			while (d < nDev && need > left[d])
				++d;
			if (d >= nDev)
				return -1;
			left[d] -= need;
			return d;
		};
		for (int i = start; i < nBlocks; ++i)
			if ((dev[i] = place(layerDense(i) + kvPerLayer + (i >= k ? s.layerExpertBytes[i] : 0))) < 0)
				return false;
		const int o = place(s.outputBytes + logits);
		if (o < 0)
			return false;
		devOf = dev;
		outDev = o;
		firstExpert = k;
		return true;
	};

	if (haveGpu && c.autoFit) {
		// everything; else every layer with the experts of the first k layers in RAM; else whole layers
		// from the end
		bool ok = fill(0, 0);
		for (int k = 1; k <= nBlocks && !ok; ++k)
			ok = s.layerExpertBytes[k - 1] > 0 && fill(0, k);
		for (int start = 1; start <= nBlocks && !ok; ++start)
			ok = fill(start, start);
	} else if (haveGpu) {
		// -ngl counts the output layer as the last one; -ts (or, without it, the free VRAM per GPU) gives
		// each GPU its share of these positions, the way llama.cpp's loader does
		const int act = c.ngl < 0 ? nBlocks + 1 : std::min(c.ngl, nBlocks + 1);
		const int start = nBlocks + 1 - act;
		firstExpert = std::max(start, c.nCpuMoe);
		const QList<double> ts = c.tensorSplitList();
		QVector<float> splits(nDev, 0.0f);
		float sum = 0;
		for (int d = 0; d < nDev; ++d) {
			const double share = !ts.isEmpty() ? (d < ts.size() ? ts[d] : 0.0)
											   : double(std::max<qint64>(0, p.gpus[d].total - p.gpus[d].other));
			sum += float(share);
			splits[d] = sum;
		}
		for (int d = 0; d < nDev; ++d)
			splits[d] = sum > 0 ? splits[d] / sum : float(d + 1) / float(nDev);
		for (int pos = 0; pos < act; ++pos) {
			const auto it = std::upper_bound(splits.cbegin(), splits.cend(), float(pos) / float(act));
			const int d = std::min(int(it - splits.cbegin()), nDev - 1);
			if (start + pos < nBlocks)
				devOf[start + pos] = d;
			else
				outDev = d;
		}
	}

	QVector<bool> denseOnGpu(nBlocks, false), expertsOnGpu(nBlocks, false);
	for (int i = 0; i < nBlocks; ++i) {
		denseOnGpu[i] = devOf[i] >= 0;
		expertsOnGpu[i] = denseOnGpu[i] && i >= firstExpert;
	}
	p.outputOnGpu = outDev >= 0;
	const double activeFrac = s.isMoe() && s.nExpert > 0 ? double(s.nExpertUsed) / s.nExpert : 1.0;
	QVector<double> activeOnDev(nDev, 0.0); // bytes each GPU reads per token
	for (int d = 0; d < nDev; ++d)
		p.gpus[d].compute = fixedDev[d];
	for (int i = 0; i < nBlocks; ++i) {
		if (devOf[i] < 0)
			continue;
		PdGpuShare& sh = p.gpus[devOf[i]];
		const qint64 experts = expertsOnGpu[i] ? s.layerExpertBytes[i] : 0;
		sh.weights += layerDense(i) + experts;
		sh.kv += kvPerLayer;
		if (sh.firstLayer < 0)
			sh.firstLayer = i;
		++sh.layers;
		activeOnDev[devOf[i]] += double(layerDense(i)) + double(experts) * activeFrac;
	}
	if (outDev >= 0) {
		p.gpus[outDev].weights += s.outputBytes;
		p.gpus[outDev].compute += logits;
		p.gpus[outDev].output = true;
		activeOnDev[outDev] += double(s.outputBytes);
	}
	// --moe-cache-mib is split among the GPUs like the layers
	const bool moeCache = haveGpu && !c.autoFit && c.moeCacheMiB > 0 && s.expertBytes > 0;
	if (moeCache) {
		int positions = 0;
		for (const auto& sh : p.gpus)
			positions += sh.layers + (sh.output ? 1 : 0);
		for (auto& sh : p.gpus)
			if (positions > 0)
				sh.moeCache = qint64(c.moeCacheMiB) * MiB * (sh.layers + (sh.output ? 1 : 0)) / positions;
	}
	for (const auto& sh : p.gpus) {
		p.layerSplit << sh.layers + (sh.output ? 1 : 0);
		p.gpuWeights += sh.weights;
		p.gpuKv += sh.kv;
		p.gpuCompute += sh.compute;
		p.gpuMoeCache += sh.moeCache;
	}

	qint64 cpuDense = 0, cpuExperts = 0;
	for (int i = 0; i < nBlocks; ++i) {
		if (!denseOnGpu[i])
			cpuDense += layerDense(i);
		if (!expertsOnGpu[i])
			cpuExperts += s.layerExpertBytes[i];
		if (denseOnGpu[i])
			++p.ngl;
		if (s.layerExpertBytes[i] > 0) {
			++p.expertLayers;
			if (expertsOnGpu[i])
				++p.expertLayersOnGpu;
		}
	}
	if (!p.outputOnGpu)
		cpuDense += s.outputBytes;
	// --n-cpu-moe N keeps the experts of the first N layers *by index* on the CPU, so it is
	// the index of the last CPU expert layer + 1 (more than the count when leading layers are dense)
	p.nCpuMoe = 0;
	for (int i = 0; i < nBlocks; ++i)
		if (s.layerExpertBytes[i] > 0 && !expertsOnGpu[i])
			p.nCpuMoe = i + 1;
	p.cpuWeights = cpuDense + cpuExperts;
	p.lookupBytes = s.lookupBytes;

	// ── system RAM and commit ────────────────────────────────────────────────
	p.ramAvail = in.serverRunning && in.baselineRamAvail >= 0 ? in.baselineRamAvail : hw.mem.availPhys;
	p.commitAvail = in.serverRunning && in.baselineCommitAvail >= 0 ? in.baselineCommitAvail : hw.mem.commitAvail;
	const bool loadAll = c.loadMode == "none" || c.loadMode == "mlock" || c.loadMode == "mmap+mlock";
	p.repackCommit = c.repack ? qint64(p.cpuWeights * repackableFraction(s)) : 0;
	if (loadAll)
		p.repackCommit = p.cpuWeights + p.lookupBytes; // read into private memory
	p.cacheRam = c.cacheRamMiB == -2 ? 8192 * MiB : c.cacheRamMiB == -1 ? 16 * GiB : qint64(c.cacheRamMiB) * MiB;
	// the KV cache lives in system RAM when no layer is on the GPU
	p.overhead = GiB + std::max<qint64>(0, p.kvTotal - p.gpuKv) + s.ssmStateBytes * std::max(1, c.parallel);
	p.commitNeed = p.repackCommit + p.cacheRam + p.overhead;

	// RAM left for the file cache: the hot CPU weights get it first (touched every
	// token), the lookup tables get what remains (a few rows per token)
	const qint64 weightResident = loadAll ? 0 : p.cpuWeights - p.repackCommit;
	p.residentNeed = weightResident + (loadAll ? 0 : p.lookupBytes);
	const qint64 ramForCache = std::max<qint64>(0, p.ramAvail - p.commitNeed - qint64(1.5 * GiB));
	// repacked weights are private memory: what doesn't fit in RAM goes to the page file and is read back
	// for every token, just like file-backed weights that don't fit
	const qint64 privateOverflow =
		std::clamp<qint64>(p.commitNeed + qint64(1.5 * GiB) - p.ramAvail, 0, p.repackCommit);
	p.weightOverflow = std::max<qint64>(0, weightResident - ramForCache) + privateOverflow;
	const qint64 tableCache = std::max<qint64>(0, ramForCache - weightResident);
	p.tableOverflow = loadAll ? 0 : std::max<qint64>(0, p.lookupBytes - tableCache);
	p.diskOverflow = p.weightOverflow + p.tableOverflow;
	const PdDiskInfo* disk = hw.diskForPath(m.id);
	p.diskName = disk ? QStringLiteral("%1 (%2 %3)").arg(disk->name, disk->bus, disk->media) : QString();

	// ── speed estimate (memory-bandwidth bound decode) ───────────────────────
	// The expert cache keeps the most used CPU experts in VRAM. Routing is skewed, so it serves more reads
	// than its share of the bytes: an 8 GiB cache for 20 GiB of experts served about 57% (Qwen4 35B-A3B
	// on an RTX 4080 SUPER, 51 → 75 tok/s), i.e. hit ≈ share^0.6.
	if (moeCache && cpuExperts > 0)
		p.moeCacheHit = std::pow(std::min(1.0, double(p.gpuMoeCache) / double(cpuExperts)), 0.6);
	const double cachedBytes = cpuExperts * activeFrac * p.moeCacheHit;
	if (cachedBytes > 0)
		for (int d = 0; d < nDev; ++d)
			activeOnDev[d] += cachedBytes * double(p.gpus[d].moeCache) / double(p.gpuMoeCache);
	const double cpuBytes = cpuDense + cpuExperts * activeFrac - cachedBytes;
	const double missFrac =
		p.cpuWeights > 0 ? std::min(1.0, double(p.weightOverflow) / double(p.cpuWeights)) : 0.0;
	const double diskBytes = cpuBytes * missFrac;
	// table lookups that miss the cache: a few dozen small random reads per token
	const bool hdd = disk && disk->media == "HDD";
	const double tableMissFrac = p.lookupBytes > 0 ? double(p.tableOverflow) / double(p.lookupBytes) : 0.0;
	p.tableMsPerTok = tableMissFrac * (hdd ? 300.0 : 2.5);
	const double ramBw = hw.ramBandwidthGBs();
	const double diskBw = disk ? disk->readGBs() : 0.5;
	// the GPUs work one after another, each at its own memory speed; a small hand-over between them
	int busyGpus = 0;
	for (int d = 0; d < nDev; ++d)
		if (activeOnDev[d] > 0) {
			p.gpuMsPerTok += activeOnDev[d] / (p.gpus[d].bandwidthGBs * 0.65e9) * 1000.0;
			++busyGpus;
		}
	p.gpuMsPerTok += 0.25 * std::max(0, busyGpus - 1);
	p.ramMsPerTok = (cpuBytes - diskBytes) / (ramBw * 0.6e9) * 1000.0;
	p.diskMsPerTok = diskBytes / (diskBw * 0.5e9) * 1000.0;
	const double ms = p.gpuMsPerTok + p.ramMsPerTok + p.diskMsPerTok + p.tableMsPerTok + 1.5; // + fixed overhead
	p.tokPerSec = ms > 0 ? 1000.0 / ms : 0;
	if (c.specType == "draft-mtp" && (s.nextnLayers > 0 || !c.draftModel.isEmpty()))
		p.tokPerSecSpec = p.tokPerSec * (c.specNMax >= 2 ? 1.45 : 1.3);
	if (p.diskMsPerTok + p.tableMsPerTok >= std::max(p.ramMsPerTok, p.gpuMsPerTok))
		p.bottleneck = QStringLiteral("disk reads");
	else if (p.ramMsPerTok >= p.gpuMsPerTok)
		p.bottleneck = QStringLiteral("system RAM bandwidth (CPU experts)");
	else
		p.bottleneck = QStringLiteral("GPU memory bandwidth");

	// ── checks ───────────────────────────────────────────────────────────────
	if (in.llamaExe.isEmpty() || !QFileInfo::exists(in.llamaExe))
		add(p, Level::Error, QStringLiteral("llama-server.exe not found"),
			QStringLiteral("Set the llama.cpp folder under Settings."));
	if (m.missingParts > 0)
		add(p, Level::Error, QStringLiteral("Model is incomplete"),
			QStringLiteral("%1 of %2 shards are missing. Download the rest, or pick a table file with --ple.")
				.arg(m.missingParts)
				.arg(m.splitCount));
	if (in.portBusy && !in.serverRunning)
		add(p, Level::Error, QStringLiteral("Port %1 is already in use").arg(c.port),
			QStringLiteral("Another server (maybe an earlier llama-server) is listening there. Stop it or pick "
						   "another port."));
	if (useMtp && s.nextnLayers == 0 && c.draftModel.isEmpty())
		add(p, Level::Error, QStringLiteral("draft-mtp needs MTP layers"),
			QStringLiteral("This model has no built-in MTP head. Choose a draft model or turn speculative "
						   "decoding off."));

	const qint64 commitSlack = p.commitAvail - p.commitNeed;
	if (commitSlack < qint64(1.0 * GiB)) {
		add(p, Level::Error, QStringLiteral("Windows will run out of memory"),
			QStringLiteral("llama-server is expected to commit about %1 (repacked CPU weights %2, prompt cache "
						   "%3, runtime %4) but only %5 of RAM + page file is free. This is what crashes "
						   "llama-server or freezes the PC. Fix: enable a page file, turn off weight repacking, "
						   "or lower the prompt cache.")
				.arg(PdFormat::bytes(p.commitNeed), PdFormat::bytes(p.repackCommit), PdFormat::bytes(p.cacheRam),
					 PdFormat::bytes(p.overhead), PdFormat::bytes(p.commitAvail)));
	} else if (commitSlack < qint64(4 * GiB)) {
		add(p, Level::Warn, QStringLiteral("Memory headroom is thin"),
			QStringLiteral("Only %1 of commit headroom remains after the start. Opening a browser or IDE could "
						   "push Windows over the limit.")
				.arg(PdFormat::bytes(commitSlack)));
	}
	if (const auto pf = hw.pageFileAdvice(); pf.level != PdPageFileAdvice::Level::Ok)
		add(p, pf.level == PdPageFileAdvice::Level::Risk || commitSlack < 8 * GiB ? Level::Warn : Level::Info,
			pf.level == PdPageFileAdvice::Level::Risk		 ? QStringLiteral("No page file")
			: hw.pageFile.configuredBytes > hw.pageFile.effectiveBytes * 2 ? QStringLiteral("Reboot to activate the page file")
																		   : QStringLiteral("Page file too small"),
			pf.headline + QLatin1Char(' ') + pf.steps +
				(pf.steps.startsWith(QLatin1String("Reboot")) ? QString()
															  : QStringLiteral(" (System page → Open virtual memory settings)")));

	if (p.weightOverflow > 0) {
		add(p, hdd ? Level::Error : Level::Warn,
			QStringLiteral("%1 of weights will stream from disk").arg(PdFormat::bytes(p.weightOverflow)),
			QStringLiteral("The CPU-side weights (%1) don't fit in the RAM that is free: there is room for %2. The "
						   "rest is re-read from %3 for every token, so the drive sets the speed. Close programs, use a smaller "
						   "quant, or put more experts on the GPU.")
				.arg(PdFormat::bytes(p.cpuWeights), PdFormat::bytes(p.cpuWeights - p.weightOverflow),
					 p.diskName.isEmpty() ? QStringLiteral("disk") : p.diskName));
	}
	if (p.tableOverflow > 0) {
		add(p, hdd ? Level::Warn : Level::Info,
			QStringLiteral("Lookup table only partly cached in RAM"),
			QStringLiteral("About %1 of the %2 lookup table fits in free RAM next to the weights; the rest is "
						   "read from %3 a few rows at a time (≈ +%4 ms per token). A smaller table quant "
						   "reads less from disk; the Hugging Face page shows what each table size costs on this PC.")
				.arg(PdFormat::bytes(p.lookupBytes - p.tableOverflow), PdFormat::bytes(p.lookupBytes),
					 p.diskName.isEmpty() ? QStringLiteral("disk") : p.diskName)
				.arg(p.tableMsPerTok, 0, 'f', 1));
	}
	if (c.cacheRamMiB == -1)
		add(p, Level::Warn, QStringLiteral("Prompt cache has no limit"),
			QStringLiteral("With an unlimited prompt cache llama-server's memory keeps growing as conversations "
						   "are cached; the plan assumes %1. Pick a fixed size to keep it in check.")
				.arg(PdFormat::bytes(p.cacheRam)));
	if (s.perLayerTableBytes > 0 && c.lookupOnCpu && c.autoFit && haveGpu)
		add(p, Level::Warn, QStringLiteral("Lookup table not pinned with automatic placement"),
			QStringLiteral("llama.cpp's -fit can't be combined with -ot, so the table is not pinned to RAM and -fit "
						   "may fill VRAM with it. Choose manual placement, or press “Recommended settings”, which "
						   "works out the layer split itself."));
	if (s.perLayerTableBytes > 0 && !c.lookupOnCpu)
		add(p, Level::Warn, QStringLiteral("Per-layer embedding table not pinned to CPU"),
			QStringLiteral("This model has a %1 lookup table. Enable \"Keep lookup table on CPU\" "
						   "(-ot per_layer_token_embd=CPU) so it is not counted against VRAM.")
				.arg(PdFormat::bytes(s.perLayerTableBytes)));
	if (haveGpu && p.vramBudget <= 0)
		add(p, Level::Warn, QStringLiteral("No free VRAM"),
			QStringLiteral("Other programs use %1 of %2 VRAM. Close games/browsers or lower the fit margin.")
				.arg(PdFormat::bytes(p.vramOther), PdFormat::bytes(p.vramTotal)));
	else if (haveGpu && p.vramOther > qint64(2.5 * GiB) && !in.serverRunning)
		add(p, Level::Info, QStringLiteral("Other programs use %1 VRAM").arg(PdFormat::bytes(p.vramOther)),
			QStringLiteral("Browsers, games and the desktop share the GPU. Closing them leaves more room for "
						   "the model."));
	if (s.ctxTrain > 0 && c.ctx > s.ctxTrain)
		add(p, Level::Warn, QStringLiteral("Context exceeds training length"),
			QStringLiteral("The model was trained for %1 tokens.").arg(PdFormat::contextTokens(int(s.ctxTrain))));
	if (!c.autoFit && haveGpu)
		for (const auto& sh : p.gpus)
			if (sh.used() > sh.total - sh.other)
				add(p, Level::Error,
					nDev > 1 ? QStringLiteral("Manual placement does not fit on the %1").arg(PdHardware::shortGpuName(sh.name))
							 : QStringLiteral("Manual placement does not fit in VRAM"),
					QStringLiteral("Needs ~%1 but only %2 is free. %3Lower -ngl, raise --n-cpu-moe%4, or use auto fit.")
						.arg(PdFormat::bytes(sh.used()), PdFormat::bytes(sh.total - sh.other),
							 moeCache ? QStringLiteral("Make the expert cache smaller. ") : QString(),
							 nDev > 1 ? QStringLiteral(", move layers to another GPU (-ts)") : QString()));
	if (!chosen.isEmpty() && nDev < chosen.size())
		add(p, Level::Warn, QStringLiteral("A chosen GPU is missing"),
			QStringLiteral("The settings use GPU %1, but this PC has %2. Pick the GPUs again under GPU placement.")
				.arg(c.gpus)
				.arg(hw.gpus.size() == 1 ? QStringLiteral("one GPU") : QStringLiteral("%1 GPUs").arg(hw.gpus.size())));
	if (nDev > 1) {
		QStringList parts;
		for (const auto& sh : p.gpus) {
			if (sh.layers == 0 && !sh.output) {
				parts << QStringLiteral("%1: nothing").arg(PdHardware::shortGpuName(sh.name));
				continue;
			}
			QString what = sh.layers == 0 ? QString()
						   : sh.layers == 1
							   ? QStringLiteral("layer %1").arg(sh.firstLayer)
							   : QStringLiteral("layers %1–%2").arg(sh.firstLayer).arg(sh.firstLayer + sh.layers - 1);
			if (sh.output)
				what += what.isEmpty() ? QStringLiteral("output layer") : QStringLiteral(" + output");
			parts << QStringLiteral("%1: %2 (%3)").arg(PdHardware::shortGpuName(sh.name), what, PdFormat::bytes(sh.used()));
		}
		if (!c.autoFit && c.tensorSplit.trimmed().isEmpty() && c.nCpuMoe > 0 && !moeCache)
			add(p, Level::Warn, QStringLiteral("Layers split by free VRAM"),
				QStringLiteral("Without a layer split (-ts) llama.cpp gives each GPU layers in proportion to its free "
							   "VRAM. The experts kept in RAM all belong to the first layers, so the first GPU gets "
							   "little and the last one too much. “Recommended settings” works out layers per GPU."));
		add(p, Level::Info, QStringLiteral("Split over %1 GPUs").arg(nDev),
			parts.join(QStringLiteral(" · ")) +
				QStringLiteral(". A token passes through the GPUs one after another, so each adds its own read "
							   "time; a slower card costs more per GB it holds."));
	}
	if (c.threads > hw.cpu.physicalCores && hw.cpu.physicalCores > 0)
		add(p, Level::Info, QStringLiteral("More threads than physical cores"),
			QStringLiteral("Token generation is memory-bound; SMT threads rarely help and can slow it down. "
						   "This CPU has %1 physical cores.")
				.arg(hw.cpu.physicalCores));
	if (c.parallel != 1)
		add(p, Level::Info, QStringLiteral("Several parallel slots"),
			QStringLiteral("Slots share the context window and each keeps a prompt cache. For a single user, "
						   "-np 1 gives each request the full context."));
	if (!c.apiKey.isEmpty() && c.host == "0.0.0.0")
		add(p, Level::Info, QStringLiteral("Server is reachable from the network"),
			QStringLiteral("Host 0.0.0.0 listens on all interfaces; keep the API key secret."));
	else if (c.apiKey.isEmpty() && c.host != "127.0.0.1" && c.host != "localhost")
		add(p, Level::Warn, QStringLiteral("No API key on a network-facing server"),
			QStringLiteral("Anyone on the network can use this server. Set an API key or bind to 127.0.0.1."));

	if (c.webAccess && c.apiKey.isEmpty() && c.host != "127.0.0.1" && c.host != "localhost")
		add(p, Level::Error, QStringLiteral("Web access needs an API key here"),
			QStringLiteral("llama-server refuses MCP tools on a network-facing address without an API key. "
						   "Set one or bind to 127.0.0.1."));
	if (!p.hasErrors()) {
		QString where = QStringLiteral("%1 in VRAM").arg(PdFormat::bytes(p.gpuTotal()));
		if (p.cpuWeights + p.lookupBytes > 0)
			where += QStringLiteral(", %1 in RAM").arg(PdFormat::bytes(p.cpuWeights + p.lookupBytes));
		add(p, Level::Ok, QStringLiteral("Ready to start"), where);
	}
	return p;
}

PdProfile profileFromString(const QString& s) {
	if (s == QLatin1String("fast"))
		return PdProfile::Fast;
	if (s == QLatin1String("long"))
		return PdProfile::LongContext;
	return PdProfile::Balanced;
}

QString profileToString(PdProfile p) {
	switch (p) {
	case PdProfile::Fast:
		return QStringLiteral("fast");
	case PdProfile::LongContext:
		return QStringLiteral("long");
	default:
		return QStringLiteral("balanced");
	}
}

PdLaunchConfig recommend(const PdLocalModel& model, const PdHardwareSnapshot& hw, const PdLaunchConfig& base,
						 QStringList* reasons, PdProfile profile) {
	const PdModelSummary& s = model.summary;
	PdLaunchConfig c = base;
	auto why = [&](const QString& r) {
		if (reasons)
			reasons->append(r);
	};

	c.modelPath = model.id;
	c.pleFiles = model.sidecarFiles;
	c.jinja = s.hasChatTemplate || c.jinja;
	c.flashAttn = QStringLiteral("on");
	c.parallel = 1;
	c.autoFit = true;
	c.moeCacheMiB = 0;
	c.loadMode = QStringLiteral("auto");

	// threads
	const int phys = std::max(1, hw.cpu.physicalCores);
	c.threads = phys >= 6 ? phys - 1 : phys;
	c.threadsBatch = phys;
	why(QStringLiteral("Threads %1 / batch %2: %3 physical cores; one is left for the OS and the GPU feeder "
					   "thread. SMT threads don't speed up memory-bound generation.")
			.arg(c.threads)
			.arg(c.threadsBatch)
			.arg(phys));

	// VRAM margin: a GPU that also drives the desktop needs breathing room
	qint64 used = 0;
	for (const auto& g : hw.gpus)
		used += g.vramUsed;
	c.fitTargetMiB = used > 300 * MiB ? 2048 : 1024;
	if (!hw.gpus.isEmpty())
		why(QStringLiteral("Fit margin %1 MiB: keeps VRAM free for the desktop and browser so the driver never "
						   "spills into system RAM.")
				.arg(c.fitTargetMiB));

	// lookup tables / engram
	c.lookupOnCpu = s.perLayerTableBytes > 0;
	if (c.lookupOnCpu)
		why(QStringLiteral("Lookup table (%1) pinned to system RAM: it is read a few rows at a time, so VRAM "
						   "is better spent on experts.")
				.arg(PdFormat::bytes(s.perLayerTableBytes)));

	// speculative decoding: a separate MTP head file (often a newer head than the built-in one), else built-in
	c.draftModel.clear();
	if (PdSettings::useMtpFile() && !model.draftFiles.isEmpty()) {
		c.specType = QStringLiteral("draft-mtp");
		c.specNMax = 2;
		c.draftModel = model.draftFiles.first();
		why(QStringLiteral("Speculative decoding with the MTP head file %1 (draft 2 tokens, %2 VRAM). Separate "
						   "head files are often a newer version than the one built into the model.")
				.arg(QFileInfo(c.draftModel).fileName(), PdFormat::bytes(QFileInfo(c.draftModel).size())));
	} else if (s.nextnLayers > 0) {
		c.specType = QStringLiteral("draft-mtp");
		c.specNMax = 2;
		why(QStringLiteral("Speculative decoding with the built-in MTP head (draft 2 tokens)."));
	} else if (c.specType == "draft-mtp") {
		c.specType = QStringLiteral("none");
	}

	// vision
	c.mmprojPath.clear();
	if (!model.projectorFiles.isEmpty()) {
		if (PdSettings::useVision()) {
			c.mmprojPath = model.projectorFiles.first();
			why(QStringLiteral("Vision on with %1 (%2 VRAM): the model can read images.")
					.arg(QFileInfo(c.mmprojPath).fileName(), PdFormat::bytes(QFileInfo(c.mmprojPath).size())));
			if (c.visionHighDetail)
				why(QStringLiteral("High-detail images on: the image encoder takes ~256 MiB more VRAM."));
		} else {
			why(QStringLiteral("Vision projector found but off (Settings → Models): saves ~%1 VRAM for experts.")
					.arg(PdFormat::bytes(QFileInfo(model.projectorFiles.first()).size())));
		}
	}

	// sampling from the model card
	if (s.hasSampling) {
		c.setSampling = true;
		c.temp = s.temp;
		c.topP = s.topP;
		c.topK = s.topK;
		c.minP = s.minP;
		why(QStringLiteral("Sampling from the model's metadata: temp %1, top-p %2, top-k %3, min-p %4.")
				.arg(s.temp)
				.arg(s.topP, 0, 'g', 3)
				.arg(s.topK)
				.arg(s.minP));
	}

	// context: biggest standard size whose KV cache stays within the profile's slice of VRAM. The KV cache is
	// reserved for the whole window at start, and with an MoE model every GB it takes is a GB fewer of
	// experts on the GPU: on a 16 GB card Qwen4 35B-A3B writes ~82 tok/s at 128k, ~71 at 256k, ~42 at 512k.
	// q8_0 halves the KV cache of f16 at the same speed.
	c.profile = profileToString(profile);
	c.cacheK = c.cacheV = QStringLiteral("q8_0");
	const double kvTok = kvBytesPerToken(s, c.cacheK, c.cacheV);
	const qint64 vram = hw.vramTotal();
	const double kvShare = profile == PdProfile::Fast ? 0.06 : profile == PdProfile::LongContext ? 0.35 : 0.12;
	const qint64 kvMax = profile == PdProfile::Fast ? 2 * GiB : profile == PdProfile::LongContext ? 12 * GiB : 4 * GiB;
	const qint64 kvCap = vram > 0 ? std::min<qint64>(qint64(vram * kvShare), kvMax) : kvMax / 2;
	int ctx = 8192;
	for (int cand : {8192, 16384, 32768, 65536, 131072, 262144, 524288, 1048576}) {
		if (s.ctxTrain > 0 && cand > s.ctxTrain)
			break;
		if (kvTok * cand <= kvCap)
			ctx = cand;
	}
	if (s.ctxTrain > 0 && s.ctxTrain < ctx)
		ctx = int(s.ctxTrain);
	c.ctx = ctx;
	why(QStringLiteral("%1: context %2 with q8_0 KV cache ≈ %3 (%4 per 1k tokens; %5 of %6 layers use attention).")
			.arg(profile == PdProfile::Fast			? QStringLiteral("Fast")
				 : profile == PdProfile::LongContext ? QStringLiteral("Long context")
													 : QStringLiteral("Balanced"),
				 PdFormat::contextTokens(ctx), PdFormat::bytes(kvTok * ctx), PdFormat::bytes(kvTok * 1024))
			.arg(s.nKvLayers)
			.arg(s.nLayer));

	// prompt batch: a bigger micro-batch reads each expert once for more prompt tokens, which matters most
	// when experts sit in RAM (measured 477 → 764 tok/s at -ub 1024, 1193 at 2048). It costs VRAM for the
	// logits and the attention mask, which comes out of the expert cache: at 256k, -ub 2048 wrote 42 tok/s
	// against 61 with 1024, so 1024 it is, when its cost is a small part of VRAM.
	c.batch = 0;
	c.ubatch = 0;
	const double ubCost = 512.0 * (double(std::max<qint64>(s.nVocab, 32000)) + ctx) * 4;
	if (vram > 0 && ubCost <= 0.10 * double(vram)) {
		c.ubatch = 1024;
		why(QStringLiteral("Prompt batch -ub 1024: reads the weights once per 1024 prompt tokens instead of 512, "
						   "so prompts go through ~1.6× faster, for ~%1 more VRAM.")
				.arg(PdFormat::bytes(ubCost)));
	}

	PdPlannerInput in;
	in.model = &model;
	in.hw = &hw;
	in.llamaExe = QStringLiteral("x"); // not relevant for sizing
	const int nBlocks = int(s.layerBytes.size());

	// expert cache: when the experts don't all fit in VRAM, keep every expert in RAM and give the VRAM that
	// is left to --moe-cache-mib, which holds the most used experts of *all* layers. That beat pinning the
	// experts of a fixed set of layers by ~45% (Qwen4 35B-A3B, 16 GB: 51 → 75 tok/s); beyond ~40% of the
	// expert bytes a bigger cache barely helps.
	// It only pays while all experts fit in RAM, because the cache holds copies. Short of RAM the CPU waits
	// for the SSD: Qwen4 35B-A3B at 256k with ~18 GB free wrote ~11 tok/s and read 25 GB from disk per 200
	// tokens, against ~60 at 64k with 13 layers of experts moved to the GPU. Then pin the experts instead.
	bool cacheMode = false;
	if (vram > 0 && s.isMoe() && s.expertBytes > 0) {
		in.cfg = c;
		in.cfg.autoFit = true;
		PdPlan p = plan(in);
		auto fitsWhole = [&] { return p.expertLayersOnGpu == p.expertLayers && p.ngl == nBlocks && p.outputOnGpu; };
		bool allFit = fitsWhole();
		if (!allFit && c.fitTargetMiB > 1024) {
			// a whole model in VRAM is worth a thinner margin: gpt-oss-20b wrote 161 tok/s against ~50 with
			// its experts in RAM behind a 4.75 GiB cache (RTX 4080 SUPER)
			const int margin = c.fitTargetMiB;
			c.fitTargetMiB = in.cfg.fitTargetMiB = 1024;
			p = plan(in);
			allFit = fitsWhole();
			if (allFit)
				why(QStringLiteral("Fit margin lowered to 1024 MiB: that way the whole model fits on the GPU, which is "
								   "several times faster than leaving experts in RAM."));
			else
				c.fitTargetMiB = margin;
		}
		if (!allFit) {
			// weights that don't fit in RAM, with the prompt cache off (the last resort below)
			auto overflow = [&](PdLaunchConfig cfg) {
				cfg.cacheRamMiB = 0;
				in.cfg = cfg;
				return plan(in).weightOverflow;
			};
			PdLaunchConfig t = c;
			t.autoFit = false;
			t.ngl = -1;
			t.tensorSplit.clear(); // by free VRAM: the layers are small and the cache follows them
			t.moeCacheMiB = 0;
			t.nCpuMoe = 0;
			for (int i = 0; i < nBlocks; ++i)
				if (s.layerExpertBytes[i] > 0)
					t.nCpuMoe = i + 1;
			in.cfg = t;
			p = plan(in);
			// the cache is split like the layers, so the GPU with the least room per layer sets its size;
			// keep the same margin -fit would
			int positions = 0;
			for (const auto& sh : p.gpus)
				positions += sh.layers + (sh.output ? 1 : 0);
			double room = positions > 0 ? 1e18 : 0;
			for (const auto& sh : p.gpus) {
				const int pos = sh.layers + (sh.output ? 1 : 0);
				const double free = double(sh.total - sh.other - qint64(c.fitTargetMiB) * MiB - sh.used());
				if (pos > 0)
					room = std::min(room, free * positions / pos);
			}
			const qint64 cacheMiB = std::min<qint64>(qint64(room / MiB) / 256 * 256, s.expertBytes / MiB);
			const qint64 cacheOverflow = cacheMiB >= 1024 ? overflow(t) : 0;
			if (cacheOverflow > 0 && overflow(c) < cacheOverflow) {
				why(QStringLiteral("No expert cache: it needs all %1 of experts in RAM and %2 of the weights would not "
								   "fit, so they would be re-read from disk for every token. The experts of as many "
								   "layers as fit go to the GPU instead; a shorter context makes room for more.")
						.arg(PdFormat::bytes(s.expertBytes), PdFormat::bytes(cacheOverflow)));
			} else if (cacheMiB >= 1024) {
				c = t;
				c.moeCacheMiB = int(cacheMiB);
				cacheMode = true;
				why(QStringLiteral("Expert cache %1 (--moe-cache-mib): all %2 of experts stay in RAM and the VRAM "
								   "left after the layers, KV cache and %3 MiB margin keeps the most used ones on "
								   "the GPU. Faster than pinning the experts of fixed layers.")
						.arg(PdFormat::bytes(double(cacheMiB) * MiB), PdFormat::bytes(s.expertBytes))
						.arg(c.fitTargetMiB));
			}
		}
	}

	// memory safety: shrink private memory until the commit fits with headroom
	c.repack = true;
	c.cacheRamMiB = -2;
	struct Fit {
		qint64 slack;
		qint64 overflow;
	};
	auto check = [&] {
		in.cfg = c;
		const PdPlan p = plan(in);
		return Fit{p.commitAvail - p.commitNeed, p.weightOverflow};
	};
	const qint64 want = 4 * GiB;
	auto bad = [&](const Fit& f) { return f.slack < want || f.overflow > 0; };
	Fit f = check();
	if (bad(f)) {
		// the prompt cache competes with the memory-mapped CPU weights for RAM
		c.cacheRamMiB = 2048;
		f = check();
		if (f.slack < want) {
			c.repack = false;
			f = check();
		}
		if (bad(f)) {
			c.cacheRamMiB = 0;
			f = check();
		}
		QStringList what;
		if (c.cacheRamMiB != -2)
			what << QStringLiteral("prompt cache %1").arg(c.cacheRamMiB == 0 ? QStringLiteral("off")
																			 : QStringLiteral("2 GB"));
		if (!c.repack)
			what << QStringLiteral("weight repacking off (CPU weights stay memory-mapped from the file)");
		why(QStringLiteral("Memory: %1, so the CPU-side weights stay in RAM and RAM + page file keep at least "
						   "4 GB headroom.")
				.arg(what.join(", ")));
		if (f.overflow > 0)
			why(QStringLiteral("Even so, %1 of weights won't fit in free RAM: close other programs or pick a "
							   "smaller quant.")
					.arg(PdFormat::bytes(f.overflow)));
	} else {
		why(QStringLiteral("Memory: default prompt cache and weight repacking fit comfortably."));
	}

	// -fit can't run alongside the -ot that pins the lookup table, so place the layers ourselves the way
	// -fit would: everything on the GPU, the experts of the first N layers in RAM
	if (cacheMode) {
		// placed above; -fit is off, so the lookup table's -ot is fine
	} else if (c.lookupOnCpu && hw.vramTotal() > 0) {
		in.cfg = c;
		const PdPlan p = plan(in);
		c.autoFit = false;
		// -ngl counts the output layer too
		const int positions = p.ngl + (p.outputOnGpu ? 1 : 0);
		c.ngl = positions >= int(s.layerBytes.size()) + 1 ? -1 : positions;
		c.nCpuMoe = p.nCpuMoe;
		QStringList split;
		if (p.gpus.size() > 1)
			for (int n : p.layerSplit)
				split << QString::number(n);
		c.tensorSplit = split.join(',');
		why(QStringLiteral("Layer split set by Paddock (-ngl %1, --n-cpu-moe %2%3, %4 MiB VRAM margin%5): llama.cpp's "
						   "automatic -fit stops working once the lookup table is pinned with -ot.")
				.arg(c.ngl < 0 ? QStringLiteral("all") : QString::number(c.ngl))
				.arg(c.nCpuMoe)
				.arg(split.isEmpty() ? QString() : QStringLiteral(", -ts %1 layers per GPU").arg(c.tensorSplit))
				.arg(c.fitTargetMiB)
				.arg(split.isEmpty() ? QString() : QStringLiteral(" on each GPU")));
	} else {
		c.tensorSplit.clear(); // -fit splits the layers itself
	}
	if (gpusUsed(hw, c) > 1)
		why(QStringLiteral("%1 GPUs share the model: llama.cpp gives each a run of layers with their KV cache (split "
						   "mode \"layer\"), so their VRAM adds up.")
				.arg(gpusUsed(hw, c)));
	return c;
}

} // namespace PdPlanner
