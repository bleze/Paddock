#pragma once

#include <QDateTime>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QTimer>

// Runs llama-server as a child process: captures its log, polls /health, and
// reports its own memory use so the watchdog can act before Windows runs dry.
// Timings llama-server prints after each reply.
struct PdSpeedSample {
	double genTps = 0;	  // tokens generated per second
	int genTokens = 0;
	double promptTps = 0; // prompt processing
	int promptTokens = 0;
	double draftAccept = -1; // speculative decoding acceptance (0..1), -1 = n/a
	QDateTime at;
	QString model; // router mode: the id of the model that answered; empty otherwise
};

// A model as llama.cpp's router reports it (GET /models)
struct PdRoutedModel {
	QString id;
	QString status; // loading, loaded, sleeping, unloaded
	bool failed = false;
	int exitCode = 0;
	int port = 0; // of the llama-server the router started for it
};

class PdServerProcess : public QObject {
	Q_OBJECT
  public:
	enum class State { Stopped, Starting, Running, Stopping, Crashed };
	Q_ENUM(State)

	static constexpr int kMaxLines = 20000;

	explicit PdServerProcess(QObject* parent = nullptr);
	~PdServerProcess() override;

	void start(const QString& exe, const QStringList& args, const QString& baseUrl);
	// stops the server; in router mode unloads every model, and the router exits after the last one
	void stop();

	// Router mode: llama-server without -m starts one llama-server per model (--models-preset). The router
	// runs while a model is loaded or loading; the state above then sums up the models: Starting while one
	// loads, Running while one is loaded, Stopped once none is.
	// Loads `id` (a preset section), starting the router with `routerArgs` first when it isn't running.
	// The preset file must already hold the section.
	void loadRouted(const QString& exe, const QStringList& routerArgs, const QString& routerUrl, const QString& id);
	void unloadRouted(const QString& id);
	// the router's --api-key, for Paddock's own requests to it
	void setRouterKey(const QString& key) { m_routerKey = key; }
	[[nodiscard]] bool isRouted() const { return m_routed; }
	[[nodiscard]] QList<PdRoutedModel> routedModels() const { return m_models; }
	// loading, loaded, sleeping or unloaded (also for ids the router doesn't know)
	[[nodiscard]] QString routedStatus(const QString& id) const;
	// every model the router has loaded is asleep (its memory freed until the next request)
	[[nodiscard]] bool allSleeping() const;

	[[nodiscard]] State state() const { return m_state; }
	[[nodiscard]] bool isActive() const { return m_state == State::Starting || m_state == State::Running; }
	[[nodiscard]] qint64 pid() const { return m_proc ? m_proc->processId() : 0; }
	// llama-server and, with the router, the ones it started
	[[nodiscard]] QList<qint64> processIds() const;
	[[nodiscard]] QDateTime startedAt() const { return m_startedAt; }
	[[nodiscard]] QString baseUrl() const { return m_baseUrl; }
	[[nodiscard]] QString exePath() const { return m_exe; } // of the last start
	[[nodiscard]] const QStringList& lines() const { return m_lines; }
	[[nodiscard]] int exitCode() const { return m_exitCode; }
	[[nodiscard]] QString lastError() const { return m_lastError; }
	[[nodiscard]] qint64 privateBytes() const; // commit charge of llama-server
	[[nodiscard]] qint64 workingSetBytes() const;

	void appendNote(const QString& line); // GUI-side messages into the log

	static QString stateName(State s);
	[[nodiscard]] const PdSpeedSample& lastSpeed() const { return m_speed; }

  signals:
	void stateChanged(PdServerProcess::State state);
	void lineAppended(const QString& line);
	void speedMeasured(const PdSpeedSample& sample);
	// router mode: a model's status changed (failed: it stopped without being asked to)
	void routedStatusChanged(const QString& id, const QString& status, bool failed, int exitCode);

  private:
	void startProcess(const QString& exe, const QStringList& args, const QString& baseUrl, bool routed);
	void setState(State s);
	void onReadyRead();
	[[nodiscard]] QNetworkRequest routerRequest(const QString& path) const;
	void pollHealth();
	void pollModels();
	void updateRoutedState();
	void sendLoad(const QString& id);
	void postModel(const QString& path, const QString& id);
	void append(const QString& line);

	QProcess* m_proc = nullptr;
	QNetworkAccessManager m_net;
	QTimer m_healthTimer;
	State m_state = State::Stopped;
	QStringList m_lines;
	QByteArray m_partial;
	QDateTime m_startedAt;
	QString m_baseUrl;
	QString m_exe;
	QString m_lastError;
	int m_exitCode = 0;
	PdSpeedSample m_speed;
	PdSpeedSample m_pending;
	bool m_stopRequested = false;
	// router mode
	bool m_routed = false;	   // the process is llama.cpp's router
	bool m_routerUp = false;   // it answers /health
	bool m_routedFailed = false; // the last model to go stopped on its own: Crashed once none is left
	QList<PdRoutedModel> m_models;
	QStringList m_toLoad;	   // asked for, not yet loading according to the router
	QStringList m_toUnload;	   // asked to unload, still loaded according to the router
	QStringList m_routerArgs;
	QString m_routerKey;
	bool m_polling = false;
	QTimer m_stopTimer;		   // an unload that hangs: kill the router
	void* m_job = nullptr; // Windows job object: kills the server if we die
};
