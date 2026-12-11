#pragma once

#include <QDateTime>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QStringList>
#include <QTimer>

class QNetworkAccessManager;
class QTcpServer;
class QTcpSocket;

// A model the gateway can hand requests to: the names clients may ask for it by.
struct PdGatewayModel {
	QString key;	   // model id (path of its first .gguf)
	QString alias;	   // the id /v1/models reports
	QStringList names; // lower case: alias, display name, file name without .gguf
	QStringList efforts; // what its chat template's reasoning_effort accepts (PdModelSummary::reasoningEfforts)
	bool thinkingToggle = false;
};

// Paddock's own listener on the server port. llama-server runs behind it on a private port, so Paddock
// sees every request: it loads the model when a request comes in and nothing is loaded, unloads it after
// a while without requests, and switches models when a request names a different one.
//
// HTTP is forwarded byte for byte, with one change: each request goes out with "Connection: close", so
// every request gets its own connection and the gateway knows when it ends.
class PdGateway : public QObject {
	Q_OBJECT
  public:
	enum class Backend { None, Loading, Ready };

	explicit PdGateway(QObject* parent = nullptr);
	~PdGateway() override;

	bool listen(const QString& host, int port, QString* error);
	void close();
	[[nodiscard]] bool isListening() const;
	[[nodiscard]] QString host() const { return m_host; }
	[[nodiscard]] int port() const { return m_port; }

	// what runs behind the gateway, as the server process reports it
	void setBackendLoading(const QString& key);
	void setBackendReady(quint16 port, const QString& key);
	// the server is gone; a non-empty error is sent to every waiting request
	void setBackendGone(const QString& error = {});
	// a load it asked for won't happen: answer the waiting requests with `error`
	void failWaiting(const QString& error);
	[[nodiscard]] Backend backend() const { return m_backend; }
	[[nodiscard]] QString backendKey() const { return m_backendKey; }

	void setModels(const QList<PdGatewayModel>& models) { m_models = models; }
	void setApiKey(const QString& key) { m_apiKey = key; }
	void setSwitching(bool on) { m_switching = on; }
	// when false, a request that would need a model loaded is answered with `reason`
	void setArmed(bool armed, const QString& reason = {});
	[[nodiscard]] bool armed() const { return m_armed; }
	// answer every request with `reason` (a benchmark has the server); empty = normal again
	void setHold(const QString& reason);
	void setIdleMinutes(int minutes) { m_idleMinutes = minutes; }

	[[nodiscard]] int requestsInFlight() const { return int(m_conns.size()); }
	[[nodiscard]] QDateTime lastActivity() const { return m_lastActivity; }
	// the model a name in a request means; empty when the name is unknown
	[[nodiscard]] QString resolve(const QString& requested) const;

	// The level closest to `want` among those a template accepts (ties go to the higher one); "off" only
	// when asked for. Empty when nothing fits.
	[[nodiscard]] static QString mapEffort(const QString& want, const QStringList& supported);
	// Claude Code's /effort (output_config.effort; thinking left out = off), or an OpenAI-style
	// reasoning_effort / reasoning.effort, turned into chat_template_kwargs the model's template accepts.
	// Returns the body unchanged when there is nothing to do.
	[[nodiscard]] static QByteArray applyEffort(const QByteArray& body, const QString& path, const PdGatewayModel& model,
												QString* applied = nullptr);

  signals:
	// load this model (empty = the default one); answered with setBackendLoading/Ready/Gone
	void loadRequested(const QString& key);
	void idleTimeout();
	void requestStarted(const QString& method, const QString& path);
	// requests now run at this reasoning effort (sent when it changes)
	void effortApplied(const QString& level);

  private:
	struct Conn;
	void onNewConnection();
	void onClientData(Conn* c);
	void route(Conn* c);
	void forward(Conn* c);
	void pump();
	void reply(Conn* c, int status, const QByteArray& body, const QByteArray& contentType = "application/json");
	void replyError(Conn* c, int status, const QString& message);
	void answerModels(Conn* c);
	void finish(Conn* c);
	void checkIdle();
	[[nodiscard]] bool authorized(const Conn* c) const;
	[[nodiscard]] int forwardedCount() const;

	QList<QTcpServer*> m_servers;
	QString m_host;
	int m_port = 0;
	QList<Conn*> m_conns;
	QList<Conn*> m_queue; // waiting for a model
	Backend m_backend = Backend::None;
	QString m_backendKey;
	quint16 m_backendPort = 0;
	bool m_loadPending = false;
	QList<PdGatewayModel> m_models;
	QString m_apiKey;
	bool m_switching = true;
	bool m_armed = true;
	QString m_disarmReason;
	QString m_hold;
	int m_idleMinutes = 0;
	QDateTime m_lastActivity;
	QTimer m_idleTimer;
	QString m_lastEffort;
	QNetworkAccessManager* m_net = nullptr;
};
