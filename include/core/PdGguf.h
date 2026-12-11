#pragma once

#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

// One tensor entry from a GGUF header. Byte sizes come from offset deltas, so no
// per-type block table is needed.
struct PdTensor {
	QString name;
	QString type;
	qint64 nbytes = 0;
	QList<qint64> shape;
};

// Header of a single .gguf / .gguf_file. Large arrays (tokenizer vocab) are not
// kept; their length is recorded as "<key>#count".
struct PdGgufFile {
	QString path;
	qint64 fileSize = 0;
	quint32 version = 0;
	QVariantMap meta;
	QList<PdTensor> tensors;
	QString error;

	[[nodiscard]] bool ok() const { return error.isEmpty(); }
	[[nodiscard]] QString arch() const { return meta.value(QStringLiteral("general.architecture")).toString(); }
	[[nodiscard]] int splitCount() const { return meta.value(QStringLiteral("split.count"), 1).toInt(); }
	[[nodiscard]] int splitTensorCount() const {
		return meta.value(QStringLiteral("split.tensors.count"), int(tensors.size())).toInt();
	}
};

[[nodiscard]] PdGgufFile pdReadGguf(const QString& path);

// Everything the planner needs to know about a model.
struct PdModelSummary {
	QString name;
	QString arch;
	QString sizeLabel;
	QString quantizedBy;
	QString baseOrg; // organisation of the model it was made from (general.base_model.0.*), when recorded
	QString mainType; // dominant tensor type by bytes
	int nLayer = 0;
	int nKvLayers = 0; // layers that keep a KV cache (hybrid models have fewer)
	int nRecurrentLayers = 0;
	int nEmbd = 0;
	int nHead = 0;
	int nHeadKv = 0;
	int keyLength = 0;
	int valueLength = 0;
	int nExpert = 0;
	int nExpertUsed = 0;
	int nextnLayers = 0; // built-in MTP heads (usable with --spec-type draft-mtp)
	int nVocab = 0;
	qint64 ctxTrain = 0;
	qint64 ssmStateBytes = 0; // per sequence, recurrent layers
	bool hasChatTemplate = false;
	// what the chat template's reasoning_effort accepts ("off" included when it has it); empty = no such setting
	QStringList reasoningEfforts;
	bool thinkingToggle = false; // the template reads enable_thinking
	bool hasVision = false;
	QString projectorType; // vision projectors: clip.projector_type, e.g. qwen3vl_merger
	int projectionDim = 0;	 // vision projectors: size of what they hand the text model (its n_embd, or a multiple)
	qint64 splitTensors = 0; // split.tensors.count: tensors of the whole set a shard or table belongs to

	qint64 totalBytes = 0;
	qint64 expertBytes = 0;		  // routed experts (*_exps), the part --n-cpu-moe moves
	qint64 layerDenseBytes = 0;	  // everything else inside blk.N
	qint64 outputBytes = 0;		  // output head + final norms
	qint64 lookupBytes = 0;		  // token_embd + per-layer embedding tables (sparse row lookups)
	qint64 perLayerTableBytes = 0; // per_layer_token_embd only (engram / PLE)
	qint64 repackableBytes = 0;	  // non-lookup weights of types the CPU backend repacks
	QString quantLabel;			  // from the file name, e.g. UD-Q4_K_XL
	QVector<qint64> layerBytes;	  // per block, incl. experts
	QVector<qint64> layerExpertBytes;
	QMap<QString, qint64> bytesByType;

	// sampling defaults suggested by the model author (general.sampling.*)
	bool hasSampling = false;
	double temp = 0, topP = 0, minP = 0;
	int topK = 0;

	[[nodiscard]] bool isMoe() const { return nExpert > 0 && expertBytes > 0; }
	// Qwen2-VL / Qwen2.5-VL / Qwen3-VL projectors take --image-min-tokens / --image-max-tokens
	[[nodiscard]] bool isQwenVlProjector() const {
		return projectorType.startsWith(QLatin1String("qwen")) && projectorType.contains(QLatin1String("vl"));
	}
};

// Draft: a stand-alone MTP / draft head (mtp-*.gguf), used with -md
enum class PdModelKind { Model, Projector, Sidecar, Draft };

// A model as found on disk: its primary file plus the shards that belong to it.
struct PdLocalModel {
	QString id; // primary file path
	QString displayName;
	PdModelKind kind = PdModelKind::Model;
	QStringList files;		  // shards found (split set)
	QStringList sidecarFiles; // auto-paired tables (pass with --ple)
	QStringList projectorFiles; // vision projectors found for this model (--mmproj), best first
	QStringList draftFiles;		// stand-alone MTP draft heads found for this model (-md), best first
	int splitCount = 1;
	int missingParts = 0;	  // shards neither on disk nor covered by a sidecar
	qint64 sizeBytes = 0;
	PdModelSummary summary;
	QString note;
};

struct PdModelScan {
	QList<PdLocalModel> models;
	QList<PdLocalModel> sidecars; // stand-alone tables (e.g. engram *.gguf_file)
	QStringList errors;
};

[[nodiscard]] PdModelScan pdScanModelDirs(const QStringList& dirs);
[[nodiscard]] PdModelSummary pdSummarize(const QList<PdGgufFile>& parts);
