#include "core/PdHfClient.h"

#include "core/PdVersion.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QUrlQuery>

#include <algorithm>

namespace {
const QString kApi = QStringLiteral("https://huggingface.co");
}

PdHfClient::PdHfClient(QObject* parent) : QObject(parent) {}

QNetworkRequest PdHfClient::request(const QUrl& url) const {
	QNetworkRequest req(url);
	req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral(PD_APP_NAME "/" PD_VERSION_STRING));
	req.setTransferTimeout(30000);
	if (!m_token.isEmpty())
		req.setRawHeader("Authorization", "Bearer " + m_token.toUtf8());
	return req;
}

QUrl PdHfClient::resolveUrl(const QString& repo, const QString& path) {
	QStringList segs;
	for (const auto& s : path.split('/'))
		segs << QString::fromUtf8(QUrl::toPercentEncoding(s));
	return QUrl(kApi + "/" + repo + "/resolve/main/" + segs.join('/'));
}

void PdHfClient::search(const QString& query, const QString& author, const QString& sort) {
	QUrl url(kApi + "/api/models");
	QUrlQuery q;
	if (!author.trimmed().isEmpty())
		q.addQueryItem("author", author.trimmed());
	if (!query.trimmed().isEmpty())
		q.addQueryItem("search", query.trimmed());
	q.addQueryItem("filter", "gguf");
	q.addQueryItem("sort", sort);
	q.addQueryItem("direction", "-1");
	q.addQueryItem("limit", "100");
	url.setQuery(q);
	QNetworkReply* reply = m_net.get(request(url));
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		reply->deleteLater();
		QList<PdHfRepo> out;
		if (reply->error() != QNetworkReply::NoError) {
			emit searchDone(out, reply->errorString());
			return;
		}
		for (const auto& v : QJsonDocument::fromJson(reply->readAll()).array()) {
			const auto o = v.toObject();
			PdHfRepo r;
			r.id = o.value("id").toString();
			r.downloads = qint64(o.value("downloads").toDouble());
			r.likes = o.value("likes").toInt();
			r.createdAt = o.value("createdAt").toString();
			r.lastModified = o.value("lastModified").toString();
			r.pipeline = o.value("pipeline_tag").toString();
			for (const auto& t : o.value("tags").toArray())
				r.tags << t.toString();
			out << r;
		}
		emit searchDone(out, {});
	});
}

void PdHfClient::listFiles(const QString& repo) {
	const QUrl url(kApi + "/api/models/" + repo + "/tree/main?recursive=true");
	QNetworkReply* reply = m_net.get(request(url));
	connect(reply, &QNetworkReply::finished, this, [this, reply, repo] {
		reply->deleteLater();
		QList<PdHfFile> out;
		if (reply->error() != QNetworkReply::NoError) {
			emit filesDone(repo, out, reply->errorString());
			return;
		}
		for (const auto& v : QJsonDocument::fromJson(reply->readAll()).array()) {
			const auto o = v.toObject();
			if (o.value("type").toString() != "file")
				continue;
			PdHfFile f;
			f.path = o.value("path").toString();
			const auto lfs = o.value("lfs").toObject();
			f.size = qint64(lfs.isEmpty() ? o.value("size").toDouble() : lfs.value("size").toDouble());
			out << f;
		}
		emit filesDone(repo, out, {});
	});
}

void PdHfClient::fetchReadme(const QString& repo) {
	QNetworkReply* reply = m_net.get(request(resolveUrl(repo, "README.md")));
	connect(reply, &QNetworkReply::finished, this, [this, reply, repo] {
		reply->deleteLater();
		QString md = reply->error() == QNetworkReply::NoError ? QString::fromUtf8(reply->readAll()) : QString();
		// drop YAML front matter
		if (md.startsWith("---")) {
			const auto end = md.indexOf("\n---", 3);
			if (end > 0)
				md = md.mid(end + 4);
		}
		emit readmeDone(repo, cleanModelCard(md));
	});
}

