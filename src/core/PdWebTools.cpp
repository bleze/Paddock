#include "core/PdWebTools.h"

#include "core/PdVersion.h"
#include "core/PdWebPolicy.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QLocalSocket>
#include <QEventLoop>
#include <QFileInfo>
#include <QHostAddress>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringDecoder>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cstdio>
#include <string>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace PdWebTools {

QString configPath() {
	return QDir::homePath() + QStringLiteral("/.paddock/mcp-web.json");
}

bool writeConfig(QString* error) {
	// Pages can be slow, so a call may take up to a minute.
	const QJsonObject web{{"command", QDir::toNativeSeparators(QCoreApplication::applicationFilePath())},
						  {"args", QJsonArray{QString::fromLatin1(kMcpFlag)}},
						  {"timeout_ms", 60000}};
	const QByteArray json = QJsonDocument(QJsonObject{{"mcpServers", QJsonObject{{"web", web}}}}).toJson();
	QDir().mkpath(QFileInfo(configPath()).absolutePath());
	QSaveFile f(configPath());
	if (!f.open(QIODevice::WriteOnly) || f.write(json) != json.size() || !f.commit()) {
		if (error)
			*error = QStringLiteral("Could not write %1: %2").arg(QDir::toNativeSeparators(configPath()), f.errorString());
		return false;
	}
	return true;
}

// ---- HTML to text ----

namespace {

QString decodeEntities(const QString& s) {
	static const QHash<QString, QString> named{
		{"amp", "&"},	  {"lt", "<"},		{"gt", ">"},	   {"quot", "\""},	  {"apos", "'"},
		{"nbsp", " "},	  {"mdash", "—"},	{"ndash", "–"},	   {"hellip", "…"},	  {"copy", "©"},
		{"reg", "®"},	  {"trade", "™"},	{"rsquo", "’"},	   {"lsquo", "‘"},	  {"rdquo", "”"},
		{"ldquo", "“"},	  {"laquo", "«"},	{"raquo", "»"},	   {"middot", "·"},	  {"bull", "•"},
		{"euro", "€"},	  {"times", "×"},	{"deg", "°"},	   {"shy", ""},		  {"zwj", ""},
		{"zwnj", ""},	  {"ensp", " "},	{"emsp", " "},	   {"thinsp", " "},	  {"larr", "←"},
		{"rarr", "→"},	  {"aelig", "æ"},	{"oslash", "ø"},   {"aring", "å"},	  {"AElig", "Æ"},
		{"Oslash", "Ø"},  {"Aring", "Å"},	{"auml", "ä"},	   {"ouml", "ö"},	  {"uuml", "ü"},
		{"Auml", "Ä"},	  {"Ouml", "Ö"},	{"Uuml", "Ü"},	   {"szlig", "ß"},	  {"eacute", "é"},
		{"egrave", "è"},  {"aacute", "á"},	{"agrave", "à"},   {"ccedil", "ç"},	  {"ntilde", "ñ"},
	};
	static const QRegularExpression re(QStringLiteral("&(#[0-9]{1,7}|#[xX][0-9a-fA-F]{1,6}|[A-Za-z]{2,8});"));
	QString out;
	out.reserve(s.size());
	qsizetype last = 0;
	for (auto it = re.globalMatch(s); it.hasNext();) {
		const auto m = it.next();
		out += QStringView(s).mid(last, m.capturedStart() - last);
		const QString e = m.captured(1);
		QString rep;
		if (e.startsWith('#')) {
			bool ok = false;
			const uint cp = (e.size() > 1 && (e[1] == 'x' || e[1] == 'X')) ? e.mid(2).toUInt(&ok, 16) : e.mid(1).toUInt(&ok);
			if (ok && cp > 0 && cp <= 0x10FFFF)
				rep = QString::fromUcs4(reinterpret_cast<const char32_t*>(&cp), 1);
		} else if (const auto n = named.constFind(e); n != named.constEnd()) {
			rep = n.value();
		} else {
			rep = m.captured(0); // unknown: leave as is
		}
		out += rep;
		last = m.capturedEnd();
	}
	out += QStringView(s).mid(last);
	return out;
}

QString collapse(const QString& text) {
	QStringList lines;
	bool blank = false;
	static const QRegularExpression spaces(QStringLiteral("[ \\t\\x{00A0}\\x{2000}-\\x{200B}]+"));
	for (QString l : text.split('\n')) {
		l.replace(spaces, QStringLiteral(" "));
		l = l.trimmed();
		if (l.isEmpty() || l == QLatin1String("-")) {
			if (!blank && !lines.isEmpty())
				lines << QString();
			blank = true;
			continue;
		}
		blank = false;
		lines << l;
	}
	while (!lines.isEmpty() && lines.last().isEmpty())
		lines.removeLast();
	return lines.join('\n');
}

} // namespace

