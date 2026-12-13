#include "core/PdGguf.h"

#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace {

constexpr qint64 kMaxArrayKeep = 256;

// ggml type ids -> names (display only)
QString ggmlTypeName(quint32 t) {
	static const QHash<quint32, QString> names = {
		{0, "F32"},		 {1, "F16"},	  {2, "Q4_0"},	   {3, "Q4_1"},	   {6, "Q5_0"},	   {7, "Q5_1"},
		{8, "Q8_0"},	 {9, "Q8_1"},	  {10, "Q2_K"},	   {11, "Q3_K"},   {12, "Q4_K"},   {13, "Q5_K"},
		{14, "Q6_K"},	 {15, "Q8_K"},	  {16, "IQ2_XXS"}, {17, "IQ2_XS"}, {18, "IQ3_XXS"}, {19, "IQ1_S"},
		{20, "IQ4_NL"},	 {21, "IQ3_S"},	  {22, "IQ2_S"},   {23, "IQ4_XS"}, {24, "I8"},	   {25, "I16"},
		{26, "I32"},	 {27, "I64"},	  {28, "F64"},	   {29, "IQ1_M"},  {30, "BF16"},   {34, "TQ1_0"},
		{35, "TQ2_0"},	 {39, "MXFP4"},
	};
	return names.value(t, QStringLiteral("type%1").arg(t));
}

// Buffered little-endian reader. GGUF headers contain hundreds of thousands of
// tiny strings (the vocab), so reading them one QFile::read at a time is slow.
class Reader {
  public:
	explicit Reader(QFile& f) : m_file(f) {}

	void read(void* dst, qint64 n) {
		auto* out = static_cast<char*>(dst);
		while (n > 0) {
			if (m_pos == m_len)
				fill();
			const qint64 take = std::min(n, m_len - m_pos);
			std::memcpy(out, m_buf.constData() + m_pos, size_t(take));
			m_pos += take;
			out += take;
			n -= take;
		}
	}

	void skip(qint64 n) {
		const qint64 inBuf = m_len - m_pos;
		if (n <= inBuf) {
			m_pos += n;
			return;
		}
		n -= inBuf;
		m_pos = m_len = 0;
		if (!m_file.seek(m_file.pos() + n))
			throw std::runtime_error("seek failed");
	}

	template <typename T> T get() {
		T v;
		read(&v, sizeof(T));
		return v;
	}

	QString string() {
		const auto n = get<quint64>();
		if (n > (1u << 24))
			throw std::runtime_error("string too long");
		QByteArray b(qsizetype(n), Qt::Uninitialized);
		read(b.data(), qint64(n));
		return QString::fromUtf8(b);
	}

	qint64 tell() const { return m_file.pos() - (m_len - m_pos); }

  private:
	void fill() {
		if (m_buf.size() != kChunk)
			m_buf.resize(kChunk);
		m_len = m_file.read(m_buf.data(), kChunk);
		m_pos = 0;
		if (m_len <= 0)
			throw std::runtime_error("unexpected end of file");
	}

	static constexpr qint64 kChunk = 1 << 20;
	QFile& m_file;
	QByteArray m_buf;
	qint64 m_pos = 0;
	qint64 m_len = 0;
};

qint64 scalarSize(quint32 t) {
	switch (t) {
	case 0:
	case 1:
	case 7:
		return 1;
	case 2:
	case 3:
		return 2;
	case 4:
	case 5:
	case 6:
		return 4;
	case 10:
	case 11:
	case 12:
		return 8;
	default:
		return -1;
	}
}

