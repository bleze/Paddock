#pragma once

#include "core/PdCodingTools.h"

#include <QDateTime>
#include <QHash>
#include <QWidget>

class PdAppContext;
class QLabel;
class QLineEdit;
class QNetworkAccessManager;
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
	QString switchHint() const; // the aliases a tool can switch to
	void refresh();
	void showSelected();
	void act(const QString& action);
	void testConnection();
	void startTool();
	void startToolWith(PdSession mode, QString dir, bool ask);
	void installTool();
	void updateTool();
	void runInstall(const QString& id, bool update);
	// installed versions (when an exe changed) and, at most every few hours, the newest published ones
	void checkVersions(bool force);
	void showVersions();
	// the newer version this tool can move to, or empty when it is current or that isn't known yet
	[[nodiscard]] QString updateFor(const PdToolStatus& t) const;
	[[nodiscard]] QString versionText(const PdToolStatus& t) const;
	[[nodiscard]] static bool replacesFiles(const QString& id);
	QString selectedId() const;

	PdAppContext* m_ctx;
	QList<PdToolStatus> m_tools;
	QLabel* m_endpoint = nullptr;
	QLabel* m_test = nullptr;
	QTreeWidget* m_list = nullptr;
	QLabel* m_detail = nullptr;
	QLabel* m_detailIcon = nullptr;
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
	bool m_installIsUpdate = false;
	QPushButton* m_update = nullptr;
	struct Installed {
		QString exe;
		QDateTime modified;
		QString version; // empty while --version runs, or when it printed none
		bool done = false;
	};
	QHash<QString, Installed> m_installed; // per tool id
	QHash<QString, QString> m_latest;	   // newest published version per tool id
	QDateTime m_latestAt;
	QNetworkAccessManager* m_net = nullptr;
	// a start that waits for an update to finish
	struct PendingStart {
		QString id;
		PdSession mode = PdSession::New;
		QString dir;
	};
	PendingStart m_afterUpdate;
	PendingStart m_afterServer; // a start that waits for llama-server to finish loading
};