PdHfQuery PdHfClient::parseQuery(const QString& typed) {
	const auto ci = QRegularExpression::CaseInsensitiveOption;
	static const QRegularExpression linkRe(
		QStringLiteral("^(?:https?://)?(?:www\\.)?(?:huggingface\\.co|hf\\.co)/([^/\\s]+)/([^/\\s?#:]+)"
					   "(?:/(?:resolve|blob|tree)/[^/\\s]+/([^\\s?#]+))?(?::([^\\s/]+))?\\S*$"),
		ci);
	static const QRegularExpression repoRe(QStringLiteral("^([\\w.-]+)/([\\w.-]+)(?::([\\w.-]+))?$"));
	static const QString quant =
		QStringLiteral("(?:UD-)?(?:I?Q\\d(?:_[A-Z0-9]+)*|TQ\\d_\\d|BF16|F16|F32|MXFP4(?:_MOE)?)");
	static const QRegularExpression wholeRe("^" + quant + "$", ci);
	static const QRegularExpression tailRe("^(.+?)[-_.](" + quant + ")$", ci);
	static const QRegularExpression fileRe(QStringLiteral("(?:-\\d{5}-of-\\d{5})?\\.gguf$"), ci);

	PdHfQuery q;
	// takes the version out of a word; what is left is part of the model's name
	auto takeQuant = [&q](QString word) {
		word.remove(fileRe);
		if (wholeRe.match(word).hasMatch()) {
			q.quant = word.toUpper();
			return QString();
		}
		if (const auto m = tailRe.match(word); m.hasMatch()) {
			q.quant = m.captured(2).toUpper();
			return m.captured(1);
		}
		return word;
	};
	const QString all = typed.trimmed();
	if (const auto m = linkRe.match(all); m.hasMatch()) {
		q.author = m.captured(1);
		q.text = m.captured(2);
		for (const QString& part : QUrl::fromPercentEncoding(m.captured(3).toUtf8()).split('/', Qt::SkipEmptyParts))
			takeQuant(part);
		takeQuant(m.captured(4));
		return q;
	}
	if (const auto m = repoRe.match(all); m.hasMatch()) {
		q.author = m.captured(1);
		q.text = m.captured(2);
		takeQuant(m.captured(3));
		return q;
	}
	QStringList words;
	for (const QString& w : all.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts))
		if (const QString rest = takeQuant(w); !rest.isEmpty())
			words << rest;
	q.text = words.join(' ');
	return q;
}

int PdHfClient::quantMatch(const QString& name, const QString& wanted) {
	QString n = name.toUpper();
	if (!wanted.startsWith(QLatin1String("UD-")) && n.startsWith(QLatin1String("UD-")))
		n.remove(0, 3);
	return n == wanted ? 2 : n.startsWith(wanted + '_') ? 1 : 0;
}

QString PdHfClient::kindName(PdHfGroup::Kind k) {
	switch (k) {
	case PdHfGroup::Kind::Quant:
		return QStringLiteral("Model");
	case PdHfGroup::Kind::Table:
		return QStringLiteral("Lookup tables (engram) · replace the quant's last part, via --ple");
	case PdHfGroup::Kind::Mtp:
		return QStringLiteral("MTP draft heads · optional, faster replies (speculative decoding)");
	case PdHfGroup::Kind::Projector:
		return QStringLiteral("Vision projectors · optional, let the model read images");
	case PdHfGroup::Kind::Other:
		return QStringLiteral("Other · not needed to run the model");
	}
	return {};
}