QVariant readScalar(Reader& r, quint32 t) {
	switch (t) {
	case 0:
		return QVariant(uint(r.get<quint8>()));
	case 1:
		return QVariant(int(r.get<qint8>()));
	case 2:
		return QVariant(uint(r.get<quint16>()));
	case 3:
		return QVariant(int(r.get<qint16>()));
	case 4:
		return QVariant(r.get<quint32>());
	case 5:
		return QVariant(r.get<qint32>());
	case 6:
		return QVariant(double(r.get<float>()));
	case 7:
		return QVariant(r.get<quint8>() != 0);
	case 10:
		return QVariant(r.get<quint64>());
	case 11:
		return QVariant(r.get<qint64>());
	case 12:
		return QVariant(r.get<double>());
	default:
		throw std::runtime_error("bad scalar type");
	}
}

void skipValue(Reader& r, quint32 t);

QVariant readValue(Reader& r, quint32 t, qint64* arrayCount) {
	if (t == 8)
		return r.string();
	if (t == 9) {
		const auto et = r.get<quint32>();
		const auto n = qint64(r.get<quint64>());
		if (arrayCount)
			*arrayCount = n;
		if (n <= kMaxArrayKeep) {
			QVariantList list;
			list.reserve(n);
			for (qint64 i = 0; i < n; ++i)
				list.append(readValue(r, et, nullptr));
			return list;
		}
		const qint64 sz = scalarSize(et);
		if (sz > 0)
			r.skip(sz * n);
		else
			for (qint64 i = 0; i < n; ++i)
				skipValue(r, et);
		return {};
	}
	return readScalar(r, t);
}

void skipValue(Reader& r, quint32 t) {
	if (t == 8) {
		r.skip(qint64(r.get<quint64>()));
		return;
	}
	if (t == 9) {
		readValue(r, t, nullptr);
		return;
	}
	const qint64 sz = scalarSize(t);
	if (sz < 0)
		throw std::runtime_error("bad value type");
	r.skip(sz);
}

int scalarOrMax(const QVariant& v) {
	if (v.typeId() == QMetaType::QVariantList) {
		int best = 0;
		for (const auto& x : v.toList())
			best = std::max(best, x.toInt());
		return best;
	}
	return v.toInt();
}

} // namespace

PdGgufFile pdReadGguf(const QString& path) {
	PdGgufFile out;
	out.path = path;
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly)) {
		out.error = f.errorString();
		return out;
	}
	out.fileSize = f.size();
	try {
		Reader r(f);
		char magic[4];
		r.read(magic, 4);
		if (std::memcmp(magic, "GGUF", 4) != 0)
			throw std::runtime_error("not a GGUF file");
		out.version = r.get<quint32>();
		const auto nTensors = qint64(r.get<quint64>());
		const auto nKv = qint64(r.get<quint64>());
		if (nTensors > 1000000 || nKv > 100000)
			throw std::runtime_error("implausible header counts");
		for (qint64 i = 0; i < nKv; ++i) {
			const QString key = r.string();
			const auto t = r.get<quint32>();
			qint64 arrayCount = -1;
			QVariant v = readValue(r, t, &arrayCount);
			if (arrayCount >= 0)
				out.meta.insert(key + QStringLiteral("#count"), arrayCount);
			if (v.isValid())
				out.meta.insert(key, v);
		}
		struct Info {
			QString name;
			quint32 type;
			QList<qint64> shape;
			quint64 offset;
		};
		QList<Info> infos;
		infos.reserve(nTensors);
		for (qint64 i = 0; i < nTensors; ++i) {
			Info in;
			in.name = r.string();
			const auto nd = r.get<quint32>();
			if (nd > 8)
				throw std::runtime_error("bad tensor rank");
			for (quint32 d = 0; d < nd; ++d)
				in.shape.append(qint64(r.get<quint64>()));
			in.type = r.get<quint32>();
			in.offset = r.get<quint64>();
			infos.append(in);
		}
		qint64 align = out.meta.value(QStringLiteral("general.alignment"), 32).toLongLong();
		if (align <= 0)
			align = 32;
		const qint64 dataStart = (r.tell() + align - 1) / align * align;
		const qint64 dataSize = out.fileSize - dataStart;

		QList<int> order(infos.size());
		for (int i = 0; i < order.size(); ++i)
			order[i] = i;
		std::sort(order.begin(), order.end(), [&](int a, int b) { return infos[a].offset < infos[b].offset; });
		out.tensors.resize(infos.size());
		for (int k = 0; k < order.size(); ++k) {
			const Info& in = infos[order[k]];
			const qint64 end = k + 1 < order.size() ? qint64(infos[order[k + 1]].offset) : dataSize;
			PdTensor t;
			t.name = in.name;
			t.type = ggmlTypeName(in.type);
			t.shape = in.shape;
			t.nbytes = std::max<qint64>(0, end - qint64(in.offset));
			out.tensors[order[k]] = t;
		}
	} catch (const std::exception& e) {
		out.error = QString::fromUtf8(e.what());
	}
	return out;
}

