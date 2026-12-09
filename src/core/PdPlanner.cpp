#include "core/PdPlanner.h"

#include "core/PdFormat.h"
#include "core/PdSettings.h"

#include <QFileInfo>

#include <algorithm>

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

qint64 computeBufferBytes(const PdModelSummary& s, int ctx) {
	const qint64 logits = s.nVocab > 0 ? qint64(512) * s.nVocab * 4 : 300 * MiB;
	return 350 * MiB + logits + qint64(ctx) * 2 * PdFormat::KiB;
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

	// ── VRAM budget ──────────────────────────────────────────────────────────
	p.vramTotal = hw.vramTotal();
	qint64 usedNow = 0;
	for (const auto& g : hw.gpus)
		usedNow += g.vramUsed;
	p.vramOther = in.serverRunning && in.baselineVramUsed >= 0 ? in.baselineVramUsed : usedNow;
	p.vramMargin = c.autoFit ? qint64(c.fitTargetMiB) * MiB : 512 * MiB;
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
		extrasVram += QFileInfo(c.mmprojPath).size() + 256 * MiB; // weights + image encoder buffers
	if (c.specType != QLatin1String("none") && !c.draftModel.isEmpty())
		extrasVram += QFileInfo(c.draftModel).size();
	const qint64 compute = computeBufferBytes(s, c.ctx) + draftExtra + extrasVram;

	// ── weight placement (mimics -fit / -ngl / --n-cpu-moe) ──────────────────
	const int nBlocks = int(s.layerBytes.size());
	p.nLayer = s.nLayer;
	QVector<bool> denseOnGpu(nBlocks, false), expertsOnGpu(nBlocks, false);
	bool outputOnGpu = false;
	const bool haveGpu = p.vramTotal > 0;

	auto layerDense = [&](int i) { return s.layerBytes[i] - s.layerExpertBytes[i]; };

	if (haveGpu && c.autoFit) {
		const qint64 fixed = s.layerDenseBytes + s.outputBytes + p.kvTotal + compute;
		if (fixed <= p.vramBudget) {
			std::fill(denseOnGpu.begin(), denseOnGpu.end(), true);
			outputOnGpu = true;
			qint64 remaining = p.vramBudget - fixed;
			// --n-cpu-moe keeps the experts of the *first* N layers on the CPU,
			// so the GPU gets a contiguous run of expert layers from the end
			for (int i = nBlocks - 1; i >= 0; --i) {
				if (s.layerExpertBytes[i] == 0) {
					expertsOnGpu[i] = true;
					continue;
				}
				if (s.layerExpertBytes[i] > remaining)
					break;
				remaining -= s.layerExpertBytes[i];
				expertsOnGpu[i] = true;
			}
		} else {
			// not even the dense part fits: offload whole layers from the end
			qint64 remaining = p.vramBudget - compute;
			const double kvPerLayer = s.nLayer > 0 ? double(p.kvTotal) / s.nLayer : 0;
			for (int i = nBlocks - 1; i >= 0 && remaining > 0; --i) {
				const qint64 need = s.layerBytes[i] + qint64(kvPerLayer);
				if (need > remaining)
					break;
				remaining -= need;
				denseOnGpu[i] = expertsOnGpu[i] = true;
			}
		}
	} else if (haveGpu) {
		const int ngl = c.ngl < 0 ? nBlocks : std::min(c.ngl, nBlocks);
		for (int i = nBlocks - ngl; i < nBlocks; ++i) {
			denseOnGpu[i] = true;
			expertsOnGpu[i] = i >= c.nCpuMoe;
		}
		outputOnGpu = c.ngl < 0 || c.ngl > s.nLayer;
	}

	qint64 gpuDense = 0, gpuExperts = 0, cpuDense = 0, cpuExperts = 0;
	for (int i = 0; i < nBlocks; ++i) {
		(denseOnGpu[i] ? gpuDense : cpuDense) += layerDense(i);
		(expertsOnGpu[i] && denseOnGpu[i] ? gpuExperts : cpuExperts) += s.layerExpertBytes[i];
		if (denseOnGpu[i])
			++p.ngl;
		if (s.layerExpertBytes[i] > 0) {
			++p.expertLayers;
			if (expertsOnGpu[i] && denseOnGpu[i])
				++p.expertLayersOnGpu;
		}
	}
	(outputOnGpu ? gpuDense : cpuDense) += s.outputBytes;
	// --n-cpu-moe N keeps the experts of the first N layers *by index* on the CPU, so it is
	// the index of the last CPU expert layer + 1 (more than the count when leading layers are dense)
	p.nCpuMoe = 0;
	for (int i = 0; i < nBlocks; ++i)
		if (s.layerExpertBytes[i] > 0 && !(expertsOnGpu[i] && denseOnGpu[i]))
			p.nCpuMoe = i + 1;
	p.gpuWeights = gpuDense + gpuExperts;
	p.gpuKv = haveGpu && p.ngl > 0 ? p.kvTotal : 0;
	p.gpuCompute = haveGpu ? compute : 0;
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
	p.overhead = GiB + (p.gpuKv > 0 ? 0 : p.kvTotal) + s.ssmStateBytes * std::max(1, c.parallel);
	p.commitNeed = p.repackCommit + p.cacheRam + p.overhead;

	// RAM left for the file cache: the hot CPU weights get it first (touched every
	// token), the lookup tables get what remains (a few rows per token)
	const qint64 weightResident = loadAll ? 0 : p.cpuWeights - p.repackCommit;
	p.residentNeed = weightResident + (loadAll ? 0 : p.lookupBytes);
	const qint64 ramForCache = std::max<qint64>(0, p.ramAvail - p.commitNeed - qint64(1.5 * GiB));
	p.weightOverflow = std::max<qint64>(0, weightResident - ramForCache);
	const qint64 tableCache = std::max<qint64>(0, ramForCache - weightResident);
	p.tableOverflow = loadAll ? 0 : std::max<qint64>(0, p.lookupBytes - tableCache);
	p.diskOverflow = p.weightOverflow + p.tableOverflow;
	const PdDiskInfo* disk = hw.diskForPath(m.id);
	p.diskName = disk ? QStringLiteral("%1 (%2 %3)").arg(disk->name, disk->bus, disk->media) : QString();

	// ── speed estimate (memory-bandwidth bound decode) ───────────────────────
	const double activeFrac = s.isMoe() && s.nExpert > 0 ? double(s.nExpertUsed) / s.nExpert : 1.0;
	const double gpuBytes = gpuDense + gpuExperts * activeFrac;
	const double cpuBytes = cpuDense + cpuExperts * activeFrac;
	const double missFrac = weightResident > 0 ? double(p.weightOverflow) / double(weightResident) : 0.0;
	const double diskBytes = cpuBytes * (1.0 - (c.repack ? repackableFraction(s) : 0.0)) * missFrac;
	// table lookups that miss the cache: a few dozen small random reads per token
	const bool hdd = disk && disk->media == "HDD";
	const double tableMissFrac = p.lookupBytes > 0 ? double(p.tableOverflow) / double(p.lookupBytes) : 0.0;
	p.tableMsPerTok = tableMissFrac * (hdd ? 300.0 : 2.5);
	double gpuBw = 0;
	for (const auto& g : hw.gpus)
		gpuBw = std::max(gpuBw, g.bandwidthGBs);
	if (gpuBw <= 0)
		gpuBw = 400;
	const double ramBw = hw.ramBandwidthGBs();
	const double diskBw = disk ? disk->readGBs() : 0.5;
	p.gpuMsPerTok = gpuBytes / (gpuBw * 0.65e9) * 1000.0;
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
			QStringLiteral("Only %1 of commit headroom remains after launch. Opening a browser or IDE could "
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
			QStringLiteral("The CPU-side weights (%1) don't fit in the RAM that is free (%2). The rest is re-read "
						   "from %3 for every token, so the drive sets the speed. Close programs, use a smaller "
						   "quant, or put more experts on the GPU.")
				.arg(PdFormat::bytes(weightResident), PdFormat::bytes(ramForCache),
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
	if (!c.autoFit && haveGpu && p.gpuTotal() > p.vramTotal - p.vramOther)
		add(p, Level::Error, QStringLiteral("Manual placement does not fit in VRAM"),
			QStringLiteral("Needs ~%1 but only %2 is free. Lower -ngl, raise --n-cpu-moe, or use auto fit.")
				.arg(PdFormat::bytes(p.gpuTotal()), PdFormat::bytes(p.vramTotal - p.vramOther)));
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
		add(p, Level::Ok, QStringLiteral("Ready to launch"), where);
	}
	return p;
}

PdLaunchConfig recommend(const PdLocalModel& model, const PdHardwareSnapshot& hw, const PdLaunchConfig& base,
						 QStringList* reasons) {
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

	// context: biggest standard size whose KV cache stays a small slice of VRAM
	c.cacheK = c.cacheV = QStringLiteral("q8_0");
	const double kvTok = kvBytesPerToken(s, c.cacheK, c.cacheV);
	const qint64 vram = hw.vramTotal();
	const qint64 kvCap = vram > 0 ? std::min<qint64>(qint64(vram * 0.12), 4 * GiB) : 2 * GiB;
	int ctx = 8192;
	for (int cand : {8192, 16384, 32768, 65536, 131072, 262144}) {
		if (s.ctxTrain > 0 && cand > s.ctxTrain)
			break;
		if (kvTok * cand <= kvCap)
			ctx = cand;
	}
	if (s.ctxTrain > 0 && s.ctxTrain < ctx)
		ctx = int(s.ctxTrain);
	c.ctx = ctx;
	why(QStringLiteral("Context %1 with q8_0 KV cache ≈ %2 (%3 per 1k tokens; %4 of %5 layers use attention).")
			.arg(PdFormat::contextTokens(ctx), PdFormat::bytes(kvTok * ctx), PdFormat::bytes(kvTok * 1024))
			.arg(s.nKvLayers)
			.arg(s.nLayer));

	// memory safety: shrink private memory until the commit fits with headroom
	c.repack = true;
	c.cacheRamMiB = -2;
	PdPlannerInput in;
	in.model = &model;
	in.hw = &hw;
	in.llamaExe = QStringLiteral("x"); // not relevant for sizing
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
	if (c.lookupOnCpu && hw.vramTotal() > 0) {
		in.cfg = c;
		const PdPlan p = plan(in);
		c.autoFit = false;
		c.ngl = p.ngl >= p.nLayer ? -1 : p.ngl;
		c.nCpuMoe = p.nCpuMoe;
		why(QStringLiteral("Layer split set by Paddock (-ngl %1, --n-cpu-moe %2, %3 MiB VRAM margin): llama.cpp's "
						   "automatic -fit stops working once the lookup table is pinned with -ot.")
				.arg(c.ngl < 0 ? QStringLiteral("all") : QString::number(c.ngl))
				.arg(c.nCpuMoe)
				.arg(c.fitTargetMiB));
	}
	return c;
}

} // namespace PdPlanner
