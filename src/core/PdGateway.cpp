#include "core/PdGateway.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QRandomGenerator>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>
#include <QUrlQuery>

#include <cstdlib>

namespace {
constexpr qsizetype kMaxHead = 64 * 1024;
constexpr qint64 kMaxBody = 512LL * 1024 * 1024;  // a request body held while the model loads
constexpr qint64 kParseBody = 64LL * 1024 * 1024; // bigger bodies: look for "model" without a full parse

QByteArray reasonPhrase(int status) {
	switch (status) {
	case 200:
		return "OK";
	case 400:
		return "Bad Request";
	case 401:
		return "Unauthorized";
	case 403:
		return "Forbidden";
	case 404:
		return "Not Found";
	case 409:
		return "Conflict";
	case 413:
		return "Payload Too Large";
	case 431:
		return "Request Header Fields Too Large";
	case 502:
		return "Bad Gateway";
	case 503:
		return "Service Unavailable";
	}
	return "Error";
}
} // namespace

struct PdGateway::Conn {
	QTcpSocket* client = nullptr;
	QTcpSocket* backend = nullptr;
	QByteArray buf; // received from the client, not yet sent on
	bool headDone = false;
	qsizetype headLen = 0;
	QByteArray method;
	QByteArray target; // request target: path and query
	QByteArray version;
	QList<QPair<QByteArray, QByteArray>> headers; // as sent
	qint64 contentLength = 0;
	bool chunked = false;
	bool sentContinue = false;
	bool routed = false;
	bool forwarded = false;
	bool connected = false; // to llama-server
	bool done = false;
	QString model; // what the request asked for
	QString want;  // model key it needs; empty = whatever is loaded
	QString sentTo; // model key it went to
	bool keepsLoaded = false; // counts as use of the model it went to
	bool loadOnly = false; // POST /models/load (Llama Chat's model picker): answered once the model is ready

	[[nodiscard]] QByteArray header(const QByteArray& name) const {
		for (const auto& h : headers)
			if (h.first.compare(name, Qt::CaseInsensitive) == 0)
				return h.second;
		return {};
	}
	[[nodiscard]] QString path() const {
		const qsizetype q = target.indexOf('?');
		return QString::fromLatin1(q < 0 ? target : target.left(q));
	}
};

PdGateway::PdGateway(QObject* parent) : QObject(parent), m_net(new QNetworkAccessManager(this)) {
	m_idleTimer.setInterval(15000);
	connect(&m_idleTimer, &QTimer::timeout, this, &PdGateway::checkIdle);
	m_idleTimer.start();
	connect(&m_pairTimer, &QTimer::timeout, this, [this] {
		// nobody answers, or whoever asked has gone
		const QDateTime now = QDateTime::currentDateTime();
		if (m_pairSince.secsTo(now) > 120 || m_pairSeen.secsTo(now) > 10)
			endPairing();
	});
}

PdGateway::~PdGateway() {
	close();
}

bool PdGateway::listen(const QString& host, int port, QString* error) {
	close();
	QHostAddress addr;
	const QString h = host.trimmed().toLower();
	if (h.isEmpty() || h == QLatin1String("localhost") || h == QLatin1String("127.0.0.1"))
		addr = QHostAddress::LocalHost;
	else if (h == QLatin1String("0.0.0.0"))
		addr = QHostAddress::AnyIPv4;
	else if (h == QLatin1String("::"))
		addr = QHostAddress::AnyIPv6;
	else if (!addr.setAddress(host.trimmed())) {
		if (error)
			*error = tr("\"%1\" is not an IP address.").arg(host);
		return false;
	}
	auto* srv = new QTcpServer(this);
	if (!srv->listen(addr, quint16(port))) {
		if (error)
			*error = srv->serverError() == QAbstractSocket::AddressInUseError
						 ? tr("Port %1 is already in use by another program.").arg(port)
						 : srv->errorString();
		delete srv;
		return false;
	}
	connect(srv, &QTcpServer::newConnection, this, &PdGateway::onNewConnection);
	m_servers << srv;
	m_host = host;
	m_port = port;
	return true;
}

void PdGateway::close() {
	for (auto* s : m_servers) {
		s->close();
		s->deleteLater();
	}
	m_servers.clear();
	for (Conn* c : QList<Conn*>(m_conns)) {
		if (c->client)
			c->client->abort();
		finish(c);
	}
	m_port = 0;
}

bool PdGateway::isListening() const {
	return !m_servers.isEmpty();
}

PdGateway::Backend PdGateway::backend() const {
	if (!m_ready.isEmpty())
		return Backend::Ready;
	return m_loadingKey.isEmpty() && !m_loadPending ? Backend::None : Backend::Loading;
}