PdModelSummary pdSummarize(const QList<PdGgufFile>& parts) {
	PdModelSummary s;
	QVariantMap meta;
	for (const auto& p : parts)
		for (auto it = p.meta.cbegin(); it != p.meta.cend(); ++it)
			if (!meta.contains(it.key()))
				meta.insert(it.key(), it.value());

	const QString arch = meta.value("general.architecture").toString();
	auto a = [&](const char* key) { return meta.value(arch + "." + QLatin1String(key)); };

	s.arch = arch;
	s.name = meta.value("general.name").toString();
	s.sizeLabel = meta.value("general.size_label").toString();
	s.quantizedBy = meta.value("general.quantized_by").toString();
	s.baseOrg = meta.value("general.base_model.0.organization").toString();
	if (s.baseOrg.isEmpty()) // https://huggingface.co/Qwen/Qwen3-8B
		if (const QString url = meta.value("general.base_model.0.repo_url").toString();
			url.contains(QLatin1String("huggingface.co/")))
			s.baseOrg = url.section(QLatin1String("huggingface.co/"), 1).section('/', 0, 0);
	s.projectorType = meta.value("clip.vision.projector_type", meta.value("clip.projector_type")).toString().toLower();
	s.projectionDim = meta.value("clip.vision.projection_dim").toInt();
	s.splitTensors = meta.value("split.tensors.count").toLongLong();
	s.nLayer = a("block_count").toInt();
	s.nEmbd = a("embedding_length").toInt();
	s.nHead = scalarOrMax(a("attention.head_count"));
	const QVariant headKv = a("attention.head_count_kv");
	s.nHeadKv = scalarOrMax(headKv);
	if (s.nHeadKv == 0)
		s.nHeadKv = s.nHead;
	s.keyLength = a("attention.key_length").toInt();
	s.valueLength = a("attention.value_length").toInt();
	if (s.nHead > 0 && s.nEmbd > 0) {
		if (!s.keyLength)
			s.keyLength = s.nEmbd / s.nHead;
		if (!s.valueLength)
			s.valueLength = s.nEmbd / s.nHead;
	}
	s.nExpert = a("expert_count").toInt();
	s.nExpertUsed = a("expert_used_count").toInt();
	s.nextnLayers = a("nextn_predict_layers").toInt();
	s.ctxTrain = a("context_length").toLongLong();
	s.nVocab = meta.value("tokenizer.ggml.tokens#count").toInt();
	s.hasChatTemplate = meta.contains("tokenizer.chat_template");
	{
		const QString tmpl = meta.value("tokenizer.chat_template").toString();
		s.thinkingToggle = tmpl.contains(QLatin1String("enable_thinking"));
		if (tmpl.contains(QLatin1String("reasoning_effort"))) {
			// templates that check the value list it: reasoning_effort not in ('xhigh', 'high', 'low', 'off')
			static const QRegularExpression list(QStringLiteral(R"re(reasoning_effort\s+not\s+in\s*[\(\[]([^\)\]]*))re"));
			static const QRegularExpression word(QStringLiteral(R"re(['"]([a-z]+)['"])re"));
			if (const auto m = list.match(tmpl); m.hasMatch()) {
				for (auto it = word.globalMatch(m.captured(1)); it.hasNext();)
					s.reasoningEfforts << it.next().captured(1);
			} else {
				s.reasoningEfforts = {QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")}; // gpt-oss
			}
		}
	}

	// which layers keep a KV cache
	const QVariant recurrent = a("attention.recurrent_layers");
	if (headKv.typeId() == QMetaType::QVariantList) {
		for (const auto& x : headKv.toList())
			if (x.toInt() > 0)
				++s.nKvLayers;
		s.nRecurrentLayers = s.nLayer - s.nKvLayers;
	} else if (recurrent.typeId() == QMetaType::QVariantList) {
		for (const auto& x : recurrent.toList())
			x.toBool() ? ++s.nRecurrentLayers : ++s.nKvLayers;
	} else if (a("full_attention_interval").toInt() > 0) {
		s.nKvLayers = std::max(1, s.nLayer / a("full_attention_interval").toInt());
		s.nRecurrentLayers = s.nLayer - s.nKvLayers;
	} else {
		s.nKvLayers = s.nLayer;
	}
	if (s.nRecurrentLayers > 0) {
		const qint64 inner = a("ssm.inner_size").toLongLong();
		const qint64 state = a("ssm.state_size").toLongLong();
		const qint64 conv = a("ssm.conv_kernel").toLongLong();
		s.ssmStateBytes = s.nRecurrentLayers * (inner * state * 4 + std::max<qint64>(0, conv - 1) * inner * 3 * 4);
	}

	if (meta.contains("general.sampling.temp") || meta.contains("general.sampling.top_k")) {
		s.hasSampling = true;
		s.temp = meta.value("general.sampling.temp", 0.8).toDouble();
		s.topP = meta.value("general.sampling.top_p", 0.95).toDouble();
		s.topK = meta.value("general.sampling.top_k", 40).toInt();
		s.minP = meta.value("general.sampling.min_p", 0.0).toDouble();
	}

	static const QRegularExpression layerRe(QStringLiteral("^blk\\.(\\d+)\\."));
	static const QStringList repackTypes = {"Q4_0", "Q4_K", "IQ4_NL", "Q8_0", "Q2_K"};
	for (const auto& p : parts) {
		for (const auto& t : p.tensors) {
			s.totalBytes += t.nbytes;
			// only the embedding tables themselves are sparse lookups (a few rows per token);
			// token_embd_norm / token_embd_proj and the like are dense and read every pass
			const bool perLayerTable = t.name.startsWith(QLatin1String("per_layer_token_embd."));
			const bool lookup = perLayerTable || t.name.startsWith(QLatin1String("token_embd."));
			if (!lookup) {
				s.bytesByType[t.type] += t.nbytes;
				if (repackTypes.contains(t.type))
					s.repackableBytes += t.nbytes;
			}
			const auto m = layerRe.match(t.name);
			if (m.hasMatch()) {
				const int li = m.captured(1).toInt();
				if (li >= s.layerBytes.size()) {
					s.layerBytes.resize(li + 1);
					s.layerExpertBytes.resize(li + 1);
				}
				s.layerBytes[li] += t.nbytes;
				if (t.name.contains(QLatin1String("_exps"))) {
					s.layerExpertBytes[li] += t.nbytes;
					s.expertBytes += t.nbytes;
				} else {
					s.layerDenseBytes += t.nbytes;
				}
			} else if (perLayerTable) {
				s.lookupBytes += t.nbytes;
				s.perLayerTableBytes += t.nbytes;
			} else if (lookup) {
				s.lookupBytes += t.nbytes;
			} else if (t.name.startsWith(QLatin1String("v.")) || t.name.startsWith(QLatin1String("mm."))) {
				s.hasVision = true;
			} else {
				s.outputBytes += t.nbytes;
			}
		}
	}
	qint64 best = -1;
	for (auto it = s.bytesByType.cbegin(); it != s.bytesByType.cend(); ++it)
		if (it.value() > best) {
			best = it.value();
			s.mainType = it.key();
		}
	return s;
}

// ---------------------------------------------------------------------------

namespace {

const QRegularExpression& splitRe() {
	static const QRegularExpression re(QStringLiteral("^(.+)-(\\d{5})-of-(\\d{5})\\.gguf$"),
									   QRegularExpression::CaseInsensitiveOption);
	return re;
}

bool isProjector(const PdGgufFile& h) {
	const QString base = QFileInfo(h.path).fileName().toLower();
	return base.contains(QLatin1String("mmproj")) || h.meta.value("general.type").toString() == "mmproj" ||
		   h.arch() == QLatin1String("clip");
}

// stand-alone MTP draft head: Unsloth ships them as MTP/mtp-<model>-<quant>.gguf
bool isDraft(const PdGgufFile& h) {
	const QFileInfo fi(h.path);
	return fi.fileName().startsWith(QLatin1String("mtp-"), Qt::CaseInsensitive) ||
		   fi.dir().dirName().compare(QLatin1String("MTP"), Qt::CaseInsensitive) == 0;
}

// lower = preferred: F16/BF16 projectors (full quality, half of F32), Q8_0 draft heads (quality of BF16, half the size)
int projectorRank(const QString& path) {
	const QString n = QFileInfo(path).fileName().toUpper();
	if (n.contains(QLatin1String("BF16")))
		return 1;
	if (n.contains(QLatin1String("F16")))
		return 0;
	if (n.contains(QLatin1String("Q8")))
		return 2;
	if (n.contains(QLatin1String("F32")))
		return 4;
	return 3;
}
int draftRank(const QString& path) {
	const QString n = QFileInfo(path).fileName().toUpper();
	static const char* order[] = {"Q8_0", "Q6_K", "Q5_K", "Q4_K", "BF16", "F16"};
	for (int i = 0; i < 6; ++i)
		if (n.contains(QLatin1String(order[i])))
			return i;
	return 6;
}

// the folders a model's extra files live in: its own, its MTP/ sub-folder and, when the model sits in a quant
// sub-folder of a downloaded repository (<repo>/UD-Q4_K_XL/...), the repository folder and its MTP/ folder
QStringList relatedDirs(const QString& modelPath) {
	const QDir d = QFileInfo(modelPath).absoluteDir();
	QStringList out = {d.absolutePath(), d.absoluteFilePath(QStringLiteral("MTP"))};
	static const QRegularExpression quantDir(
		QStringLiteral(R"(^(?:UD-)?(?:IQ\d_[A-Z]+|Q\d_K(?:_[A-Z]+)?|Q\d_\d|BF16|F16|F32|MXFP4(?:_MOE)?)$)"),
		QRegularExpression::CaseInsensitiveOption);
	if (quantDir.match(d.dirName()).hasMatch()) {
		QDir up = d;
		if (up.cdUp())
			out << up.absolutePath() << up.absoluteFilePath(QStringLiteral("MTP"));
	}
	return out;
}

QString prettyName(const PdLocalModel& m) {
	QString base = QFileInfo(m.id).fileName();
	const auto sm = splitRe().match(base);
	if (sm.hasMatch())
		base = sm.captured(1);
	base.remove(QRegularExpression(QStringLiteral("\\.gguf(_file)?$"), QRegularExpression::CaseInsensitiveOption));
	return base;
}

} // namespace

PdModelScan pdScanModelDirs(const QStringList& dirs) {
	PdModelScan scan;
	QStringList paths;
	QSet<QString> seen;
	for (const QString& d : dirs) {
		if (d.isEmpty() || !QFileInfo(d).isDir())
			continue;
		QDirIterator it(d, {QStringLiteral("*.gguf"), QStringLiteral("*.gguf_file")}, QDir::Files,
						QDirIterator::Subdirectories);
		while (it.hasNext()) {
			const QString p = QFileInfo(it.next()).canonicalFilePath();
			if (!seen.contains(p)) {
				seen.insert(p);
				paths.append(p);
			}
		}
	}
	paths.sort(Qt::CaseInsensitive);

	QHash<QString, PdGgufFile> headers;
	for (const QString& p : paths) {
		PdGgufFile h = pdReadGguf(p);
		if (!h.ok()) {
			scan.errors.append(QStringLiteral("%1: %2").arg(QFileInfo(p).fileName(), h.error));
			continue;
		}
		headers.insert(p, h);
	}

	// 1) group split sets by file name stem
	QMap<QString, QStringList> groups; // key -> files
	QStringList singles;
	for (const QString& p : paths) {
		if (!headers.contains(p))
			continue;
		const QFileInfo fi(p);
		const auto m = splitRe().match(fi.fileName());
		if (m.hasMatch())
			groups[m.captured(1).toLower()].append(p); // by name: the parts of a set may sit in different folders
		else
			singles.append(p);
	}
	// one file per part: a part found twice (a copy in another folder) counts once, the copy next to part 1 first
	for (auto it = groups.begin(); it != groups.end(); ++it) {
		QStringList& files = it.value();
		QString firstDir;
		for (const QString& f : files)
			if (splitRe().match(QFileInfo(f).fileName()).captured(2).toInt() == 1)
				firstDir = QFileInfo(f).absolutePath();
		std::stable_sort(files.begin(), files.end(), [&](const QString& a, const QString& b) {
			return (QFileInfo(a).absolutePath() == firstDir) > (QFileInfo(b).absolutePath() == firstDir);
		});
		QSet<int> partSeen;
		files.removeIf([&](const QString& f) {
			const int n = splitRe().match(QFileInfo(f).fileName()).captured(2).toInt();
			if (partSeen.contains(n))
				return true;
			partSeen.insert(n);
			return false;
		});
	}

	auto addModel = [&](const QStringList& files) {
		PdLocalModel m;
		m.files = files;
		m.id = files.first();
		const PdGgufFile& first = headers[m.id];
		m.splitCount = std::max(1, first.splitCount());
		m.missingParts = std::max(0, m.splitCount - int(files.size()));
		m.kind = isProjector(first) ? PdModelKind::Projector
				 : isDraft(first)	? PdModelKind::Draft
									: PdModelKind::Model;
		m.displayName = prettyName(m);
		scan.models.append(m);
	};

	for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
		QStringList files = it.value();
		std::sort(files.begin(), files.end(), [](const QString& a, const QString& b) { // by part number
			return splitRe().match(QFileInfo(a).fileName()).captured(2).toInt() <
				   splitRe().match(QFileInfo(b).fileName()).captured(2).toInt();
		});
		// a set whose first shard has no architecture is not loadable on its own
		if (headers[files.first()].arch().isEmpty() && headers[files.first()].meta.value("split.no").toInt() != 0)
			continue;
		addModel(files);
	}
	for (const QString& p : singles) {
		const PdGgufFile& h = headers[p];
		if (h.arch().isEmpty()) {
			PdLocalModel side;
			side.id = p;
			side.files = {p};
			side.kind = PdModelKind::Sidecar;
			side.displayName = QFileInfo(p).fileName();
			side.sizeBytes = h.fileSize;
			side.summary = pdSummarize({h});
			scan.sidecars.append(side);
		} else {
			addModel({p});
		}
	}

	// 2) pair incomplete split sets with a stand-alone table that supplies the
	//    missing tensors (e.g. Unsloth's engram/*.gguf_file used via --ple)
	for (auto& m : scan.models) {
		qint64 found = 0;
		for (const auto& f : m.files)
			found += headers[f].tensors.size();
		const qint64 deficit = headers[m.id].splitTensorCount() - found;
		const QString modelName = headers[m.id].meta.value("general.name").toString();
		if (m.missingParts > 0 && deficit > 0) {
			const PdLocalModel* best = nullptr;
			for (const auto& side : scan.sidecars) {
				if (headers[side.id].tensors.size() != deficit)
					continue;
				const bool nameMatch =
					!modelName.isEmpty() && QFileInfo(side.id).fileName().contains(modelName, Qt::CaseInsensitive);
				const bool sameDir = QFileInfo(side.id).absolutePath() == QFileInfo(m.id).absolutePath();
				if (nameMatch || sameDir) {
					if (!best || (sameDir && nameMatch))
						best = &side;
				}
			}
			if (best) {
				m.sidecarFiles = {best->id};
				m.missingParts = std::max(0, m.missingParts - 1);
				m.note = QStringLiteral("Lookup tables: %1, loaded alongside the model with --ple. Nothing is missing.")
							 .arg(QFileInfo(best->id).fileName());
			}
		}
		QList<PdGgufFile> parts;
		for (const auto& f : m.files)
			parts.append(headers[f]);
		for (const auto& f : m.sidecarFiles)
			parts.append(headers[f]);
		m.summary = pdSummarize(parts);
		{
			static const QRegularExpression q(
				QStringLiteral("((?:UD-)?(?:IQ\\d_[A-Z]+|Q\\d_K(?:_[A-Z]+)?|Q\\d_\\d|BF16|F16|F32|MXFP4(?:_MOE)?|TQ\\d_\\d))"),
				QRegularExpression::CaseInsensitiveOption);
			const auto qm = q.match(m.displayName);
			m.summary.quantLabel = qm.hasMatch() ? qm.captured(1).toUpper() : m.summary.mainType;
		}
		if (m.summary.name.isEmpty())
			m.summary.name = m.displayName;
		for (const auto& p : parts)
			m.sizeBytes += p.fileSize;
		if (m.missingParts > 0 && m.note.isEmpty())
			m.note = QStringLiteral("%1 of %2 shards missing").arg(m.missingParts).arg(m.splitCount);
	}

	// 3) pair vision projectors and MTP draft heads with their model
	for (auto& m : scan.models) {
		if (m.kind != PdModelKind::Model)
			continue;
		const QString name = headers[m.id].meta.value("general.name").toString();
		const QStringList near_ = relatedDirs(m.id);
		int modelsHere = 0; // other models in the same folder make an unnamed projector ambiguous
		for (const auto& o : scan.models)
			modelsHere += o.kind == PdModelKind::Model &&
						  QFileInfo(o.id).absolutePath() == QFileInfo(m.id).absolutePath();
		for (const auto& x : scan.models) {
			if (x.kind != PdModelKind::Projector && x.kind != PdModelKind::Draft)
				continue;
			const QString xName = headers[x.id].meta.value("general.name").toString();
			const bool nameMatch =
				!name.isEmpty() && (QFileInfo(x.id).fileName().contains(name, Qt::CaseInsensitive) ||
									xName.compare(name, Qt::CaseInsensitive) == 0);
			const bool near = near_.contains(QFileInfo(x.id).absolutePath(), Qt::CaseInsensitive);
			if (x.kind == PdModelKind::Projector && (nameMatch || (near && modelsHere == 1)))
				m.projectorFiles << x.id;
			else if (x.kind == PdModelKind::Draft && nameMatch)
				m.draftFiles << x.id;
		}
		std::sort(m.projectorFiles.begin(), m.projectorFiles.end(),
				  [](const QString& a, const QString& b) { return projectorRank(a) < projectorRank(b); });
		std::sort(m.draftFiles.begin(), m.draftFiles.end(),
				  [](const QString& a, const QString& b) { return draftRank(a) < draftRank(b); });
	}
	return scan;
}
