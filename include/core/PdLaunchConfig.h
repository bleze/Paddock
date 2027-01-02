#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

// Every knob the launcher exposes. Defaults mirror llama-server's own defaults
// where "omit" is the right answer (sentinel values documented per field).
struct PdLaunchConfig {
	// "High-detail images" for Qwen-VL projectors: the minimum Qwen-VL needs for grounding (boxes) and the
	// most these projectors accept (llama.cpp caps it at 2116 by default to keep the encoder small)
	static constexpr int kVisionHdMinTokens = 1024;
	static constexpr int kVisionHdMaxTokens = 4096;

	// model
	QString modelPath;
	QStringList pleFiles;	  // --ple extra shards (engram tables etc.)
	bool lookupOnCpu = false; // -ot per_layer_token_embd=CPU
	QString mmprojPath;		  // vision projector, optional
	bool visionHighDetail = false; // Qwen-VL projectors: --image-min-tokens / --image-max-tokens below

	// context / KV
	int ctx = 32768;
	QString cacheK = QStringLiteral("q8_0");
	QString cacheV = QStringLiteral("q8_0");
	int parallel = 1; // 0 = auto (omit)
	QString flashAttn = QStringLiteral("on");
	int batch = 0;	// -b, 0 = omit (server default 2048)
	int ubatch = 0; // -ub, 0 = omit (server default 512); bigger = faster prompts, more VRAM

	// placement
	bool autoFit = true;	   // -fit on + -fitt margin; otherwise manual -ngl / -ncmoe
	int fitTargetMiB = 2048;   // VRAM left free per device
	int ngl = -1;			   // manual: -1 = all
	int nCpuMoe = 0;		   // manual: experts of first N layers on CPU
	int moeCacheMiB = 0;	   // manual: VRAM cache for the experts kept on the CPU (--moe-cache-mib), 0 = off
	QString profile;		   // preset "Recommended settings" last used: fast, balanced, long (empty = balanced)
	QString gpus;			   // nvidia-smi numbers of the GPUs to use ("0,1"); empty = all (-dev)
	QString tensorSplit;	   // manual, several GPUs: layers per GPU ("18,24"); empty = by free VRAM (-ts)

	// CPU
	int threads = 0;	  // 0 = omit
	int threadsBatch = 0; // 0 = omit

	// memory
	bool repack = true;	  // false -> --no-repack (keeps CPU weights file-backed)
	int cacheRamMiB = -2; // -2 = omit (server default 8192), -1 = unlimited, 0 = off
	QString loadMode = QStringLiteral("auto");

	// chat
	bool jinja = true;
	bool webAccess = false; // web search and page fetch in Llama Chat (MCP, see PdWebTools)
	QString reasoningEffort = QStringLiteral("default");
	bool reasoningPreserve = true;
	bool setSampling = true;
	double temp = 0.8;
	double topP = 0.95;
	int topK = 40;
	double minP = 0.05;

	// speculative decoding
	QString specType = QStringLiteral("none");
	int specNMax = 2;
	QString draftModel;

	// server
	QString host = QStringLiteral("127.0.0.1");
	int port = 8091; // not 8080, which many others use
	QString apiKey;
	QString alias;
	QString extraArgs;

	[[nodiscard]] QList<int> gpuList() const;
	[[nodiscard]] QList<double> tensorSplitList() const;
	[[nodiscard]] QStringList buildArgs() const;
	// --cors-origins from the extra arguments; empty when not set
	[[nodiscard]] QString corsOrigins() const;
	// this config as a section of llama-server's --models-preset INI file, named `name` (the id requests use).
	// Host, port, API key and alias are left out: the router sets them for the llama-server it starts.
	[[nodiscard]] QString presetSection(const QString& name) const;
	// command-line arguments as preset lines ("ctx-size = 8192", flags as "jinja = true")
	[[nodiscard]] static QStringList presetLines(const QStringList& args);
	[[nodiscard]] QJsonObject toJson() const;
	static PdLaunchConfig fromJson(const QJsonObject& o);
	[[nodiscard]] QString baseUrl() const;
};

namespace PdCommandLine {
// multi-line PowerShell command (backtick continuation) for display / copy
[[nodiscard]] QString powershell(const QString& exe, const QStringList& args, bool hideSecrets = false);
// complete .bat file content
[[nodiscard]] QString batchFile(const QString& exe, const QStringList& args, const QString& title);
} // namespace PdCommandLine