// a tag's attributes, where quoted values may contain ">"
#define ATTRS "(?:[^>\"']|\"[^\"]*\"|'[^']*')*"

QString htmlToText(const QString& html, QString* title) {
	QString s = html;
	static const QRegularExpression titleRe(QStringLiteral("<title[^>]*>(.*?)</title>"),
											QRegularExpression::CaseInsensitiveOption |
												QRegularExpression::DotMatchesEverythingOption);
	if (title) {
		const auto m = titleRe.match(s);
		*title = m.hasMatch() ? collapse(decodeEntities(m.captured(1))).replace('\n', ' ') : QString();
	}
	using RO = QRegularExpression;
	const auto opts = RO::CaseInsensitiveOption | RO::DotMatchesEverythingOption;
	// drop what is not text
	static const RO comments(QStringLiteral("<!--.*?-->"), opts);
	static const RO dropBlocks(
		QStringLiteral("<(script|style|noscript|svg|head|nav|footer|template|iframe|object|canvas|select)\\b.*?</\\1\\s*>"), opts);
	s.remove(comments);
	s.remove(dropBlocks);
	// the page's own content when it marks it, without menus, sidebars and language lists
	for (const char* el : {"main", "article"}) {
		const RO open(QStringLiteral("<%1\\b" ATTRS ">").arg(QLatin1String(el)), opts);
		const auto m = open.match(s);
		const qsizetype end = s.lastIndexOf(QStringLiteral("</%1").arg(QLatin1String(el)), -1, Qt::CaseInsensitive);
		if (m.hasMatch() && end > m.capturedEnd()) {
			const QString inner = s.mid(m.capturedEnd(), end - m.capturedEnd());
			if (inner.size() > 500) {
				s = inner;
				break;
			}
		}
	}
	static const RO navLists(QStringLiteral("<(ul|ol)\\b[^>]*class=\"[^\"]*(menu|nav|interlanguage|vector-menu|"
											"language|dropdown|toc)[^\"]*\"[^>]*>.*?</\\1\\s*>"),
							 opts);
	s.remove(navLists);
	// structure as line breaks, headings and list markers
	for (int lvl = 1; lvl <= 6; ++lvl)
		s.replace(RO(QStringLiteral("<h%1\\b" ATTRS ">").arg(lvl), opts), "\n\n" + QString(lvl, '#') + ' ');
	static const RO li(QStringLiteral("<li\\b" ATTRS ">"), opts);
	s.replace(li, QStringLiteral("\n- "));
	static const RO cell(QStringLiteral("</t[dh]\\s*>"), opts);
	s.replace(cell, QStringLiteral(" | "));
	static const RO block(QStringLiteral("</?(p|div|br|tr|table|ul|ol|dl|dt|dd|section|article|main|header|aside|"
										 "blockquote|pre|figure|figcaption|form|hr|h[1-6])\\b" ATTRS ">"),
						  opts);
	s.replace(block, QStringLiteral("\n"));
	static const RO tag(QStringLiteral("<[!/?]?[A-Za-z]" ATTRS ">"), opts);
	s.remove(tag);
	return collapse(decodeEntities(s));
}

// ---- network ----

namespace {

const char* kUserAgent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) Paddock/" PD_VERSION_STRING;
constexpr qint64 kMaxDownload = 5 * 1024 * 1024;

