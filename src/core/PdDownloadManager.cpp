#include "core/PdDownloadManager.h"

#include "core/PdFormat.h"
#include "core/PdHfClient.h"
#include "core/PdVersion.h"

#include <QDir>
#include <QFileInfo>
#include <QNetworkReply>
#include <QStorageInfo>

PdDownloadManager::PdDownloadManager(QObject* parent) : QObject(parent) {}

QString PdDownloadManager::destinationFor(const QString& repo, const QString& path, const QString& destRoot) {
	// unsloth/Qwen4-35B-A3B-GGUF + UD-Q4_K_XL/x.gguf -> <root>/Qwen4-35B-A3B-GGUF/UD-Q4_K_XL/x.gguf
	const QString repoName = repo.section('/', -1);
	return QDir(destRoot).filePath(repoName + "/" + path);
}

QString PdDownloadManager::stateName(PdDownloadItem::State s) {
	switch (s) {
	case PdDownloadItem::State::Queued:
		return QStringLiteral("Queued");
	case PdDownloadItem::State::Running:
		return QStringLiteral("Downloading");
	case PdDownloadItem::State::Done:
		return QStringLiteral("Done");
	case PdDownloadItem::State::Failed:
		return QStringLiteral("Failed");
	case PdDownloadItem::State::Cancelled:
		return QStringLiteral("Cancelled");
	}
	return {};
}

bool PdDownloadManager::enqueue(const QString& repo, const QString& path, qint64 size, const QString& destRoot) {
	return enqueueUrl(PdHfClient::resolveUrl(repo, path), repo + "/" + path, destinationFor(repo, path, destRoot),
					  size);
}

bool PdDownloadManager::enqueueUrl(const QUrl& url, const QString& label, const QString& dest, qint64 size) {
	const QFileInfo fi(dest);
	if (fi.exists() && (size <= 0 || fi.size() == size))
		return false;
	for (const auto& it : m_items)
		if (it.dest == dest && (it.state == PdDownloadItem::State::Queued || it.state == PdDownloadItem::State::Running))
			return true;
	PdDownloadItem item;
	item.repo = label.section('/', 0, -2);
	item.path = label.section('/', -1);
	item.url = url;
	item.dest = dest;
	item.total = size;
	item.received = QFileInfo(dest + ".part").size();
	m_items << item;
	emit itemsChanged();
	startNext();
	return true;
}

void PdDownloadManager::cancel(int index) {
	if (index < 0 || index >= m_items.size())
		return;
	if (index == m_current) {
		finishCurrent(PdDownloadItem::State::Cancelled);
		return;
	}
	if (m_items[index].state == PdDownloadItem::State::Queued) {
		m_items[index].state = PdDownloadItem::State::Cancelled;
		emit itemsChanged();
	}
}

void PdDownloadManager::retry(int index) {
	if (index < 0 || index >= m_items.size())
		return;
	auto& it = m_items[index];
	if (it.state == PdDownloadItem::State::Failed || it.state == PdDownloadItem::State::Cancelled) {
		it.state = PdDownloadItem::State::Queued;
		it.error.clear();
		emit itemsChanged();
		startNext();
	}
}

void PdDownloadManager::clearFinished() {
	QList<PdDownloadItem> keep;
	int newCurrent = -1;
	for (int i = 0; i < m_items.size(); ++i) {
		const auto s = m_items[i].state;
		if (s == PdDownloadItem::State::Queued || s == PdDownloadItem::State::Running) {
			if (i == m_current)
				newCurrent = int(keep.size());
			keep << m_items[i];
		}
	}
	m_items = keep;
	m_current = newCurrent;
	emit itemsChanged();
}