void PdGateway::setBackendLoading(const QString& key) {
	m_routed = false;
	m_ready.clear();
	m_loadingKey = key;
	m_backendPort = 0;
}

void PdGateway::setBackendReady(quint16 port, const QString& key) {
	m_unloading.clear();
	m_routed = false;
	m_backendPort = port;
	m_ready.clear();
	m_ready.insert(key, {QString(), QDateTime::currentDateTime()});
	m_loadingKey.clear();
	m_lastKey = key;
	m_loadPending = false;
	m_lastActivity = QDateTime::currentDateTime();
	pump();
}

void PdGateway::setBackendGone(const QString& error) {
	m_unloading.clear();
	m_ready.clear();
	m_loadingKey.clear();
	m_lastKey.clear();
	m_backendPort = 0;
	if (!error.isEmpty()) {
		failWaiting(error);
		return;
	}
	if (!m_loadPending) // otherwise a switch is under way and the next model is about to start
		pump();
}

void PdGateway::setRouter(quint16 port) {
	if (!m_routed)
		m_ready.clear();
	m_routed = true;
	m_backendPort = port;
}

void PdGateway::setModelLoading(const QString& key) {
	m_loadingKey = key;
}

void PdGateway::setModelReady(const QString& key, const QString& routerId) {
	const bool had = m_ready.contains(key);
	m_ready.insert(key, {routerId, had ? m_ready.value(key).lastUse : QDateTime::currentDateTime()});
	if (m_loadingKey == key)
		m_loadingKey.clear();
	if (!had)
		m_lastKey = key;
	m_loadPending = false;
	m_lastActivity = QDateTime::currentDateTime();
	pump();
}

void PdGateway::setModelUnloading(const QString& key) {
	if (!m_unloading.contains(key))
		m_unloading << key;
	dropReady(key);
}

void PdGateway::setModelGone(const QString& key) {
	m_unloading.removeAll(key);
	dropReady(key);
}

void PdGateway::dropReady(const QString& key) {
	m_ready.remove(key);
	if (m_loadingKey == key)
		m_loadingKey.clear();
	if (m_lastKey == key) {
		m_lastKey.clear();
		QDateTime newest;
		for (auto it = m_ready.cbegin(); it != m_ready.cend(); ++it)
			if (!newest.isValid() || it->lastUse > newest) {
				newest = it->lastUse;
				m_lastKey = it.key();
			}
	}
	if (!m_loadPending)
		pump();
}

void PdGateway::failWaiting(const QString& error) {
	m_loadPending = false;
	for (Conn* c : QList<Conn*>(m_queue))
		replyError(c, 503, error);
}

void PdGateway::setArmed(bool armed, const QString& reason) {
	m_armed = armed;
	m_disarmReason = reason;
	if (!armed)
		pump();
}

void PdGateway::setHold(const QString& reason) {
	m_hold = reason;
	if (!reason.isEmpty())
		pump();
}

QString PdGateway::resolve(const QString& requested) const {
	const QString r = requested.trimmed().toLower();
	if (r.isEmpty())
		return {};
	for (const auto& m : m_models)
		if (m.names.contains(r))
			return m.key;
	// a short name is enough when only one model fits it: "gpt" for gpt-oss-20b
	if (r.size() < 3)
		return {};
	auto squash = [](QString x) { return x.remove(QRegularExpression(QStringLiteral("[^a-z0-9]"))); };
	const QString rs = squash(r);
	if (rs.isEmpty())
		return {};
	QString found;
	for (const auto& m : m_models) {
		bool hit = false;
		for (const QString& n : m.names)
			hit = hit || squash(n).contains(rs);
		if (!hit)
			continue;
		if (!found.isEmpty())
			return {}; // more than one: don't guess
		found = m.key;
	}
	return found;
}

namespace {
int effortRank(const QString& e) {
	static const QStringList order = {QStringLiteral("minimal"), QStringLiteral("low"), QStringLiteral("medium"),
									  QStringLiteral("high"), QStringLiteral("xhigh"), QStringLiteral("max")};
	return int(order.indexOf(e)); // -1: off, none or unknown
}
} // namespace

QString PdGateway::mapEffort(const QString& want, const QStringList& supported) {
	const QString w = want.trimmed().toLower();
	if (supported.contains(w))
		return w;
	if (w == QLatin1String("off") || w == QLatin1String("none"))
		return supported.contains(QLatin1String("off")) ? QStringLiteral("off") : QString();
	const int wr = effortRank(w);
	if (wr < 0)
		return {};
	QString best;
	int bestDist = 100;
	for (const QString& s : supported) {
		const int r = effortRank(s);
		if (r < 0)
			continue;
		const int d = std::abs(r - wr);
		if (d < bestDist || (d == bestDist && r > effortRank(best))) {
			best = s;
			bestDist = d;
		}
	}
	return best;
}

