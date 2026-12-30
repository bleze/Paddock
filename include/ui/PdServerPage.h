#pragma once

#include "core/PdDiagnostics.h"
#include "core/PdServerProcess.h"

#include <QElapsedTimer>
#include <QWidget>

class PdAppContext;
class PdSparkline;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QFrame;

class PdServerPage : public QWidget {
	Q_OBJECT
  public:
	explicit PdServerPage(PdAppContext* ctx, QWidget* parent = nullptr);

	[[nodiscard]] QString healthSummary() const { return m_healthSummary; }

  signals:
	void healthChanged(const QString& summary, int level); // level: 0 ok, 1 warn, 2 critical
	void crashDiagnosed(const QString& title);

  private:
	void onState(PdServerProcess::State s);
	void onLine(const QString& line);
	void onSample();
	void refreshHeader();
	void rebuildLog();
	void syncFollow(); // "Follow" as the scroll bar has it: on at the end, off elsewhere
	void scrollLogToEnd();
	void diagnose(int exitCode);
	void showDiagnosis(const PdDiagnosis& d, const QString& reportPath);

	PdAppContext* m_ctx;
	PdRunStats m_stats;
	int m_lowCommitStrikes = 0;
	QElapsedTimer m_lastProgress; // since llama-server last logged a reply in progress
	QElapsedTimer m_slowClocks;	  // since a GPU's memory clock dropped during that reply
	QString m_healthSummary;

	QLabel* m_state = nullptr;
	QLabel* m_info = nullptr;
	[[nodiscard]] QString speedText() const;
	QPushButton* m_open = nullptr;
	QPushButton* m_web = nullptr;
	QPushButton* m_stop = nullptr;
	QPushButton* m_restart = nullptr;
	PdSparkline* m_gpuUtil = nullptr;
	PdSparkline* m_gpuTemp = nullptr;
	PdSparkline* m_vram = nullptr;
	PdSparkline* m_cpu = nullptr;
	PdSparkline* m_ram = nullptr;
	PdSparkline* m_commit = nullptr;
	QLabel* m_health = nullptr;
	QFrame* m_diagCard = nullptr;
	QLabel* m_diag = nullptr;
	QPlainTextEdit* m_log = nullptr;
	QLineEdit* m_filter = nullptr;
	QCheckBox* m_follow = nullptr;
	bool m_logUpdating = false; // the log scrolls because of Paddock, not the user
	QCheckBox* m_watchdog = nullptr;
	QStringList m_lastRunLines;
	QStringList m_lastArgs;
	QString m_lastExe;
};