void PdDownloadManager::startNext() {
	if (m_current >= 0)
		return;
	int next = -1;
	for (int i = 0; i < m_items.size(); ++i)
		if (m_items[i].state == PdDownloadItem::State::Queued) {
			next = i;
			break;
		}
	if (next < 0)
		return;
	m_current = next;
	PdDownloadItem& it = m_items[next];
	QDir().mkpath(QFileInfo(it.dest).absolutePath());

	const QString part = it.dest + ".part";
	qint64 have = QFileInfo(part).size();
	if (it.total > 0 && have > it.total)
		have = 0;

	// enough disk space for the rest?
	const QStorageInfo vol(QFileInfo(it.dest).absolutePath());
	if (it.total > 0 && vol.isValid() && vol.bytesAvailable() < (it.total - have) + 256 * PdFormat::MiB) {
		finishCurrent(PdDownloadItem::State::Failed,
					  QStringLiteral("Not enough space on %1 (%2 free, %3 needed)")
						  .arg(vol.rootPath(), PdFormat::bytes(vol.bytesAvailable()),
							   PdFormat::bytes(it.total - have)));
		return;
	}

	m_file.setFileName(part);
	if (!m_file.open(have > 0 ? QIODevice::Append : QIODevice::WriteOnly | QIODevice::Truncate)) {
		finishCurrent(PdDownloadItem::State::Failed, m_file.errorString());
		return;
	}
	it.received = have;
	it.state = PdDownloadItem::State::Running;
	it.error.clear();

	QNetworkRequest req(it.url);
	req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral(PD_APP_NAME "/" PD_VERSION_STRING));
	req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	if (!m_token.isEmpty() && it.url.host().endsWith(QLatin1String("huggingface.co")))
		req.setRawHeader("Authorization", "Bearer " + m_token.toUtf8());
	if (have > 0)
		req.setRawHeader("Range", "bytes=" + QByteArray::number(have) + "-");
	m_firstChunk = true;
	m_reply = m_net.get(req);
	m_rateTimer.start();
	m_emitTimer.start();
	m_rateBytes = have;
	emit itemsChanged();

	connect(m_reply, &QNetworkReply::readyRead, this, [this] {
		if (!m_reply || m_current < 0)
			return;
		PdDownloadItem& cur = m_items[m_current];
		const int http = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const bool first = m_firstChunk;
		m_firstChunk = false;
		if (first && http == 200 && cur.received > 0) {
			// server ignored the Range header: start over
			m_file.resize(0);
			m_file.seek(0);
			cur.received = 0;
			m_rateBytes = 0;
		}
		const QByteArray data = m_reply->readAll();
		if (m_file.write(data) != data.size()) {
			finishCurrent(PdDownloadItem::State::Failed, m_file.errorString());
			return;
		}
		cur.received += data.size();
		if (cur.total <= 0) {
			const qint64 len = m_reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
			if (len > 0)
				cur.total = cur.received - data.size() + len;
		}
		if (m_rateTimer.elapsed() >= 1000) {
			const double secs = m_rateTimer.restart() / 1000.0;
			const double inst = (cur.received - m_rateBytes) / secs;
			cur.bytesPerSec = cur.bytesPerSec > 0 ? cur.bytesPerSec * 0.6 + inst * 0.4 : inst;
			m_rateBytes = cur.received;
		}
		if (m_emitTimer.elapsed() >= 250) {
			m_emitTimer.restart();
			emit itemProgress(m_current);
		}
	});
	connect(m_reply, &QNetworkReply::finished, this, [this] {
		if (!m_reply || m_current < 0)
			return;
		if (m_reply->error() != QNetworkReply::NoError) {
			finishCurrent(PdDownloadItem::State::Failed, m_reply->errorString());
			return;
		}
		finishCurrent(PdDownloadItem::State::Done);
	});
}

void PdDownloadManager::finishCurrent(PdDownloadItem::State state, const QString& error) {
	if (m_current < 0)
		return;
	const int idx = m_current;
	PdDownloadItem& it = m_items[idx];
	if (m_reply) {
		QNetworkReply* r = m_reply;
		m_reply = nullptr;
		r->disconnect(this);
		if (r->isRunning())
			r->abort();
		r->deleteLater();
	}
	if (m_file.isOpen())
		m_file.close();
	it.state = state;
	it.error = error;
	it.bytesPerSec = 0;
	if (state == PdDownloadItem::State::Done) {
		const QString part = it.dest + ".part";
		if (it.total > 0 && QFileInfo(part).size() != it.total) {
			it.state = PdDownloadItem::State::Failed;
			it.error = QStringLiteral("Size mismatch (%1 of %2), will resume on retry")
						   .arg(PdFormat::bytes(QFileInfo(part).size()), PdFormat::bytes(it.total));
		} else {
			QFile::remove(it.dest);
			if (!QFile::rename(part, it.dest)) {
				it.state = PdDownloadItem::State::Failed;
				it.error = QStringLiteral("Could not rename %1").arg(part);
			}
		}
	}
	m_current = -1;
	emit itemsChanged();
	if (it.state == PdDownloadItem::State::Done)
		emit fileCompleted(it.dest);
	startNext();
}
