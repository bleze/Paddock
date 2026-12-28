#include "core/PdAppUpdater.h"

#include "core/PdSettings.h"
#include "core/PdVersion.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QVersionNumber>

namespace {

// The web page, not GitHub's API: without a login the API answers 60 requests per hour and IP address,
// shared with everything else behind that address. The API is only asked for the release notes.
constexpr const char* kRepoUrl = "https://github.com/bleze/Paddock";
constexpr const char* kNotesUrl = "https://api.github.com/repos/bleze/Paddock/releases/tags/";

QNetworkRequest request(const QUrl& url) {
	QNetworkRequest req(url);
	req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral(PD_APP_NAME "/" PD_VERSION_STRING));
	req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	return req;
}

QString updateDir() {
	return QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(QStringLiteral("Paddock-update"));
}

} // namespace

PdAppUpdater::PdAppUpdater(QObject* parent) : QObject(parent) {
	// installers left from an earlier update (it ran, or the user cancelled it)
	QDir(updateDir()).removeRecursively();
}

QString PdAppUpdater::networkError(const QNetworkReply* reply) {
	const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	if (status == 0)
		return tr("Couldn't reach GitHub (%1).").arg(reply->errorString());
	if (reply->url().host() == QLatin1String("api.github.com") && (status == 403 || status == 429))
		return tr("GitHub refused the request (error %1). It allows a limited number per hour from one internet "
				  "address, shared with other programs. Try again later.")
			.arg(status);
	return tr("GitHub returned an error (%1). Try again later.").arg(status);
}

void PdAppUpdater::check(bool silent) {
	if (m_checking)
		return;
	m_checking = true;
	emit checkingChanged(true);
	QNetworkRequest req = request(QUrl(QString::fromLatin1(kRepoUrl) + QStringLiteral("/releases/latest")));
	req.setTransferTimeout(30000);
	QNetworkReply* reply = m_net.head(req);
	connect(reply, &QNetworkReply::finished, this, [this, reply, silent] {
		reply->deleteLater();
		if (reply->error() != QNetworkReply::NoError) {
			finishCheck();
			emit checkFailed(networkError(reply), silent);
			return;
		}
		// after every redirect (a renamed repository adds one): .../releases/tag/v1.2.3
		static const QRegularExpression tagRe(QStringLiteral("^(.+)/releases/tag/(v?(\\d+\\.\\d+\\.\\d+))$"));
		const QString pageUrl = reply->url().toString(QUrl::RemoveQuery | QUrl::RemoveFragment);
		const QRegularExpressionMatch m = tagRe.match(pageUrl);
		if (!m.hasMatch()) {
			finishCheck();
			emit checkFailed(tr("No release of Paddock was found on GitHub."), silent);
			return;
		}
		const QString version = m.captured(3);
		const QVersionNumber current = QVersionNumber::fromString(QStringLiteral(PD_VERSION_STRING));
		if (QVersionNumber::compare(QVersionNumber::fromString(version), current) <= 0) {
			finishCheck();
			emit upToDate(version, silent);
			return;
		}
		if (silent && PdSettings::skippedAppVersion() == version) {
			finishCheck();
			return;
		}
		// the release workflow attaches exactly one Paddock-<version>-setup.exe
		const QString installer =
			QStringLiteral("%1/releases/download/%2/Paddock-%3-setup.exe").arg(m.captured(1), m.captured(2), version);
		findInstaller({version, pageUrl, installer, 0}, m.captured(2), silent);
	});
}

void PdAppUpdater::findInstaller(Release rel, const QString& tag, bool silent) {
	QNetworkRequest req = request(QUrl(rel.installerUrl));
	req.setTransferTimeout(15000);
	QNetworkReply* reply = m_net.head(req);
	connect(reply, &QNetworkReply::finished, this, [this, reply, rel, tag, silent]() mutable {
		reply->deleteLater();
		// only a 404 says there is no installer; after any other error the download itself may still work
		if (reply->error() == QNetworkReply::NoError)
			rel.installerSize = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
		else if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 404)
			rel.installerUrl.clear();
		fetchNotes(rel, tag, silent);
	});
}

