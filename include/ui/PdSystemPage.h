#pragma once

#include <QWidget>

class PdAppContext;
class PdMemoryBar;
class QFrame;
class QLabel;
class QTableWidget;
class QVBoxLayout;
class QPushButton;

class PdSystemPage : public QWidget {
	Q_OBJECT
  public:
	explicit PdSystemPage(PdAppContext* ctx, QWidget* parent = nullptr);

  private:
	void refreshStatic();
	void refreshLive();
	void refreshLlama();

	PdAppContext* m_ctx;
	QLabel* m_cpuName = nullptr;
	QLabel* m_cpuDetail = nullptr;
	QFrame* m_gpuCard = nullptr;
	QFrame* m_cpuCard = nullptr;
	QLabel* m_gpuName = nullptr;
	QLabel* m_gpuDetail = nullptr;
	QLabel* m_gpuDevices = nullptr;
	PdMemoryBar* m_vramBar = nullptr;
	PdMemoryBar* m_ramBar = nullptr;
	PdMemoryBar* m_commitBar = nullptr;
	QLabel* m_ramDetail = nullptr;
	QLabel* m_pageFile = nullptr;
	QPushButton* m_pageFileBtn = nullptr;
	QTableWidget* m_disks = nullptr;
	QLabel* m_llama = nullptr;
	QLabel* m_cuda = nullptr;
	QPushButton* m_updatesBtn = nullptr;
};
