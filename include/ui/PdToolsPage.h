#pragma once

#include "core/PdCodingTools.h"

#include <QWidget>

class PdAppContext;
class QLabel;
class QLineEdit;
class QProcess;
class QPushButton;
class QTreeWidget;

class PdToolsPage : public QWidget {
	Q_OBJECT
  public:
	explicit PdToolsPage(PdAppContext* ctx, QWidget* parent = nullptr);
	// asks for the project folder (recent ones offered) and new / continue / pick; false = cancelled
	static bool chooseStart(QWidget* parent, const QString& id, PdSession* mode, QString* dir);

  private:
	PdToolEndpoint endpoint() const;
	void refresh();
	void showSelected();
	void act(const QString& action);
	void testConnection();
	void startTool();
	void startToolWith(PdSession mode, QString dir, bool ask);
	void installTool();
	QString selectedId() const;

	PdAppContext* m_ctx;
	QList<PdToolStatus> m_tools;
	QLabel* m_endpoint = nullptr;
	QLabel* m_test = nullptr;
	QTreeWidget* m_list = nullptr;
	QLabel* m_detail = nullptr;
	QPushButton* m_applyCfg = nullptr;
	QPushButton* m_removeCfg = nullptr;
	QPushButton* m_writeLauncher = nullptr;
	QPushButton* m_removeLauncher = nullptr;
	QPushButton* m_path = nullptr;
	QPushButton* m_start = nullptr;
	QPushButton* m_install = nullptr;
	QWidget* m_claudeModeRow = nullptr;
	QProcess* m_installProc = nullptr;
	QString m_installing; // tool id
};
