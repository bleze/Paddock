#pragma once

#include "core/PdLaunchConfig.h"
#include "core/PdServerProcess.h"

#include <QDateTime>
#include <QJsonObject>
#include <QWidget>

class PdAppContext;
class QCheckBox;
class QComboBox;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QPushButton;
class QSpinBox;
class QTreeWidget;

// Measures real speed on this PC: starts llama-server with each chosen setting (the Configure page's, and
// the Fast, Balanced and Long context presets), times the load, sends a fixed prompt a few times, and keeps
// the results next to the planner's estimate.
class PdBenchPage : public QWidget {
	Q_OBJECT
  public:
	explicit PdBenchPage(PdAppContext* ctx, QWidget* parent = nullptr);
	void selectModel(const QString& id);

  private:
	struct Job {
		QString label;
		PdLaunchConfig cfg;
	};
	enum class Phase { Idle, Loading, Measuring, Stopping };

	void populateModels();
	void start();
	void cancel();
	void nextJob();
	void onState(PdServerProcess::State st);
	void tokenize();
	void runOnce();
	void finishJob(const QString& error);
	void finishAll(const QString& message);
	void addRow(const QJsonObject& r);
	void loadHistory();
	void saveHistory();
	void updateButtons();
	[[nodiscard]] QNetworkReply* post(const QString& path, const QJsonObject& body);

	PdAppContext* m_ctx;
	QNetworkAccessManager* m_net;

	QComboBox* m_model = nullptr;
	QCheckBox* m_useLaunch = nullptr;
	QCheckBox* m_fast = nullptr;
	QCheckBox* m_balanced = nullptr;
	QCheckBox* m_long = nullptr;
	QComboBox* m_promptLen = nullptr;
	QSpinBox* m_gen = nullptr;
	QSpinBox* m_runs = nullptr;
	QPushButton* m_run = nullptr;
	QLabel* m_status = nullptr;
	QTreeWidget* m_results = nullptr;

	QList<QJsonObject> m_history;
	QList<Job> m_jobs;
	Job m_job;
	Phase m_phase = Phase::Idle;
	bool m_running = false;
	bool m_cancelled = false;
	bool m_restoreAfter = false;
	PdLaunchConfig m_restoreCfg;
	QNetworkReply* m_reply = nullptr;
	QDateTime m_loadStart;
	double m_loadSec = 0;
	double m_estimate = 0;
	QList<int> m_promptTokens; // the prompt as token ids, cut to length
	int m_run_ = 0;
	QList<double> m_promptTps;
	QList<double> m_genTps;
	int m_promptN = 0;
	int m_genN = 0;
	qint64 m_peakVram = 0;
	qint64 m_peakCommit = 0;
};
