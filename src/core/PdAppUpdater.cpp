#include "core/PdAppUpdater.h"

#include "core/PdSettings.h"
#include "core/PdVersion.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QStandardPaths>
#include <QVersionNumber>

namespace {

constexpr const char* kLatestUrl = "https://api.github.com/repos/bleze/Paddock/releases/latest";

QNetworkRequest request(const QUrl& url) {
	QNetworkRequest req(url);
	req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral(PD_APP_NAME "/" PD_VERSION_STRING));
	req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	return req;
}

QString stripV(QString tag) {
	if (tag.startsWith(QLatin1Char('v'), Qt::CaseInsensitive))
		tag.remove(0, 1);
	return tag;
}

QString updateDir() {
	return QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(QStringLiteral("Paddock-update"));
}

} // namespace

PdAppUpdater::PdAppUpdater(QObject* parent) : QObject(parent) {
	// installers left from an earlier update (it ran, or the user cancelled it)
	QDir(updateDir()).removeRecursively();
}

void PdAppUpdater::check(bool silent) {
	if (m_checking)
		return;
	m_checking = true;
	emit checkingChanged(true);
	QNetworkRequest req = request(QUrl(QString::fromLatin1(kLatestUrl)));
	req.setRawHeader("Accept", "application/vnd.github+json");
	req.setTransferTimeout(30000);
	QNetworkReply* reply = m_net.get(req);
	connect(reply, &QNetworkReply::finished, this, [this, reply, silent] {
		reply->deleteLater();
		m_checking = false;
		emit checkingChanged(false);
		if (reply->error() != QNetworkReply::NoError) {
			emit checkFailed(reply->errorString(), silent);
			return;
		}
		const QJsonObject rel = QJsonDocument::fromJson(reply->readAll()).object();
		const QString version = stripV(rel.value(QStringLiteral("tag_name")).toString());
		const QVersionNumber latest = QVersionNumber::fromString(version);
		if (latest.isNull()) {
			emit checkFailed(tr("GitHub sent an answer Paddock doesn't understand."), silent);
			return;
		}
		const QVersionNumber current = QVersionNumber::fromString(QStringLiteral(PD_VERSION_STRING));
		if (QVersionNumber::compare(latest, current) <= 0) {
			emit upToDate(version, silent);
			return;
		}
		if (silent && PdSettings::skippedAppVersion() == version)
			return;
		// the release workflow attaches exactly one Paddock-<version>-setup.exe
		QString url;
		qint64 size = 0;
		for (const QJsonValue& v : rel.value(QStringLiteral("assets")).toArray()) {
			const QJsonObject a = v.toObject();
			if (a.value(QStringLiteral("name")).toString().endsWith(QLatin1String("-setup.exe"), Qt::CaseInsensitive)) {
				url = a.value(QStringLiteral("browser_download_url")).toString();
				size = a.value(QStringLiteral("size")).toInteger();
				break;
			}
		}
		emit updateAvailable(version, rel.value(QStringLiteral("html_url")).toString(),
							 rel.value(QStringLiteral("body")).toString(), url, size, silent);
	});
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
			error = reply->errorString();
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
