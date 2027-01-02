#pragma once

#include <QDateTime>
#include <QHash>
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
// HTTP is forwarded as it is, except for some headers: each request goes out with "Connection: close", so
// every request gets its own connection and the gateway knows when it ends; and the gateway checks the API
// key and the browser's origin itself, so llama-server gets its private key and address instead.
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

	// what runs behind the gateway, as the server process reports it. One llama-server with one model:
	void setBackendLoading(const QString& key);
	void setBackendReady(quint16 port, const QString& key);
	// the server is gone; a non-empty error is sent to every waiting request
	void setBackendGone(const QString& error = {});
	// llama.cpp's router on `port`, with a model per id: requests name the model (the gateway writes the id
	// into each one), and several can be loaded at once
	void setRouter(quint16 port);
	void setModelLoading(const QString& key);
	void setModelReady(const QString& key, const QString& routerId);
	void setModelGone(const QString& key);
	// on its way out: requests for it wait, and load it again once it is gone
	void setModelUnloading(const QString& key);
	// a load it asked for won't happen: answer the waiting requests with `error`
	void failWaiting(const QString& error);
	[[nodiscard]] Backend backend() const;
	// the model requests that name none go to (the one used last)
	[[nodiscard]] QString backendKey() const { return m_lastKey; }
	[[nodiscard]] QStringList readyKeys() const { return m_ready.keys(); }
	// when a request last went to this model (for unloading the least recently used one)
	[[nodiscard]] QDateTime lastUse(const QString& key) const { return m_ready.value(key).lastUse; }
	// models loaded at once before a new one has to replace one (1 with a single llama-server)
	void setMaxModels(int n) { m_maxModels = qMax(1, n); }

	void setModels(const QList<PdGatewayModel>& models) { m_models = models; }
	// the key clients must send; empty = none needed, and then only Llama Chat's own page may call from a browser
	void setApiKey(const QString& key) { m_apiKey = key; }
	// the key llama-server behind the gateway was started with: takes the place of the client's, once that is checked
	void setBackendKey(const QString& key) { m_backendKey = key; }
	// --cors-origins as the user set it: "*" or a comma-separated list; empty = the rule above
	void setCorsOrigins(const QString& origins) { m_corsOrigins = origins; }
	void setSwitching(bool on) { m_switching = on; }
	// when false, a request that would need a model loaded is answered with `reason`
	void setArmed(bool armed, const QString& reason = {});
	[[nodiscard]] bool armed() const { return m_armed; }
	// answer every request with `reason` (a benchmark has the server); empty = normal again
	void setHold(const QString& reason);
	// the GPU is for something else: requests that need a model are answered 503 with `reason` and Retry-After,
	// those already being answered finish. /v1/models works. Empty = normal again.
	void setPause(const QString& reason);
	// requests a model is answering now
	[[nodiscard]] int requestsTo(const QString& key) const;
	// what /health says about this PC; empty = left out
	void setName(const QString& name, const QString& description = {}) {
		m_name = name;
		m_description = description;
	}
	// Another program at home that wants the key, like Mosavo: someone at this PC says yes or no to it, and sees
	// the same four digits there and here. Paddock asks for one at a time.
	struct Pairing {
		QString name; // what it calls itself, empty = nothing
		QString code;
	};
	void answerPairing(bool allow);
	// Test: requests from this address count as another computer's
	void setTestStranger(const QHostAddress& address) { m_testStranger = address; }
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
	// nothing asked for this model for the idle time
	void idleTimeout(const QString& key);
	void requestStarted(const QString& method, const QString& path);
	void pairingAsked(const PdGateway::Pairing& pairing);
	// answered, given up on, or too late
	void pairingOver();
	// requests now run at this reasoning effort (sent when it changes)
	void effortApplied(const QString& level);

  private:
	struct Conn;
	void onNewConnection();
	void onClientData(Conn* c);
	void route(Conn* c);
	void forward(Conn* c, const QString& key);
	void pump();
	[[nodiscard]] QString targetOf(const Conn* c) const;
	void dropReady(const QString& key); // the model key a request goes to; empty = default
	void reply(Conn* c, int status, const QByteArray& body, const QByteArray& contentType = "application/json");
	void replyError(Conn* c, int status, const QString& message);
	void answerModels(Conn* c);
	void answerHealth(Conn* c);
	void finish(Conn* c);
	void checkIdle();
	[[nodiscard]] bool authorized(const Conn* c) const;
	[[nodiscard]] bool fromThisPc(const Conn* c) const;
	void answerPreflight(Conn* c);
	void askToPair(Conn* c);
	void answerPaired(Conn* c);
	void endPairing();
	[[nodiscard]] bool sameOrigin(const Conn* c) const;
	[[nodiscard]] bool originAllowed(const Conn* c) const;
	[[nodiscard]] int forwardedCount() const;

	QList<QTcpServer*> m_servers;
	QString m_host;
	enum class Pair { None, Waiting, Allowed, Refused };
	Pair m_pair = Pair::None;
	QString m_pairId;
	QDateTime m_pairSince;
	QDateTime m_pairSeen; // when it last asked for the answer
	QDateTime m_pairRefused;
	QTimer m_pairTimer;
	QHostAddress m_testStranger;
	int m_port = 0;
	QList<Conn*> m_conns;
	QList<Conn*> m_queue; // waiting for a model
	struct Ready {
		QString routerId; // the id the router knows it by; empty with a single llama-server
		QDateTime lastUse;
	};
	QHash<QString, Ready> m_ready; // loaded models by key
	QString m_loadingKey;
	QStringList m_unloading;
	QString m_lastKey;
	quint16 m_backendPort = 0;
	bool m_routed = false;
	int m_maxModels = 1;
	bool m_loadPending = false;
	QList<PdGatewayModel> m_models;
	QString m_apiKey;
	QString m_backendKey;
	QString m_corsOrigins;
	bool m_switching = true;
	bool m_armed = true;
	QString m_disarmReason;
	QString m_hold;
	QString m_pause;
	QString m_name;
	QString m_description;
	int m_idleMinutes = 0;
	QDateTime m_lastActivity;
	QTimer m_idleTimer;
	QString m_lastEffort;
	QNetworkAccessManager* m_net = nullptr;
};