// a public address only: the model must not reach this PC, the LAN or the llama-server itself
bool publicHost(const QString& host, QString* why) {
	QHostAddress literal;
	QList<QHostAddress> addrs;
	if (literal.setAddress(host)) {
		addrs << literal;
	} else {
		const QHostInfo info = QHostInfo::fromName(host);
		if (info.error() != QHostInfo::NoError || info.addresses().isEmpty()) {
			*why = QStringLiteral("Could not resolve %1").arg(host);
			return false;
		}
		addrs = info.addresses();
	}
	for (QHostAddress a : addrs) {
		bool v4 = false;
		const quint32 ip4 = a.toIPv4Address(&v4); // also unwraps ::ffff:a.b.c.d
		if (v4)
			a = QHostAddress(ip4);
		// isGlobal() alone counts 10/8, 172.16/12 and 192.168/16 as global; 100.64/10 is carrier NAT
		const bool cgnat = v4 && (ip4 & 0xFFC00000u) == 0x64400000u;
		if (!a.isGlobal() || a.isPrivateUse() || cgnat || (v4 && ip4 == 0)) {
			*why = QStringLiteral("%1 is a local or private address; only public sites can be fetched").arg(host);
			return false;
		}
	}
	return true;
}

struct Fetched {
	QByteArray body;
	QString contentType;
	QUrl finalUrl;
	QString error;
	bool truncated = false;
	bool blocked = false; // by the site rules (error says why)
};

// The Paddock window decides; Block when it isn't open or nobody answers within 45 s (llama-server gives
// a tool call 60 s).
bool askUser(const QString& host, const QUrl& url, QString* why) {
	QLocalSocket s;
	s.connectToServer(PdWebActivity::askServerName());
	if (!s.waitForConnected(1500)) {
		*why = QStringLiteral("new sites need your OK, and Paddock isn't open to ask");
		return false;
	}
	s.write(QJsonDocument(QJsonObject{{"host", host}, {"url", url.toString()}}).toJson(QJsonDocument::Compact) + '\n');
	s.flush();
	QByteArray buf;
	QElapsedTimer t;
	t.start();
	while (!buf.contains('\n') && t.elapsed() < 45000 && s.state() == QLocalSocket::ConnectedState)
		if (s.waitForReadyRead(500))
			buf += s.readAll();
	const QJsonObject r = QJsonDocument::fromJson(buf.trimmed()).object();
	if (r.isEmpty()) {
		*why = QStringLiteral("nobody answered Paddock's question in time");
		return false;
	}
	*why = r.value("why").toString();
	return r.value("allow").toBool();
}

// the site rules for one address; Block and Ask come back for the caller to act on
PdWebPolicy::Decision siteRule(const QUrl& url, QString* why) {
	const auto d = PdWebPolicy::load().decide(url.host().toLower());
	if (d.verdict == PdWebPolicy::Verdict::Block)
		*why = d.rule.isEmpty() ? QStringLiteral("only allowed sites may be opened")
								: QStringLiteral("by your rule \"%1\"").arg(d.rule);
	return d;
}

// GET (or POST with form data), following up to 5 redirects and checking every hop's address
Fetched download(QNetworkAccessManager& nam, QUrl url, const QByteArray& form = {}, bool rules = true) {
	Fetched f;
	for (int hop = 0; hop < 6; ++hop) {
		if (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https")) {
			f.error = QStringLiteral("Only http and https addresses can be fetched");
			return f;
		}
		// rules first, so a blocked name isn't even looked up; then the address; then, if the rules say so,
		// the question (never about a local address). Checked again at every redirect.
		auto verdict = PdWebPolicy::Verdict::Allow;
		if (rules) {
			verdict = siteRule(url, &f.error).verdict;
			if (verdict == PdWebPolicy::Verdict::Block) {
				f.blocked = true;
				f.finalUrl = url;
				return f;
			}
		}
		if (!publicHost(url.host(), &f.error)) {
			f.blocked = !f.error.startsWith(QLatin1String("Could not resolve")); // a local address is a block
			f.finalUrl = url;
			return f;
		}
		if (verdict == PdWebPolicy::Verdict::Ask && !askUser(url.host().toLower(), url, &f.error)) {
			f.blocked = true;
			f.finalUrl = url;
			return f;
		}
		QNetworkRequest req(url);
		req.setHeader(QNetworkRequest::UserAgentHeader, QString::fromLatin1(kUserAgent));
		req.setRawHeader("Accept", "text/html,application/xhtml+xml,text/plain;q=0.9,*/*;q=0.5");
		req.setRawHeader("Accept-Language", "en,*;q=0.5");
		req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
		req.setTransferTimeout(25000);
		QNetworkReply* reply;
		if (form.isEmpty()) {
			reply = nam.get(req);
		} else {
			req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
			reply = nam.post(req, form);
		}
		QEventLoop loop;
		QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] {
			if (reply->bytesAvailable() + f.body.size() > kMaxDownload) {
				f.body += reply->read(kMaxDownload - f.body.size());
				f.truncated = true;
				reply->abort();
			}
		});
		QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
		loop.exec();
		if (!f.truncated)
			f.body += reply->readAll();
		const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const QUrl target = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
		f.contentType = reply->header(QNetworkRequest::ContentTypeHeader).toString();
		const auto err = reply->error();
		const QString errText = reply->errorString();
		reply->deleteLater();
		if (http >= 300 && http < 400 && target.isValid()) {
			url = url.resolved(target);
			f.body.clear();
			f.truncated = false;
			continue;
		}
		f.finalUrl = url;
		if (f.truncated)
			return f;
		if (http >= 400) {
			f.error = QStringLiteral("The site answered HTTP %1").arg(http);
			return f;
		}
		if (err != QNetworkReply::NoError)
			f.error = errText;
		return f;
	}
	f.error = QStringLiteral("Too many redirects");
	return f;
}

