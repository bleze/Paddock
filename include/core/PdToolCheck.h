#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;

// Checks whether a model makes tool calls a coding agent can use. Through the local server (which loads the
// model on demand) it offers one made-up tool, get_weather, three times:
//   1. OpenAI chat completions: a real tool call, a known tool, arguments that are valid JSON
//   2. the same chat with the tool's result added: an answer that uses it (agents always take a second turn)
//   3. the Anthropic messages API (Claude Code): a tool_use block with the right input
// The result (finished) is a JSON object: "steps" [{name, ok, detail, ms}], "verdict" (works / partly /
// broken), "when" (ISO time); or only "error" when the server could not be reached at all.
class PdToolCheck : public QObject {
	Q_OBJECT
  public:
	explicit PdToolCheck(QObject* parent = nullptr);

	void run(const QString& baseUrl, const QString& apiKey, const QString& model);
	void cancel();
	[[nodiscard]] bool isRunning() const { return !m_reply.isNull(); }
	[[nodiscard]] QString model() const { return m_model; }

	// "✔ Tool calls work" and the like, for a stored result; empty when there is none
	[[nodiscard]] static QString summary(const QJsonObject& result);

  signals:
	void progress(const QString& text);
	void finished(const QJsonObject& result);

  private:
	void step();
	void done(int step, const QByteArray& body, int status, const QString& netError, qint64 ms);
	void finish();

	QNetworkAccessManager* m_nam;
	QPointer<QNetworkReply> m_reply;
	QString m_url, m_key, m_model;
	int m_step = 0;
	QJsonObject m_assistant; // the assistant message with the call, for step 2
	QJsonArray m_steps;
	QJsonObject m_result;
};