QList<PdHfGroup> PdHfClient::groupFiles(const QList<PdHfFile>& files) {
	static const QRegularExpression quantRe(
		QStringLiteral("((?:UD-)?(?:IQ\\d_[A-Z]+|Q\\d_K(?:_[A-Z]+)?|Q\\d_\\d|BF16|F16|F32|MXFP4(?:_MOE)?|TQ\\d_\\d))"),
		QRegularExpression::CaseInsensitiveOption);
	static const QRegularExpression splitRe(QStringLiteral("-\\d{5}-of-\\d{5}\\.gguf$"));

	QMap<QString, PdHfGroup> groups;
	for (const auto& f : files) {
		const QString lower = f.path.toLower();
		if (!lower.endsWith(".gguf") && !lower.endsWith(".gguf_file"))
			continue;
		const QString fileName = f.path.section('/', -1);
		const QString dir = f.path.contains('/') ? f.path.section('/', 0, -2) : QString();
		PdHfGroup::Kind kind = PdHfGroup::Kind::Quant;
		QString name;
		if (fileName.contains("mmproj", Qt::CaseInsensitive)) {
			kind = PdHfGroup::Kind::Projector;
			name = fileName;
		} else if (lower.endsWith(".gguf_file")) {
			kind = fileName.contains("imatrix", Qt::CaseInsensitive) ? PdHfGroup::Kind::Other
																	  : PdHfGroup::Kind::Table;
			name = fileName;
		} else if (dir.compare("MTP", Qt::CaseInsensitive) == 0 || fileName.startsWith("mtp-", Qt::CaseInsensitive)) {
			kind = PdHfGroup::Kind::Mtp;
			name = fileName;
		} else if (!dir.isEmpty()) {
			name = dir.section('/', -1);
		} else {
			QString stem = fileName;
			stem.remove(splitRe);
			const auto m = quantRe.match(stem);
			name = m.hasMatch() ? m.captured(1).toUpper().replace("UD-", "UD-") : stem;
			if (fileName.contains("imatrix", Qt::CaseInsensitive))
				kind = PdHfGroup::Kind::Other;
		}
		const QString key = QString::number(int(kind)) + "|" + name;
		PdHfGroup& g = groups[key];
		g.kind = kind;
		g.name = name;
		g.files << f;
		g.totalBytes += f.size;
	}
	QList<PdHfGroup> out = groups.values();
	for (auto& g : out)
		std::sort(g.files.begin(), g.files.end(), [](const PdHfFile& a, const PdHfFile& b) { return a.path < b.path; });
	std::sort(out.begin(), out.end(), [](const PdHfGroup& a, const PdHfGroup& b) {
		if (a.kind != b.kind)
			return int(a.kind) < int(b.kind);
		return a.totalBytes < b.totalBytes;
	});
	return out;
}

QString PdHfClient::cleanModelCard(const QString& markdown) {
	QString md = markdown;
	auto rx = [](const char* p) {
		return QRegularExpression(QString::fromLatin1(p),
								  QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
	};
	// keep fenced code blocks untouched
	QStringList code;
	static const QRegularExpression fence(QStringLiteral("```.*?```"), QRegularExpression::DotMatchesEverythingOption);
	for (auto it = fence.globalMatch(md); it.hasNext();)
		code << it.next().captured(0);
	for (int i = 0; i < code.size(); ++i)
		md.replace(code[i], QStringLiteral("@@PDCODE%1@@").arg(i));

	md.remove(rx(R"rx(<!--.*?-->)rx"));
	md.remove(rx(R"rx(<img[^>]*>)rx"));							// remote images can't load here
	md.remove(rx(R"rx(!\[[^\]]*\]\([^)]*\))rx"));				// markdown images
	md.replace(rx(R"rx(<a[^>]*href="([^"]*)"[^>]*>\s*(.*?)\s*</a>)rx"), QStringLiteral(R"([\2](\1))"));
	md.remove(rx(R"rx(\[\s*\]\([^)]*\))rx"));					// links left empty by removed badges
	md.replace(rx(R"rx(</?(em|i)>)rx"), QStringLiteral("*"));
	md.replace(rx(R"rx(</?(strong|b)>)rx"), QStringLiteral("**"));
	md.replace(rx(R"rx(<li[^>]*>\s*)rx"), QStringLiteral("\n- "));
	md.replace(rx(R"rx(<br\s*/?>)rx"), QStringLiteral("  \n"));
	md.replace(rx(R"rx(</?(p|div|ul|ol|center|span|h\d|table|thead|tbody|tr)[^>]*>)rx"), QStringLiteral("\n"));
	md.replace(rx(R"rx(<t[dh][^>]*>)rx"), QStringLiteral(" "));
	md.remove(rx("</?[a-z][^>]*>"));				   // anything else
	// tidy whitespace: indented HTML would otherwise turn into code blocks
	QStringList lines;
	for (QString line : md.split('\n')) {
		if (!line.startsWith(QLatin1String("@@PDCODE")))
			line = line.trimmed().startsWith('-') || line.trimmed().startsWith('#') ? line.trimmed() : line;
		if (line.trimmed().isEmpty() && (lines.isEmpty() || lines.last().isEmpty()))
			continue;
		lines << (line.trimmed().isEmpty() ? QString() : (line.startsWith("    ") ? line.trimmed() : line));
	}
	md = lines.join('\n').trimmed();
	for (int i = 0; i < code.size(); ++i)
		md.replace(QStringLiteral("@@PDCODE%1@@").arg(i), code[i]);
	return md;
}
