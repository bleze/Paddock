#pragma once

#include <QHash>
#include <QMainWindow>

class PdAppContext;
class PdLaunchPage;
class PdServerPage;
class PdSettingsPage;
class PdSetupDialog;
class QLabel;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QAction;
class QSystemTrayIcon;

class PdMainWindow : public QMainWindow {
	Q_OBJECT
  public:
	explicit PdMainWindow(PdAppContext* ctx, QWidget* parent = nullptr);

	void showPage(const QString& name);
	[[nodiscard]] QStringList pageNames() const { return m_order; }
	[[nodiscard]] PdLaunchPage* launchPage() const { return m_launch; }
	void openSetup();
	// off for --screenshots / --report runs
	void setAutoSetup(bool on) { m_autoSetup = on; }
	// back from the tray (also for a second start of Paddock)
	void showFromTray();
	// quit for real, not into the tray (asks first while the server runs); false when the user said no
	bool quit();
	// a downloaded Paddock installer: main() starts it once this window and the server are gone
	[[nodiscard]] QString pendingInstaller() const { return m_pendingInstaller; }

  protected:
	void closeEvent(QCloseEvent* e) override;

  private:
	void addPage(const QString& name, const QString& label, QWidget* page);
	void refreshStatus();
	void quickStartClicked();
	void updateQuickStart();
	void updateTray();
	void trayMessage(const QString& title, const QString& text, bool warning, bool updateOffer = false);
	// Paddock's own updates (PdAppUpdater)
	void offerUpdate();
	void installUpdate(const QString& installer);

	PdAppContext* m_ctx;
	QListWidget* m_nav = nullptr;
	QStackedWidget* m_stack = nullptr;
	QHash<QString, int> m_index;
	QStringList m_order;
	PdLaunchPage* m_launch = nullptr;
	class PdBenchPage* m_bench = nullptr;
	PdServerPage* m_server = nullptr;
	PdSettingsPage* m_settings = nullptr;
	QLabel* m_statCpu = nullptr;
	QLabel* m_statGpu = nullptr;
	QLabel* m_statMem = nullptr;
	QLabel* m_statServer = nullptr;
	QLabel* m_statHealth = nullptr;
	bool m_checkedUpdates = false;
	PdSetupDialog* m_setup = nullptr;
	bool m_autoSetup = true;
	QPushButton* m_quick = nullptr;
	bool m_toolPending = false; // open the tool once the server is ready
	int m_toolSession = 0;		 // PdSession chosen for it
	QString m_toolDir;			 // project folder chosen for it
	bool m_setupChecked = false;
	QSystemTrayIcon* m_tray = nullptr;
	QAction* m_trayStatus = nullptr;
	QAction* m_trayServer = nullptr;
	QAction* m_trayPause = nullptr;
	bool m_quitting = false;
	bool m_toldAboutTray = false;
	struct UpdateOffer {
		QString version, pageUrl, notes, installerUrl;
		qint64 installerSize = 0;
	} m_offer;
	QAction* m_trayUpdate = nullptr;
	bool m_trayOffersUpdate = false; // the last tray message was about an update
	class QProgressDialog* m_updateProgress = nullptr;
	bool m_updating = false; // closing to install an update
	QString m_pendingInstaller;
};
