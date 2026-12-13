#include "core/PdToolCheck.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

#include <memory>

namespace {

const QString kTool = QStringLiteral("get_weather");
const QString kAsk = QStringLiteral("What is the weather in Copenhagen right now? Use the get_weather tool.");
// what the tool "returns"; the answer has to use it
const QString kResult = QStringLiteral(R"({"city":"Copenhagen","temperature_c":14,"conditions":"light rain"})");

QJsonObject schema() {
	return QJsonObject{
		{"type", "object"},
		{"properties",
		 QJsonObject{{"city", QJsonObject{{"type", "string"}, {"description", "City name"}}},
					 {"unit", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"celsius", "fahrenheit"}}}}}},
		{"required", QJsonArray{"city"}}};
}
const QString kDescription = QStringLiteral("Current weather for a city.");

QJsonArray openAiTools() {
	return QJsonArray{QJsonObject{
		{"type", "function"},
		{"function", QJsonObject{{"name", kTool}, {"description", kDescription}, {"parameters", schema()}}}}};
}

QJsonArray firstMessages() {
	return QJsonArray{QJsonObject{{"role", "system"}, {"content", "You are a helpful assistant. Use tools when they help."}},
					  QJsonObject{{"role", "user"}, {"content", kAsk}}};
}

QString shorten(QString s) {
	s = s.simplified();
	return s.size() > 90 ? s.left(87) + QStringLiteral("…") : s;
}

// checks the arguments of a call: an object naming Copenhagen
QString checkArgs(const QJsonObject& args) {
	const QString city = args.value("city").toString();
	if (city.isEmpty())
		return QStringLiteral("the call has no city argument");
	if (!city.contains(QLatin1String("copenhagen"), Qt::CaseInsensitive) &&
		!city.contains(QStringLiteral("københavn"), Qt::CaseInsensitive))
		return QStringLiteral("the call asks for the wrong city (%1)").arg(shorten(city));
	return {};
}

// a reply in text when a call was wanted: says why it isn't one
QString noCall(const QString& text, const QString& finish) {
	if (finish == QLatin1String("length"))
		return QStringLiteral("ran out of tokens before making a call");
	if (text.contains(kTool) || text.contains(QLatin1String("<tool_call")) || text.contains(QLatin1String("\"name\"")))
		return QStringLiteral("wrote the call as text instead of making one (its chat template may not handle "
							  "tools): \"%1\"")
			.arg(shorten(text));
	if (text.trimmed().isEmpty())
		return QStringLiteral("answered with nothing");
	return QStringLiteral("answered in text without calling the tool: \"%1\"").arg(shorten(text));
}

QString errorText(const QByteArray& body, int status, const QString& netError) {
	const QJsonObject e = QJsonDocument::fromJson(body).object().value("error").toObject();
	const QString msg = e.value("message").toString();
	if (!msg.isEmpty())
		return QStringLiteral("the server said: %1").arg(shorten(msg));
	if (status > 0)
		return QStringLiteral("HTTP %1").arg(status);
	return netError;
}

} // namespace

PdToolCheck::PdToolCheck(QObject* parent) : QObject(parent), m_nam(new QNetworkAccessManager(this)) {}

void PdToolCheck::run(const QString& baseUrl, const QString& apiKey, const QString& model) {
	cancel();
	m_url = baseUrl;
	m_key = apiKey;
	m_model = model;
	m_step = 0;
	m_steps = {};
	m_assistant = {};
	step();
}

void PdToolCheck::cancel() {
	if (m_reply) {
		m_reply->disconnect(this);
		m_reply->abort();
		m_reply->deleteLater();
	}
	m_reply.clear();
}

void PdToolCheck::step() {
	QJsonObject body;
	QString path;
	QNetworkRequest req;
	if (m_step == 0 || m_step == 1) {
		path = QStringLiteral("/v1/chat/completions");
		QJsonArray messages = firstMessages();
		if (m_step == 1) {
			messages.append(m_assistant);
			const QString id = m_assistant.value("tool_calls").toArray().first().toObject().value("id").toString();
			messages.append(QJsonObject{{"role", "tool"}, {"tool_call_id", id}, {"content", kResult}});
		}
		body = {{"model", m_model}, {"messages", messages}, {"tools", openAiTools()}, {"temperature", 0},
				{"max_tokens", 2048}, {"stream", false}};
		if (!m_key.isEmpty())
			req.setRawHeader("Authorization", "Bearer " + m_key.toUtf8());
		emit progress(m_step == 0 ? tr("Asking for a tool call (OpenAI API)…") : tr("Handing back the tool's result…"));
	} else {
		path = QStringLiteral("/v1/messages");
		body = {{"model", m_model},
				{"max_tokens", 2048},
				{"temperature", 0},
				{"messages", QJsonArray{QJsonObject{{"role", "user"}, {"content", kAsk}}}},
				{"tools", QJsonArray{QJsonObject{
							  {"name", kTool}, {"description", kDescription}, {"input_schema", schema()}}}}};
		req.setRawHeader("anthropic-version", "2023-06-01");
		if (!m_key.isEmpty())
			req.setRawHeader("x-api-key", m_key.toUtf8());
		emit progress(tr("Asking for a tool call (Anthropic API, as Claude Code does)…"));
	}
	req.setUrl(QUrl(m_url + path));
	req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
	req.setTransferTimeout(300000); // the first request may wait for the model to load
	auto timer = std::make_shared<QElapsedTimer>();
	timer->start();
	m_reply = m_nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
	const int s = m_step;
	connect(m_reply, &QNetworkReply::finished, this, [this, s, timer] {
		QNetworkReply* r = m_reply;
		m_reply.clear();
		r->deleteLater();
		const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		done(s, r->readAll(), status, r->error() == QNetworkReply::NoError ? QString() : r->errorString(),
			 timer->elapsed());
	});
}