QString decodeBody(const Fetched& f) {
	static const QRegularExpression cs(QStringLiteral("charset=\"?([A-Za-z0-9._-]+)"),
									   QRegularExpression::CaseInsensitiveOption);
	const auto m = cs.match(f.contentType);
	if (m.hasMatch()) {
		QStringDecoder dec(m.captured(1).toLatin1().constData());
		if (dec.isValid())
			return dec.decode(f.body);
	}
	if (f.contentType.contains(QLatin1String("html"), Qt::CaseInsensitive)) {
		QStringDecoder dec = QStringDecoder::decoderForHtml(f.body);
		if (dec.isValid())
			return dec.decode(f.body);
	}
	return QString::fromUtf8(f.body);
}

struct ToolResult {
	QString text;
	bool error = false;
};

ToolResult fetchTool(QNetworkAccessManager& nam, const QJsonObject& args) {
	QString addr = args.value("url").toString().trimmed();
	if (addr.isEmpty())
		return {QStringLiteral("Missing url"), true};
	if (!addr.contains(QLatin1String("://")))
		addr.prepend(QStringLiteral("https://"));
	const QUrl url(addr);
	if (!url.isValid() || url.host().isEmpty())
		return {QStringLiteral("Not a valid address: %1").arg(addr), true};
	const int maxLen = std::clamp(args.value("max_length").toInt(8000), 500, 50000);
	const int start = std::max(0, args.value("start_index").toInt(0));

	const Fetched f = download(nam, url);
	const QString host = (f.finalUrl.isValid() ? f.finalUrl : url).host();
	const QString via = host.compare(url.host(), Qt::CaseInsensitive) != 0
							  ? QStringLiteral("redirected from %1").arg(url.host())
							  : QString();
	if (f.blocked) {
		PdWebActivity::append("fetch", url.toString(), host, "blocked", f.error);
		return {QStringLiteral("Paddock blocked %1 (%2). The user decides which sites may be "
							   "opened; don't try it again, find another source or answer without it.")
					.arg(host, f.error),
				true};
	}
	if (!f.error.isEmpty()) {
		PdWebActivity::append("fetch", url.toString(), host, "failed", f.error);
		return {QStringLiteral("Could not fetch %1: %2").arg(url.toString(), f.error), true};
	}
	PdWebActivity::append("fetch", url.toString(), host, "ok", via, f.body.size());
	const QString type = f.contentType.section(';', 0, 0).trimmed().toLower();
	QString title, text;
	if (type.isEmpty() || type.contains(QLatin1String("html")) || type.contains(QLatin1String("xml"))) {
		text = htmlToText(decodeBody(f), &title);
	} else if (type.startsWith(QLatin1String("text/")) || type.contains(QLatin1String("json")) ||
			   type.contains(QLatin1String("javascript"))) {
		text = decodeBody(f);
	} else {
		return {QStringLiteral("%1 is %2, which can't be read as text").arg(f.finalUrl.toString(), type), true};
	}
	if (start >= text.size() && start > 0)
		return {QStringLiteral("start_index %1 is past the end (%2 characters)").arg(start).arg(text.size()), true};
	QString out;
	if (!title.isEmpty())
		out += QStringLiteral("Title: %1\n").arg(title);
	out += QStringLiteral("URL: %1\n\n").arg(f.finalUrl.toString());
	out += text.mid(start, maxLen);
	if (start + maxLen < text.size())
		out += QStringLiteral("\n\n[Showing characters %1–%2 of %3. Call web_fetch again with start_index=%2 for more.]")
				   .arg(start)
				   .arg(start + maxLen)
				   .arg(text.size());
	else if (f.truncated)
		out += QStringLiteral("\n\n[The page was larger than 5 MB; only the start was read.]");
	return {out, false};
}

