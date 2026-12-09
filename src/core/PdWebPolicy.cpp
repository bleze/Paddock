#include "core/PdWebPolicy.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>

namespace {

QString paddockDir() {
	return QDir::homePath() + QStringLiteral("/.paddock");
}

QStringList cleanList(const QJsonValue& v) {
	QStringList out;
	for (const auto& e : v.toArray()) {
		const QString n = PdWebPolicy::normalize(e.toString());
		if (!n.isEmpty() && !out.contains(n))
			out << n;
	}
	return out;
}

} // namespace

QString PdWebPolicy::policyPath() {
	return paddockDir() + QStringLiteral("/web-policy.json");
}

QString PdWebPolicy::normalize(const QString& entry) {
	QString e = entry.trimmed().toLower();
	if (e.contains(QLatin1String("://")))
		e = QUrl(e).host();
	e = e.section('/', 0, 0);
	if (e.startsWith('[')) // [::1]:80
		e = e.section(']', 0, 0).mid(1);
	else if (e.count(':') == 1)
		e = e.section(':', 0, 0); // example.com:8080
	while (e.startsWith(QLatin1String("*.")) || e.startsWith('.'))
		e = e.mid(e.startsWith('*') ? 2 : 1);
	if (e.endsWith('.'))
		e.chop(1);
	static const QRegularExpression ok(QStringLiteral("^[a-z0-9]([a-z0-9-]*[a-z0-9])?(\\.[a-z0-9]([a-z0-9-]*[a-z0-9])?)*$"));
	if (QHostAddress(e).isNull() && !ok.match(e).hasMatch())
		return {};
	return e;
}

bool PdWebPolicy::matches(const QString& host, const QString& entry) {
	const QString h = host.toLower();
	return h == entry || h.endsWith(QLatin1Char('.') + entry);
}

PdWebPolicy::Decision PdWebPolicy::decide(const QString& host) const {
	// the most specific entry wins: allowing docs.example.com beats blocking example.com, and the other way round
	QString best;
	bool bestBlocks = false;
	for (const auto& e : blocked)
		if (matches(host, e) && e.size() >= best.size()) {
			best = e;
			bestBlocks = true;
		}
	for (const auto& e : allowed)
		if (matches(host, e) && e.size() > best.size()) {
			best = e;
			bestBlocks = false;
		}
	if (!best.isEmpty())
		return {bestBlocks ? Verdict::Block : Verdict::Allow, best};
	switch (unknown) {
	case Unknown::Ask:
		return {Verdict::Ask, {}};
	case Unknown::Block:
		return {Verdict::Block, {}};
	default:
		return {Verdict::Allow, {}};
	}
}

PdWebPolicy PdWebPolicy::load() {
	PdWebPolicy p;
	QFile f(policyPath());
	if (!f.open(QIODevice::ReadOnly))
		return p;
	const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
	const QString u = o.value("unknown").toString();
	p.unknown = u == QLatin1String("ask") ? Unknown::Ask : u == QLatin1String("block") ? Unknown::Block : Unknown::Allow;
	p.searches = o.value("searches").toBool(true);
	p.allowed = cleanList(o.value("allowed"));
	p.blocked = cleanList(o.value("blocked"));
	return p;
}

bool PdWebPolicy::save(QString* error) const {
	const char* u = unknown == Unknown::Ask ? "ask" : unknown == Unknown::Block ? "block" : "allow";
	QJsonObject o{{"unknown", u},
				  {"searches", searches},
				  {"allowed", QJsonArray::fromStringList(allowed)},
				  {"blocked", QJsonArray::fromStringList(blocked)}};
	QDir().mkpath(paddockDir());
	QSaveFile f(policyPath());
	const QByteArray json = QJsonDocument(o).toJson();
	if (!f.open(QIODevice::WriteOnly) || f.write(json) != json.size() || !f.commit()) {
		if (error)
			*error = f.errorString();
		return false;
	}
	return true;
}

void PdWebPolicy::allow(const QString& entry) {
	const QString n = normalize(entry);
	if (n.isEmpty())
		return;
	blocked.removeAll(n);
	if (!allowed.contains(n))
		allowed << n;
}

void PdWebPolicy::block(const QString& entry) {
	const QString n = normalize(entry);
	if (n.isEmpty())
		return;
	allowed.removeAll(n);
	if (!blocked.contains(n))
		blocked << n;
}

namespace PdWebActivity {

QString logPath() {
	return paddockDir() + QStringLiteral("/web-activity.jsonl");
}

void append(const QString& tool, const QString& asked, const QString& host, const QString& result,
			const QString& why, qint64 bytes) {
	QJsonObject o{{"t", QDateTime::currentDateTime().toString(Qt::ISODate)},
				  {"tool", tool},
				  {"asked", asked},
				  {"host", host},
				  {"result", result}};
	if (!why.isEmpty())
		o["why"] = why;
	if (bytes > 0)
		o["bytes"] = bytes;
	QDir().mkpath(paddockDir());
	QFile f(logPath());
	if (f.open(QIODevice::WriteOnly | QIODevice::Append))
		f.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
}

void trim() {
	QFile f(logPath());
	if (f.size() < 1024 * 1024 || !f.open(QIODevice::ReadOnly))
		return;
	QByteArray all = f.readAll();
	f.close();
	const qsizetype cut = all.indexOf('\n', all.size() - 512 * 1024);
	if (cut < 0)
		return;
	QSaveFile out(logPath());
	if (out.open(QIODevice::WriteOnly)) {
		out.write(all.mid(cut + 1));
		out.commit();
	}
}

QString askServerName() {
	// per Windows user, so two people on one PC don't answer each other's questions
	const QByteArray who = (qEnvironmentVariable("USERNAME") + qEnvironmentVariable("USERDOMAIN")).toUtf8();
	return QStringLiteral("paddock-web-ask-") +
		   QString::fromLatin1(QCryptographicHash::hash(who, QCryptographicHash::Sha256).toHex().left(16));
}

} // namespace PdWebActivity