void PdToolCheck::done(int s, const QByteArray& body, int status, const QString& netError, qint64 ms) {
	if (s == 0 && status == 0) { // nothing answered: no result to keep
		emit finished(QJsonObject{{"error", tr("No answer from %1: %2. Start the server, or turn on load on demand.")
												.arg(m_url, netError)}});
		return;
	}
	const QJsonObject root = QJsonDocument::fromJson(body).object();
	QString fail;
	QString name;
	if (status != 200) {
		fail = errorText(body, status, netError);
	} else if (s == 0 || s == 1) {
		const QJsonObject choice = root.value("choices").toArray().first().toObject();
		const QJsonObject msg = choice.value("message").toObject();
		const QString text = msg.value("content").toString();
		const QJsonArray calls = msg.value("tool_calls").toArray();
		if (s == 0) {
			name = tr("Tool call (OpenAI API)");
			if (calls.isEmpty()) {
				fail = noCall(text, choice.value("finish_reason").toString());
			} else {
				const QJsonObject fn = calls.first().toObject().value("function").toObject();
				QJsonParseError pe;
				const QJsonDocument args = QJsonDocument::fromJson(fn.value("arguments").toString().toUtf8(), &pe);
				if (fn.value("name").toString() != kTool)
					fail = tr("called a tool that doesn't exist (%1)").arg(shorten(fn.value("name").toString()));
				else if (pe.error != QJsonParseError::NoError || !args.isObject())
					fail = tr("the arguments are not valid JSON: %1").arg(shorten(fn.value("arguments").toString()));
				else
					fail = checkArgs(args.object());
				if (fail.isEmpty()) {
					m_assistant = msg;
					m_assistant["role"] = QStringLiteral("assistant");
					m_assistant.remove("reasoning_content"); // not part of what clients send back
				}
			}
		} else {
			name = tr("Answer from the result");
			if (!calls.isEmpty())
				fail = tr("called the tool again instead of using its result");
			else if (text.trimmed().isEmpty())
				fail = choice.value("finish_reason").toString() == QLatin1String("length")
						   ? tr("ran out of tokens before answering")
						   : tr("answered with nothing");
			else if (!text.contains(QLatin1String("14")))
				fail = tr("the answer doesn't use the result: \"%1\"").arg(shorten(text));
		}
	} else {
		name = tr("Tool call (Anthropic API)");
		QString text;
		bool called = false;
		for (const auto& v : root.value("content").toArray()) {
			const QJsonObject b = v.toObject();
			if (b.value("type") == QLatin1String("text"))
				text += b.value("text").toString();
			if (b.value("type") == QLatin1String("tool_use") && !called) {
				called = true;
				if (b.value("name").toString() != kTool)
					fail = tr("called a tool that doesn't exist (%1)").arg(shorten(b.value("name").toString()));
				else
					fail = checkArgs(b.value("input").toObject());
			}
		}
		if (!called)
			fail = noCall(text, root.value("stop_reason").toString() == QLatin1String("max_tokens")
									? QStringLiteral("length")
									: QString());
	}
	if (name.isEmpty())
		name = s == 0 ? tr("Tool call (OpenAI API)") : s == 1 ? tr("Answer from the result") : tr("Tool call (Anthropic API)");
	m_steps.append(QJsonObject{{"name", name}, {"ok", fail.isEmpty()}, {"detail", fail}, {"ms", ms}});
	if (s == 0 && !fail.isEmpty()) // no call to hand a result back to
		m_steps.append(QJsonObject{{"name", tr("Answer from the result")},
								   {"ok", false},
								   {"skipped", true},
								   {"detail", tr("skipped: there was no call to answer")}});
	m_step = (s == 0 && !fail.isEmpty()) ? 2 : s + 1;
	if (m_step > 2)
		finish();
	else
		step();
}

void PdToolCheck::finish() {
	int ok = 0;
	for (const auto& v : m_steps)
		ok += v.toObject().value("ok").toBool() ? 1 : 0;
	const QString verdict = ok == m_steps.size() ? QStringLiteral("works")
							: ok == 0			 ? QStringLiteral("broken")
												 : QStringLiteral("partly");
	emit finished(QJsonObject{{"steps", m_steps},
							  {"verdict", verdict},
							  {"when", QDateTime::currentDateTime().toString(Qt::ISODate)}});
}

QString PdToolCheck::summary(const QJsonObject& result) {
	const QString v = result.value("verdict").toString();
	if (v == QLatin1String("works"))
		return tr("✔ Tool calls work");
	if (v == QLatin1String("partly"))
		return tr("◐ Tool calls partly work");
	if (v == QLatin1String("broken"))
		return tr("✘ Tool calls don't work");
	return {};
}
