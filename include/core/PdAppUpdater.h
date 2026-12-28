#pragma once

#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>

// Paddock's own updates: reads the latest release of bleze/Paddock from where
// github.com/.../releases/latest redirects to, and downloads its installer.
//
// check(silent=true) is the start-up check: a version the user skipped is not offered again (the next
// one is). check(silent=false) is "Check now" and always reports, skipped or not.
//
// The installer can't replace Paddock.exe and the Qt DLLs while this process has them open, so
// installerReady() only hands over the downloaded file. The window quits, and main() starts the
// installer with launchInstaller() once the window, the server and its job object are gone.
class PdAppUpdater : public QObject {
	Q_OBJECT
  public:
	explicit PdAppUpdater(QObject* parent = nullptr);

	void check(bool silent);
	[[nodiscard]] bool isChecking() const { return m_checking; }
	// silent checks stop offering this version
	static void skipVersion(const QString& version);

	void download(const QString& installerUrl, qint64 expectedSize);
	void cancelDownload();
	[[nodiscard]] bool isDownloading() const { return m_download != nullptr; }

	// what went wrong with a request to GitHub: unreachable, refused by the API's limit, or another error
	[[nodiscard]] static QString networkError(const QNetworkReply* reply);

	// Runs the Inno Setup installer silently (per-user install, so no UAC prompt); it closes what is
	// still open, installs over the current version and starts Paddock again (/RELAUNCH=1).
	static bool launchInstaller(const QString& path, QString* error = nullptr);

  signals:
	// version without the leading v; installerUrl is empty when the release has no setup.exe
	void updateAvailable(const QString& version, const QString& pageUrl, const QString& notes,
						 const QString& installerUrl, qint64 installerSize, bool silent);
	void upToDate(const QString& latest, bool silent);
	void checkFailed(const QString& error, bool silent);
	void checkingChanged(bool checking);

	void downloadProgress(qint64 received, qint64 total);
	void downloadFailed(const QString& error); // empty when cancelled
	void installerReady(const QString& path);

  private:
	struct Release {
		QString version, pageUrl, installerUrl;
		qint64 installerSize = 0; // 0 when unknown
	};
	void findInstaller(Release rel, const QString& tag, bool silent);
	void fetchNotes(Release rel, const QString& tag, bool silent);
	void finishCheck();

	QNetworkAccessManager m_net;
	bool m_checking = false;
	QPointer<QNetworkReply> m_download;
	QFile m_file;
	qint64 m_expected = 0;
};
