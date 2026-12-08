#pragma once

#include <QWidget>

class PdAppContext;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QTreeWidget;

class PdSettingsPage : public QWidget {
	Q_OBJECT
  public:
	explicit PdSettingsPage(PdAppContext* ctx, QWidget* parent = nullptr);

	void checkForUpdates();

  private:
	void refreshLlama();
	void refreshUpdates(const QString& error);
	void installLatest();
	void onDownloadDone(const QString& path);

	PdAppContext* m_ctx;
	QLineEdit* m_llamaDir = nullptr;
	QLabel* m_llamaInfo = nullptr;
	QTreeWidget* m_releases = nullptr;
	QLabel* m_updateStatus = nullptr;
	QPushButton* m_install = nullptr;
	QCheckBox* m_withCudart = nullptr;
	QListWidget* m_modelDirs = nullptr;
	QLineEdit* m_downloadDir = nullptr;
	QLineEdit* m_hfToken = nullptr;
	QCheckBox* m_watchdog = nullptr;
	QSpinBox* m_watchdogMin = nullptr;

	QString m_pendingZip;
	QString m_pendingCudart;
	QStringList m_installZips; // deleted once the install succeeded
};