QByteArray PdGateway::applyEffort(const QByteArray& body, const QString& path, const PdGatewayModel& model,
								  QString* applied) {
	if (model.efforts.isEmpty() && !model.thinkingToggle)
		return body;
	const bool messages = path.endsWith(QLatin1String("/messages"));
	const bool chat = path.endsWith(QLatin1String("/chat/completions"));
	const bool responses = path.endsWith(QLatin1String("/responses"));
	if (!messages && !chat && !responses)
		return body;
	QJsonObject o = QJsonDocument::fromJson(body).object();
	if (o.isEmpty())
		return body;
	QString want;
	if (messages) {
		const QJsonObject oc = o.value("output_config").toObject();
		want = oc.value("effort").toString();
		const QJsonValue thinking = o.value("thinking");
		// Claude Code leaves "thinking" out when thinking is turned off, and always sends output_config
		if (thinking.toObject().value("type").toString() == QLatin1String("disabled") ||
			(thinking.isUndefined() && !oc.isEmpty()))
			want = QStringLiteral("off");
	} else if (chat) {
		want = o.value("reasoning_effort").toString();
	} else {
		want = o.value("reasoning").toObject().value("effort").toString();
	}
	if (want.isEmpty())
		return body;
	QJsonObject kw = o.value("chat_template_kwargs").toObject();
	if (kw.contains("reasoning_effort") || kw.contains("enable_thinking"))
		return body; // the client set it itself
	const bool off = want == QLatin1String("off") || want == QLatin1String("none");
	const QString level = mapEffort(want, model.efforts);
	if (!level.isEmpty()) {
		kw.insert("reasoning_effort", level);
	} else if (off && model.thinkingToggle) {
		kw.insert("enable_thinking", false);
	} else if (const QString lowest = mapEffort(QStringLiteral("minimal"), model.efforts); off && !lowest.isEmpty()) {
		kw.insert("reasoning_effort", lowest); // no way to turn thinking off: as little as it goes
	} else {
		return body;
	}
	o.insert("chat_template_kwargs", kw);
	// llama-server reads the client's own effort fields too and refuses a level the template doesn't have,
	// so they carry the mapped level, or go when thinking is off (the template value above says it)
	const QString sent = kw.value("reasoning_effort").toString();
	const bool keep = !sent.isEmpty() && sent != QLatin1String("off");
	if (messages) {
		QJsonObject oc = o.value("output_config").toObject();
		if (oc.contains("effort")) {
			if (keep)
				oc.insert("effort", sent);
			else
				oc.remove("effort");
			if (oc.isEmpty())
				o.remove("output_config");
			else
				o.insert("output_config", oc);
		}
	} else if (chat && o.contains("reasoning_effort")) {
		if (keep)
			o.insert("reasoning_effort", sent);
		else
			o.remove("reasoning_effort");
	} else if (responses) {
		QJsonObject r = o.value("reasoning").toObject();
		if (r.contains("effort")) {
			if (keep)
				r.insert("effort", sent);
			else
				r.remove("effort");
			if (r.isEmpty())
				o.remove("reasoning");
			else
				o.insert("reasoning", r);
		}
	}
	if (applied)
		*applied = kw.contains("reasoning_effort") ? kw.value("reasoning_effort").toString() : QStringLiteral("off");
	return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

void PdGateway::setPause(const QString& reason) {
	m_pause = reason;
	if (!reason.isEmpty())
		pump();
}

int PdGateway::requestsTo(const QString& key) const {
	int n = 0;
	for (const Conn* c : m_conns)
		n += c->sentTo == key && !c->done ? 1 : 0;
	return n;
}

int PdGateway::forwardedCount() const {
	int n = 0;
	for (const Conn* c : m_conns)
		n += c->forwarded && !c->done ? 1 : 0;
	return n;
}

void PdGateway::onNewConnection() {
	auto* srv = qobject_cast<QTcpServer*>(sender());
	if (!srv)
		return;
	while (QTcpSocket* sock = srv->nextPendingConnection()) {
		auto* c = new Conn;
		c->client = sock;
		m_conns << c;
		connect(sock, &QTcpSocket::readyRead, this, [this, c] { onClientData(c); });
		connect(sock, &QTcpSocket::disconnected, this, [this, c] { finish(c); });
	}
}

void PdGateway::onClientData(Conn* c) {
	if (c->done)
		return;
	c->buf += c->client->readAll();
	if (!c->headDone) {
		const qsizetype end = c->buf.indexOf("\r\n\r\n");
		if (end < 0) {
			if (c->buf.size() > kMaxHead)
				replyError(c, 431, tr("Request headers are too large."));
			return;
		}
		c->headDone = true;
		c->headLen = end + 4;
		const QList<QByteArray> lines = c->buf.left(end).split('\n');
		const QList<QByteArray> req = lines.value(0).trimmed().split(' ');
		if (req.size() < 3) {
			replyError(c, 400, tr("Malformed request."));
			return;
		}
		c->method = req[0];
		c->target = req[1];
		c->version = req[2];
		for (qsizetype i = 1; i < lines.size(); ++i) {
			const QByteArray line = lines[i].trimmed();
			const qsizetype colon = line.indexOf(':');
			if (colon > 0)
				c->headers.append({line.left(colon).trimmed(), line.mid(colon + 1).trimmed()});
		}
		c->contentLength = c->header("Content-Length").toLongLong();
		c->chunked = c->header("Transfer-Encoding").toLower().contains("chunked");
		if (c->contentLength > kMaxBody) {
			replyError(c, 413, tr("The request is too large."));
			return;
		}
		// curl and others wait for this before sending a big body; the gateway reads the body itself
		if (c->header("Expect").toLower() == "100-continue" && c->buf.size() == c->headLen) {
			c->client->write("HTTP/1.1 100 Continue\r\n\r\n");
			c->sentContinue = true;
		}
	}
	if (!c->routed) {
		if (!c->chunked && c->buf.size() < c->headLen + c->contentLength)
			return; // the body is still coming
		if (c->method == "POST" && c->contentLength > 0) {
			const QByteArray body = c->buf.mid(c->headLen, c->contentLength);
			if (body.size() <= kParseBody) {
				c->model = QJsonDocument::fromJson(body).object().value(QLatin1String("model")).toString();
			} else {
				static const QRegularExpression re(QStringLiteral(R"re((?<!\\)"model"\s*:\s*"([^"\\]{1,200})")re"));
				c->model = re.match(QString::fromUtf8(body.left(4 * 1024 * 1024))).captured(1);
			}
		}
		route(c);
		return;
	}
	if (c->connected && !c->buf.isEmpty()) {
		c->backend->write(c->buf);
		c->buf.clear();
	}
}

bool PdGateway::authorized(const Conn* c) const {
	if (m_apiKey.isEmpty())
		return true;
	const QByteArray key = m_apiKey.toUtf8();
	const QByteArray auth = c->header("Authorization");
	return auth == "Bearer " + key || auth == key || c->header("X-Api-Key") == key;
}

bool PdGateway::fromThisPc(const Conn* c) const {
	const QHostAddress peer = c->client->peerAddress();
	if (!m_testStranger.isNull() && peer.isEqual(m_testStranger, QHostAddress::TolerantConversion))
		return false;
	return peer.isLoopback() || peer.isEqual(c->client->localAddress(), QHostAddress::TolerantConversion);
}

void PdGateway::answerPreflight(Conn* c) {
	if (c->done)
		return;
	c->done = true;
	QByteArray out = "HTTP/1.1 204 No Content\r\n";
	if (const QByteArray origin = c->header("Origin"); !origin.isEmpty())
		out += "Access-Control-Allow-Origin: " + origin + "\r\nVary: Origin\r\n";
	out += "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\nAccess-Control-Allow-Headers: Authorization, Content-Type, X-Api-Key\r\n"
		   "Content-Length: 0\r\nConnection: close\r\n\r\n";
	c->client->write(out);
	c->client->disconnectFromHost();
}

// Not sent by another site's page: a program, or Llama Chat's own page. The same rules as llama-server's
// --cors-origins localhost; the gateway applies them because llama-server only sees the gateway's address.
bool PdGateway::sameOrigin(const Conn* c) const {
	const QByteArray host = c->header("Host").toLower();
	// DNS rebinding: a site whose name points to 127.0.0.1 is "same origin" to the browser, but names itself here
	if (!host.isEmpty() && c->client && c->client->localAddress().isLoopback()) {
		const QString name = QUrl(QStringLiteral("http://") + QString::fromLatin1(host)).host();
		const QHostAddress addr(name);
		if (name != QLatin1String("localhost") && !addr.isLoopback() && addr != QHostAddress(QHostAddress::AnyIPv4) &&
			addr != QHostAddress(QHostAddress::AnyIPv6))
			return false;
	}
	if (const QByteArray origin = c->header("Origin").toLower(); !origin.isEmpty()) {
		const qsizetype sep = origin.indexOf("://");
		return sep >= 0 && !host.isEmpty() && origin.mid(sep + 3) == host;
	}
	// browsers leave Origin out of plain GETs, but say where they come from
	const QByteArray site = c->header("Sec-Fetch-Site").toLower();
	if (site == "cross-site" || site == "same-site") // a link to Llama Chat is fine
		return c->method == "GET" && c->header("Sec-Fetch-Mode").toLower() == "navigate" &&
			   (c->path() == QLatin1String("/") || c->path() == QLatin1String("/index.html"));
	return true;
}

bool PdGateway::originAllowed(const Conn* c) const {
	if (sameOrigin(c))
		return true;
	if (m_corsOrigins.isEmpty())
		return !m_apiKey.isEmpty(); // any page that has the key
	const QString origin = QString::fromLatin1(c->header("Origin"));
	for (const QString& o : m_corsOrigins.split(','))
		if (o.trimmed() == QLatin1String("*") || (!origin.isEmpty() && o.trimmed() == origin))
			return true;
	return false;
}

void PdGateway::route(Conn* c) {
	c->routed = true;
	m_lastActivity = QDateTime::currentDateTime();
	const QString path = c->path();
	// before anything else: a request that is turned away must not load a model either
	if (!originAllowed(c)) {
		replyError(c, 403, tr("Web pages from other addresses can't use this server. Set an API key in Paddock, or add "
							  "--cors-origins with the page's address to the extra arguments."));
		return;
	}
	// it has no key yet: that's what it asks for
	if (c->method == "POST" && path == QLatin1String("/pair")) {
		askToPair(c);
		return;
	}
	if (c->method == "GET" && path.startsWith(QLatin1String("/pair/"))) {
		answerPaired(c);
		return;
	}
	// llama-server decides for the rest: its chat page loads without a key
	if (c->method != "GET" && c->method != "HEAD" && c->method != "OPTIONS" && !authorized(c)) {
		replyError(c, 401, tr("Invalid API key"));
		return;
	}
	emit requestStarted(QString::fromLatin1(c->method), path);
	if ((c->method == "GET" || c->method == "HEAD") &&
		(path == QLatin1String("/health") || path == QLatin1String("/v1/health"))) {
		answerHealth(c);
		return;
	}
	// Without the key only what is loaded already answers, as the chat page needs: someone on the network can't make
	// this PC load a model. On this PC itself opening the chat page does.
	if (!authorized(c) && !fromThisPc(c) && path != QLatin1String("/v1/models") && path != QLatin1String("/models") && !m_ready.contains(targetOf(c))) {
		if (c->method == "OPTIONS") // a browser asks first, and can't send the key with that
			answerPreflight(c);
		else
			replyError(c, 401, tr("Invalid API key"));
		return;
	}
	if (!m_hold.isEmpty()) {
		replyError(c, 503, m_hold);
		return;
	}
	if (c->method == "GET" && (path == QLatin1String("/v1/models") || path == QLatin1String("/models"))) {
		answerModels(c);
		return;
	}
	if (!m_pause.isEmpty()) {
		replyError(c, 503, m_pause);
		return;
	}
	c->want = m_switching ? resolve(c->model) : QString();
	if (c->method == "POST" && path == QLatin1String("/models/load")) {
		// Llama Chat's model picker: Paddock loads it, with its checks and its settings
		if (c->want.isEmpty()) {
			replyError(c, 400, tr("Paddock has no model called \"%1\".").arg(c->model));
			return;
		}
		c->loadOnly = true;
	}
	if (c->method == "POST" && path == QLatin1String("/models/unload") && !m_ready.contains(c->want)) {
		replyError(c, 400, tr("The model is not loaded."));
		return;
	}
	m_queue << c;
	pump();
}

void PdGateway::askToPair(Conn* c) {
	// programs only: a web page would send its origin, and may not make Paddock ask
	QHostAddress peer = c->client->peerAddress();
	if (bool is4 = false; const quint32 v4 = peer.toIPv4Address(&is4))
		if (is4)
			peer = QHostAddress(v4);
	if (!c->header("Origin").isEmpty() || !(peer.isLoopback() || peer.isPrivateUse() || peer.isLinkLocal())) {
		replyError(c, 403, tr("Only programs on the home network can ask for that."));
		return;
	}
	if (m_apiKey.isEmpty()) {
		replyError(c, 400, tr("Paddock needs no key."));
		return;
	}
	const QDateTime now = QDateTime::currentDateTime();
	// one that nobody here wants in could go on asking
	if (m_pair == Pair::Waiting || (m_pairRefused.isValid() && m_pairRefused.secsTo(now) < 30)) {
		replyError(c, 409, tr("Paddock is asking about another one. Try again in a moment."));
		return;
	}
	Pairing p;
	p.name = QJsonDocument::fromJson(c->buf.mid(c->headLen, c->contentLength)).object().value(QLatin1String("name")).toString().simplified().left(40);
	p.code = QStringLiteral("%1").arg(QRandomGenerator::system()->bounded(10000), 4, 10, QLatin1Char('0'));
	m_pairId.clear();
	for (int i = 0; i < 2; ++i)
		m_pairId += QStringLiteral("%1").arg(QRandomGenerator::system()->generate64(), 16, 16, QLatin1Char('0'));
	m_pair = Pair::Waiting;
	m_pairSince = m_pairSeen = now;
	m_pairTimer.start(1000);
	reply(c, 200, QJsonDocument(QJsonObject{{"id", m_pairId}, {"code", p.code}}).toJson(QJsonDocument::Compact));
	emit pairingAsked(p);
}

void PdGateway::answerPaired(Conn* c) {
	if (m_pair == Pair::None || c->path().mid(6) != m_pairId) {
		replyError(c, 404, tr("Paddock isn't asking about that any more."));
		return;
	}
	m_pairSeen = QDateTime::currentDateTime();
	QJsonObject o{{"state", m_pair == Pair::Waiting	  ? QStringLiteral("waiting")
							: m_pair == Pair::Allowed ? QStringLiteral("allowed")
													  : QStringLiteral("refused")}};
	if (m_pair == Pair::Allowed)
		o.insert(QLatin1String("key"), m_apiKey);
	reply(c, 200, QJsonDocument(o).toJson(QJsonDocument::Compact));
	if (m_pair != Pair::Waiting) // told once
		endPairing();
}

void PdGateway::answerPairing(bool allow) {
	if (m_pair != Pair::Waiting)
		return;
	m_pair = allow ? Pair::Allowed : Pair::Refused;
	m_pairRefused = allow ? QDateTime() : QDateTime::currentDateTime();
	m_pairSeen = QDateTime::currentDateTime();
	emit pairingOver();
}

void PdGateway::endPairing() {
	const bool waited = m_pair == Pair::Waiting;
	m_pair = Pair::None;
	m_pairId.clear();
	m_pairTimer.stop();
	if (waited)
		emit pairingOver();
}

// Always answered here, never by llama-server: without a key, without loading a model, and saying who answers
void PdGateway::answerHealth(Conn* c) {
	QJsonObject o{{"status", !m_hold.isEmpty()	  ? QStringLiteral("busy")
							 : !m_pause.isEmpty() ? QStringLiteral("paused")
												  : QStringLiteral("ok")},
				  {"app", QStringLiteral("Paddock")},
				  {"pairs", !m_apiKey.isEmpty()},
				  {"loaded", !m_ready.isEmpty()}};
	if (!m_name.isEmpty())
		o.insert(QLatin1String("name"), m_name);
	if (!m_description.isEmpty())
		o.insert(QLatin1String("description"), m_description);
	if (const QString why = m_hold.isEmpty() ? m_pause : m_hold; !why.isEmpty())
		o.insert(QLatin1String("reason"), why);
	reply(c, m_hold.isEmpty() ? 200 : 503, QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QString PdGateway::targetOf(const Conn* c) const {
	return c->want.isEmpty() ? m_lastKey : c->want;
}

void PdGateway::pump() {
	if (!m_hold.isEmpty()) {
		for (Conn* c : QList<Conn*>(m_queue))
			replyError(c, 503, m_hold);
		return;
	}
	if (!m_pause.isEmpty()) {
		for (Conn* c : QList<Conn*>(m_queue))
			replyError(c, 503, m_pause);
		return;
	}
	// first come, first served: once a request waits for a model to load, the ones after it go on only while
	// there is room for that model next to the loaded ones; otherwise they wait for the switch
	Conn* blocked = nullptr;
	const bool room = m_ready.size() < m_maxModels;
	for (Conn* c : QList<Conn*>(m_queue)) {
		const QString key = targetOf(c);
		if (!key.isEmpty() && m_ready.contains(key) && (!blocked || room)) {
			m_queue.removeOne(c);
			forward(c, key);
		} else if (!blocked && !m_ready.contains(key)) {
			blocked = c;
		}
	}
	if (!blocked || m_loadPending)
		return;
	// already on its way (started from Paddock's own window, or a load asked for earlier)
	if (!m_loadingKey.isEmpty() && (blocked->want.isEmpty() || blocked->want == m_loadingKey))
		return;
	if (m_unloading.contains(blocked->want))
		return; // loads again once it is gone
	if (!m_armed) {
		for (Conn* c : QList<Conn*>(m_queue))
			replyError(c, 503, m_disarmReason);
		return;
	}
	// a model to replace: once the requests it is still answering are done
	if (!room && forwardedCount() > 0)
		return;
	m_loadPending = true;
	const QString key = blocked->want;
	QTimer::singleShot(0, this, [this, key] { emit loadRequested(key); });
}

void PdGateway::forward(Conn* c, const QString& key) {
	c->sentTo = key;
	m_lastKey = key;
	// nor keep one loaded
	c->keepsLoaded = authorized(c) || fromThisPc(c);
	if (auto it = m_ready.find(key); c->keepsLoaded && it != m_ready.end())
		it->lastUse = QDateTime::currentDateTime();
	if (c->loadOnly) {
		reply(c, 200, R"({"success":true})");
		return;
	}
	c->forwarded = true;
	c->backend = new QTcpSocket(this);
	QByteArray body = c->buf.mid(c->headLen);
	const bool whole = c->method == "POST" && !c->chunked && c->contentLength > 0 && c->contentLength <= kParseBody &&
					   body.size() == c->contentLength;
	// the router serves several models: each request names its own, by the id the router knows
	const QString routerId = m_routed ? m_ready.value(key).routerId : QString();
	if (!routerId.isEmpty()) {
		if (whole) {
			QJsonParseError err{};
			QJsonDocument doc = QJsonDocument::fromJson(body, &err);
			if (err.error == QJsonParseError::NoError && doc.isObject() &&
				doc.object().value(QLatin1String("model")).toString() != routerId) {
				QJsonObject o = doc.object();
				o.insert(QLatin1String("model"), routerId);
				body = QJsonDocument(o).toJson(QJsonDocument::Compact);
			}
		} else if (c->method == "GET") {
			static const QStringList perModel = {QStringLiteral("/props"), QStringLiteral("/slots"),
												 QStringLiteral("/metrics"), QStringLiteral("/lora-adapters")};
			const qsizetype q = c->target.indexOf('?');
			QUrlQuery query(QString::fromLatin1(q < 0 ? QByteArray() : c->target.mid(q + 1)));
			if (perModel.contains(c->path()) && !query.hasQueryItem(QStringLiteral("model"))) {
				query.addQueryItem(QStringLiteral("model"), routerId);
				c->target = c->path().toLatin1() + '?' + query.toString(QUrl::FullyEncoded).toLatin1();
			}
		}
	}
	// the effort a coding tool asks for, in the words the model's template understands
	if (whole)
		for (const auto& m : m_models)
			if (m.key == key) {
				QString applied;
				body = applyEffort(body, c->path(), m, &applied);
				if (!applied.isEmpty() && applied != m_lastEffort) {
					m_lastEffort = applied;
					emit effortApplied(applied);
				}
				break;
			}
	connect(c->backend, &QTcpSocket::connected, this, [this, c, body] {
		c->connected = true;
		QByteArray head = c->method + ' ' + c->target + ' ' + c->version + "\r\n";
		// llama-server listens on this PC only, so its own check of Host would refuse clients on the network
		head += "Host: 127.0.0.1:" + QByteArray::number(m_backendPort) + "\r\n";
		if (!m_backendKey.isEmpty() && authorized(c))
			head += "Authorization: Bearer " + m_backendKey.toUtf8() + "\r\n";
		const bool same = sameOrigin(c);
		for (const auto& h : c->headers) {
			const QByteArray n = h.first.toLower();
			if (n == "host" || (!m_backendKey.isEmpty() && (n == "authorization" || n == "x-api-key")) ||
				(same && (n == "origin" || n.startsWith("sec-fetch-"))))
				continue;
			if (n == "connection" || n == "keep-alive" || n == "proxy-connection" || (n == "expect" && c->sentContinue))
				continue;
			if (n == "content-length" && !c->chunked) {
				head += h.first + ": " + QByteArray::number(body.size()) + "\r\n";
				continue;
			}
			head += h.first + ": " + h.second + "\r\n";
		}
		head += "Connection: close\r\n\r\n";
		// a chunked body may have grown while connecting: send what has arrived since too
		c->backend->write(head + (c->chunked ? c->buf.mid(c->headLen) : body));
		c->buf.clear();
	});
	connect(c->backend, &QTcpSocket::readyRead, this, [c] {
		if (c->client)
			c->client->write(c->backend->readAll());
	});
	connect(c->backend, &QTcpSocket::disconnected, this, [c] {
		if (c->client) {
			c->client->write(c->backend->readAll());
			c->client->disconnectFromHost(); // after what is still queued for it
		}
	});
	connect(c->backend, &QTcpSocket::errorOccurred, this, [this, c](QAbstractSocket::SocketError) {
		if (!c->connected && !c->done)
			replyError(c, 502, tr("llama-server did not answer: %1").arg(c->backend->errorString()));
	});
	c->backend->connectToHost(QHostAddress::LocalHost, m_backendPort);
}

void PdGateway::reply(Conn* c, int status, const QByteArray& body, const QByteArray& contentType) {
	if (c->done)
		return;
	c->done = true;
	m_queue.removeOne(c);
	QByteArray out = "HTTP/1.1 " + QByteArray::number(status) + ' ' + reasonPhrase(status) + "\r\n";
	out += "Content-Type: " + contentType + "\r\n";
	out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
	if (const QByteArray origin = c->header("Origin"); !origin.isEmpty() && !sameOrigin(c) && originAllowed(c))
		out += "Access-Control-Allow-Origin: " + origin + "\r\nVary: Origin\r\n";
	if (status == 503 && !m_pause.isEmpty())
		out += "Retry-After: 120\r\n";
	out += "Connection: close\r\n\r\n";
	c->client->write(c->method == "HEAD" ? out : out + body);
	c->client->disconnectFromHost();
}

void PdGateway::replyError(Conn* c, int status, const QString& message) {
	// readable by OpenAI- and Anthropic-style clients alike
	const QJsonObject err{{"message", message},
						  {"type", status == 503 ? QStringLiteral("overloaded_error") : QStringLiteral("invalid_request_error")},
						  {"code", status}};
	reply(c, status, QJsonDocument(QJsonObject{{"type", "error"}, {"error", err}}).toJson(QJsonDocument::Compact));
}

void PdGateway::answerModels(Conn* c) {
	if (!authorized(c)) {
		replyError(c, 401, tr("Invalid API key"));
		return;
	}
	// every model Paddock can load, after the ones the running server reports itself
	auto finishWith = [this, c](QJsonObject root) {
		if (!m_conns.contains(c))
			return;
		QJsonArray data = root.value("data").toArray();
		QStringList have;
		for (const auto& v : data)
			have << v.toObject().value("id").toString().toLower();
		for (const auto& m : m_models) {
			if (have.contains(m.alias.toLower()))
				continue;
			data.append(QJsonObject{{"id", m.alias}, {"object", "model"}, {"created", 0}, {"owned_by", "paddock"}});
			have << m.alias.toLower();
		}
		root.insert("object", "list");
		root.insert("data", data);
		reply(c, 200, QJsonDocument(root).toJson(QJsonDocument::Compact));
	};
	if (m_ready.isEmpty()) {
		finishWith({});
		return;
	}
	QNetworkRequest req(QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(m_backendPort).arg(c->path())));
	req.setTransferTimeout(5000);
	if (!m_backendKey.isEmpty())
		req.setRawHeader("Authorization", "Bearer " + m_backendKey.toUtf8());
	QNetworkReply* r = m_net->get(req);
	connect(r, &QNetworkReply::finished, this, [r, finishWith] {
		r->deleteLater();
		finishWith(r->error() == QNetworkReply::NoError ? QJsonDocument::fromJson(r->readAll()).object() : QJsonObject{});
	});
}

void PdGateway::finish(Conn* c) {
	if (!m_conns.contains(c))
		return;
	c->done = true;
	m_conns.removeOne(c);
	m_queue.removeOne(c);
	if (c->backend) {
		c->backend->disconnect(this);
		c->backend->abort();
		c->backend->deleteLater();
	}
	if (c->client) {
		c->client->disconnect(this);
		c->client->deleteLater();
	}
	if (auto it = m_ready.find(c->sentTo); c->keepsLoaded && !c->sentTo.isEmpty() && it != m_ready.end())
		it->lastUse = QDateTime::currentDateTime();
	delete c;
	m_lastActivity = QDateTime::currentDateTime();
	pump();
}

void PdGateway::checkIdle() {
	if (m_idleMinutes <= 0 || m_ready.isEmpty() || !m_hold.isEmpty() || !m_queue.isEmpty())
		return;
	const QDateTime now = QDateTime::currentDateTime();
	for (const QString& key : m_ready.keys()) {
		bool busy = false;
		for (const Conn* c : m_conns)
			busy = busy || (c->sentTo == key && !c->done);
		Ready& r = m_ready[key];
		if (busy || !r.lastUse.isValid() || r.lastUse.secsTo(now) < qint64(m_idleMinutes) * 60)
			continue;
		r.lastUse = now;
		emit idleTimeout(key);
	}
}