void PdAppUpdater::fetchNotes(Release rel, const QString& tag, bool silent) {
	QNetworkRequest req = request(QUrl(QString::fromLatin1(kNotesUrl) + tag));
	req.setRawHeader("Accept", "application/vnd.github+json");
	req.setTransferTimeout(5000);
	QNetworkReply* reply = m_net.get(req);
	connect(reply, &QNetworkReply::finished, this, [this, reply, rel, silent] {
		reply->deleteLater();
		QString notes; // the update is offered without them when GitHub's API refuses
		if (reply->error() == QNetworkReply::NoError)
			notes = QJsonDocument::fromJson(reply->readAll()).object().value(QStringLiteral("body")).toString();
		finishCheck();
		emit updateAvailable(rel.version, rel.pageUrl, notes, rel.installerUrl, rel.installerSize, silent);
	});
}

void PdAppUpdater::finishCheck() {
	m_checking = false;
	emit checkingChanged(false);
}

void PdAppUpdater::skipVersion(const QString& version) {
	PdSettings::setSkippedAppVersion(version);
}

void PdAppUpdater::download(const QString& installerUrl, qint64 expectedSize) {
	if (m_download || installerUrl.isEmpty())
		return;
	// the name from the release URL, not the reply's: GitHub redirects to an opaque storage key
	QString name = QFileInfo(QUrl(installerUrl).path()).fileName();
	if (!name.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive))
		name = QStringLiteral("Paddock-setup.exe");
	QDir().mkpath(updateDir());
	m_file.setFileName(QDir(updateDir()).filePath(name));
	if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		emit downloadFailed(tr("Can't write %1: %2").arg(QDir::toNativeSeparators(m_file.fileName()), m_file.errorString()));
		return;
	}
	m_expected = expectedSize;
	m_download = m_net.get(request(QUrl(installerUrl)));
	connect(m_download, &QNetworkReply::readyRead, this, [this] {
		if (m_download)
			m_file.write(m_download->readAll());
	});
	connect(m_download, &QNetworkReply::downloadProgress, this, &PdAppUpdater::downloadProgress);
	connect(m_download, &QNetworkReply::finished, this, [this] {
		QNetworkReply* reply = m_download;
		m_download = nullptr;
		reply->deleteLater();
		m_file.write(reply->readAll());
		m_file.close();
		QString error; // stays empty when cancelled
		bool failed = true;
		if (reply->error() == QNetworkReply::NoError) {
			if (m_expected > 0 && m_file.size() != m_expected)
				error = tr("The download is incomplete (%1 of %2 bytes).").arg(m_file.size()).arg(m_expected);
			else
				failed = false;
		} else if (reply->error() != QNetworkReply::OperationCanceledError) {
			error = networkError(reply);
		}
		if (failed) {
			m_file.remove();
			emit downloadFailed(error);
			return;
		}
		emit installerReady(m_file.fileName());
	});
}

void PdAppUpdater::cancelDownload() {
	if (m_download)
		m_download->abort();
}

bool PdAppUpdater::launchInstaller(const QString& path, QString* error) {
	// /SILENT shows only the progress window; /SUPPRESSMSGBOXES and /CLOSEAPPLICATIONS let it close a
	// Paddock that is still exiting instead of asking; /RELAUNCH=1 is read by Paddock.iss to start
	// Paddock again when it is done (a plain silent install, e.g. from winget, doesn't).
	const QStringList args = {QStringLiteral("/SILENT"), QStringLiteral("/SUPPRESSMSGBOXES"), QStringLiteral("/NORESTART"),
							  QStringLiteral("/CLOSEAPPLICATIONS"), QStringLiteral("/RELAUNCH=1")};
	if (QProcess::startDetached(path, args))
		return true;
	if (error)
		*error = tr("Couldn't start the installer. You can run it yourself: %1").arg(QDir::toNativeSeparators(path));
	return false;
}
