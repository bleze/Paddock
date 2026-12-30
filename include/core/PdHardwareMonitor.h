#pragma once

#include "core/PdHardware.h"
#include "core/PdWinGpu.h"

#include <QFutureWatcher>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <QVector>

// Owns the hardware snapshot: gathers the slow, static parts once in the
// background and samples memory / VRAM continuously. Keeps a short history for
// the sparklines.
class PdHardwareMonitor : public QObject {
	Q_OBJECT
  public:
	static constexpr int kHistory = 240; // samples (1 s each)

	explicit PdHardwareMonitor(QObject* parent = nullptr);
	~PdHardwareMonitor() override;

	[[nodiscard]] const PdHardwareSnapshot& snapshot() const { return m_snap; }

	// history series, oldest first
	[[nodiscard]] const QVector<double>& vramUsedHistory() const { return m_vramUsed; }
	[[nodiscard]] const QVector<double>& ramUsedHistory() const { return m_ramUsed; }
	[[nodiscard]] const QVector<double>& commitUsedHistory() const { return m_commitUsed; }
	[[nodiscard]] const QVector<double>& gpuUtilHistory() const { return m_gpuUtil; }
	[[nodiscard]] const QVector<double>& gpuTempHistory() const { return m_gpuTemp; }
	[[nodiscard]] const QVector<double>& gpuPowerHistory() const { return m_gpuPower; }
	[[nodiscard]] const QVector<double>& cpuLoadHistory() const { return m_cpuLoad; }
	[[nodiscard]] double cpuLoadPct() const { return m_cpuLoad.isEmpty() ? 0 : m_cpuLoad.last(); }

	void refreshStatic(const QString& llamaServerExe);

  signals:
	void staticInfoReady();
	void sampled();

  private:
	void sampleMemory();
	void sampleGpu();
	void sampleWinGpu();
	void setGpus(const QList<PdGpuInfo>& gpus);
	static void push(QVector<double>& v, double x);

	PdHardwareSnapshot m_snap;
	QTimer m_memTimer;
	QTimer m_gpuTimer;
	QProcess* m_smi = nullptr;
	std::shared_ptr<PdWinGpu> m_win; // shared with the thread that reads it
	QFutureWatcher<QList<PdGpuInfo>> m_winWatcher;
	QVector<double> m_vramUsed, m_ramUsed, m_commitUsed, m_gpuUtil, m_gpuTemp, m_gpuPower, m_cpuLoad;
	quint64 m_lastIdle = 0, m_lastKernel = 0, m_lastUser = 0;
};
