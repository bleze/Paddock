#pragma once

#include "core/PdWebPolicy.h"

#include <QDialog>
#include <QSet>

class QComboBox;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QLocalServer;
class QLocalSocket;
class QPushButton;
class QTimer;
class QTreeWidget;

// Web activity: what Llama Chat's web tools did (live from the log) and the site rules they follow.
class PdWebActivityDialog : public QDialog {
	Q_OBJECT
  public:
	explicit PdWebActivityDialog(QWidget* parent = nullptr);

  protected:
	void showEvent(QShowEvent* e) override;
	void hideEvent(QHideEvent* e) override;

  private:
	void loadRules();
	void saveRules();
	void addEntry(bool allow);
	void ruleForSelected(bool allow);
	void readLog(bool fromStart);
	void clearLog();
	void updateButtons();

	PdWebPolicy m_policy;
	QComboBox* m_unknown = nullptr;
	QCheckBox* m_searches = nullptr;
	QListWidget* m_allowed = nullptr;
	QListWidget* m_blocked = nullptr;
	QLineEdit* m_entry = nullptr;
	QPushButton* m_remove = nullptr;
	QTreeWidget* m_log = nullptr;
	QPushButton* m_blockSite = nullptr;
	QPushButton* m_allowSite = nullptr;
	QLabel* m_summary = nullptr;
	QTimer* m_poll = nullptr;
	qint64 m_logPos = 0;
	int m_counts[3] = {0, 0, 0}; // ok, blocked, failed
};

// Answers the --mcp-web process when the rules say "ask": a small always-on-top question per site.
// "Allow for now" lasts until Paddock closes.
class PdWebAsk : public QObject {
	Q_OBJECT
  public:
	explicit PdWebAsk(QWidget* window);

  private:
	void onConnection();
	void ask(QLocalSocket* sock, const QString& host, const QString& url);

	QWidget* m_window;
	QLocalServer* m_server;
	QSet<QString> m_allowedNow; // hosts allowed until Paddock closes
	QSet<QString> m_blockedNow;
};
