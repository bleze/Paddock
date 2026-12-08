#pragma once

#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

// Resource trend recorded while the server runs.
struct PdRunStats {
	QDateTime started;
	QDateTime ended;
	qint64 minCommitAvail = -1;
	qint64 minRamAvail = -1;
	qint64 peakVramUsed = 0;
	qint64 vramTotal = 0;
	qint64 peakPrivateBytes = 0;
	int peakGpuTempC = 0;
	bool watchdogStopped = false;
	QString watchdogReason;
};

struct PdWindowsEvent {
	QDateTime time;
	QString source;
	int id = 0;
	QString message;
};

struct PdDiagnosis {
	QString title;			 // one line
	QString explanation;	 // what most likely happened
	QStringList fixes;		 // what to change
	QStringList evidence;	 // log lines / numbers that support it
	bool confident = false;
};

namespace PdDiagnostics {

// Windows events between `from` and `to` that matter for llama-server crashes:
// low-virtual-memory (Resource-Exhaustion 2004), GPU driver resets (nvlddmkm
// 153/4101 etc.) and application crash records for llama-server.exe.
// Blocking (runs PowerShell); call off the UI thread.
[[nodiscard]] QList<PdWindowsEvent> recentEvents(const QDateTime& from, const QDateTime& to);

[[nodiscard]] QString describeExitCode(int code);

[[nodiscard]] PdDiagnosis analyze(int exitCode, const QStringList& log, const PdRunStats& stats,
								  const QList<PdWindowsEvent>& events);

} // namespace PdDiagnostics