ToolResult searchTool(QNetworkAccessManager& nam, const QJsonObject& args) {
	const QString query = args.value("query").toString().trimmed();
	if (query.isEmpty())
		return {QStringLiteral("Missing query"), true};
	const int maxResults = std::clamp(args.value("max_results").toInt(8), 1, 20);
	const QString ddg = QStringLiteral("html.duckduckgo.com");
	if (!PdWebPolicy::load().searches) {
		PdWebActivity::append("search", query, ddg, "blocked", QStringLiteral("web search is turned off"));
		return {QStringLiteral("Web search is turned off in Paddock. Answer without it, or fetch a page whose "
							   "address you know."),
				true};
	}
	QUrlQuery form;
	form.addQueryItem(QStringLiteral("q"), query);
	// the search switch governs DuckDuckGo, not the site lists
	const Fetched f = download(nam, QUrl(QStringLiteral("https://html.duckduckgo.com/html/")),
							   form.toString(QUrl::FullyEncoded).toUtf8(), false);
	if (!f.error.isEmpty()) {
		PdWebActivity::append("search", query, ddg, "failed", f.error);
		return {QStringLiteral("Search failed: %1").arg(f.error), true};
	}
	const QString html = decodeBody(f);

	using RO = QRegularExpression;
	const auto opts = RO::CaseInsensitiveOption | RO::DotMatchesEverythingOption;
	static const RO linkRe(QStringLiteral("class=\"result__a\"[^>]*href=\"([^\"]+)\"[^>]*>(.*?)</a>"), opts);
	static const RO snippetRe(QStringLiteral("class=\"result__snippet\"[^>]*>(.*?)</a>"), opts);
	QStringList results;
	const QStringList blocks = html.split(QStringLiteral("class=\"result__title\""));
	for (qsizetype i = 1; i < blocks.size() && results.size() < maxResults; ++i) {
		const auto l = linkRe.match(blocks[i]);
		if (!l.hasMatch())
			continue;
		QString href = decodeEntities(l.captured(1));
		if (href.startsWith(QLatin1String("//")))
			href.prepend(QStringLiteral("https:"));
		QUrl u(href);
		if (u.host().endsWith(QLatin1String("duckduckgo.com"))) {
			if (u.path() == QLatin1String("/y.js"))
				continue; // an ad
			const QString real = QUrlQuery(u).queryItemValue(QStringLiteral("uddg"), QUrl::FullyDecoded);
			if (!real.isEmpty())
				u = QUrl(real);
		}
		const QString t = htmlToText(l.captured(2)).replace('\n', ' ');
		const auto sm = snippetRe.match(blocks[i]);
		const QString snip = sm.hasMatch() ? htmlToText(sm.captured(1)).replace('\n', ' ') : QString();
		results << QStringLiteral("%1. %2\n   %3%4")
					   .arg(results.size() + 1)
					   .arg(t, u.toString(), snip.isEmpty() ? QString() : "\n   " + snip);
	}
	PdWebActivity::append("search", query, ddg, "ok",
						  results.size() == 1 ? QStringLiteral("1 result")
											  : QStringLiteral("%1 results").arg(results.size()),
						  f.body.size());
	if (results.isEmpty()) {
		if (html.contains(QLatin1String("anomaly"), Qt::CaseInsensitive) ||
			html.contains(QLatin1String("captcha"), Qt::CaseInsensitive))
			return {QStringLiteral("DuckDuckGo is limiting requests from this PC right now; try again in a minute."), true};
		return {QStringLiteral("No results for \"%1\".").arg(query), false};
	}
	return {QStringLiteral("Results for \"%1\" (DuckDuckGo):\n\n%2\n\nUse web_fetch to read a page.")
				.arg(query, results.join(QStringLiteral("\n\n"))),
			false};
}

