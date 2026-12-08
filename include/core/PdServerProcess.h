#pragma once

#include <QDateTime>
#include <QNetworkAccessManager>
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
	void stop();

	[[nodiscard]] State state() const { return m_state; }
	[[nodiscard]] bool isActive() const { return m_state == State::Starting || m_state == State::Running; }
	[[nodiscard]] qint64 pid() const { return m_proc ? m_proc->processId() : 0; }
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

  private:
	void setState(State s);
	void onReadyRead();
	void pollHealth();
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
	void* m_job = nullptr; // Windows job object: kills the server if we die
};