QJsonArray toolList() {
	auto prop = [](const char* type, const char* desc) {
		return QJsonObject{{"type", type}, {"description", desc}};
	};
	return {
		QJsonObject{
			{"name", "search"},
			{"description", "Search the web with DuckDuckGo. Returns titles, addresses and short snippets; use "
							"the fetch tool to read a result in full. Use it for recent events, facts you are "
							"unsure of, documentation and anything after your training data."},
			{"inputSchema",
			 QJsonObject{{"type", "object"},
						 {"properties", QJsonObject{{"query", prop("string", "What to search for")},
													{"max_results", prop("integer", "How many results, 1-20 (default 8)")}}},
						 {"required", QJsonArray{"query"}}}},
		},
		QJsonObject{
			{"name", "fetch"},
			{"description", "Fetch a public web page and return its text (HTML is turned into plain text). Long "
							"pages come in parts: call again with start_index to continue."},
			{"inputSchema",
			 QJsonObject{{"type", "object"},
						 {"properties",
						  QJsonObject{{"url", prop("string", "The http or https address")},
									  {"max_length", prop("integer", "Characters to return (default 8000, max 50000)")},
									  {"start_index", prop("integer", "Character to start at, for the next part (default 0)")}}},
						 {"required", QJsonArray{"url"}}}},
		},
	};
}

// ---- stdio ----

bool readLine(std::string* line) {
	line->clear();
#ifdef Q_OS_WIN
	// a GUI-subsystem exe: talk to the pipe handles llama-server gave us directly, not the C runtime
	static HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
	char c;
	DWORD got = 0;
	while (ReadFile(in, &c, 1, &got, nullptr) && got == 1) {
		if (c == '\n')
			return true;
		*line += c;
	}
	return !line->empty();
#else
	int c;
	while ((c = std::fgetc(stdin)) != EOF) {
		if (c == '\n')
			return true;
		*line += char(c);
	}
	return !line->empty();
#endif
}

void writeLine(const QJsonObject& msg) {
	const QByteArray out = QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n';
#ifdef Q_OS_WIN
	static HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
	DWORD written = 0;
	WriteFile(h, out.constData(), DWORD(out.size()), &written, nullptr);
#else
	std::fwrite(out.constData(), 1, size_t(out.size()), stdout);
	std::fflush(stdout);
#endif
}

} // namespace

int runMcpServer() {
	QNetworkAccessManager nam;
	std::string line;
	while (readLine(&line)) {
		const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(line).trimmed());
		if (!doc.isObject())
			continue;
		const QJsonObject req = doc.object();
		const QString method = req.value("method").toString();
		if (!req.contains("id"))
			continue; // a notification (initialized, cancelled): nothing to answer
		const QJsonValue id = req.value("id");
		const QJsonObject params = req.value("params").toObject();
		auto reply = [&](const QJsonObject& result) {
			writeLine(QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}});
		};
		auto fail = [&](int code, const QString& message) {
			writeLine(QJsonObject{
				{"jsonrpc", "2.0"}, {"id", id}, {"error", QJsonObject{{"code", code}, {"message", message}}}});
		};
		if (method == QLatin1String("initialize")) {
			const QString version = params.value("protocolVersion").toString(QStringLiteral("2025-06-18"));
			reply({{"protocolVersion", version},
				   {"capabilities", QJsonObject{{"tools", QJsonObject{}}}},
				   {"serverInfo", QJsonObject{{"name", "paddock-web"}, {"version", PD_VERSION_STRING}}}});
		} else if (method == QLatin1String("ping")) {
			reply({});
		} else if (method == QLatin1String("tools/list")) {
			reply({{"tools", toolList()}});
		} else if (method == QLatin1String("tools/call")) {
			const QString name = params.value("name").toString();
			const QJsonObject args = params.value("arguments").toObject();
			ToolResult r;
			if (name == QLatin1String("search"))
				r = searchTool(nam, args);
			else if (name == QLatin1String("fetch"))
				r = fetchTool(nam, args);
			else {
				fail(-32602, QStringLiteral("Unknown tool: %1").arg(name));
				continue;
			}
			reply({{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", r.text}}}}, {"isError", r.error}});
		} else {
			fail(-32601, QStringLiteral("Method not found: %1").arg(method));
		}
	}
	return 0;
}

} // namespace PdWebTools
