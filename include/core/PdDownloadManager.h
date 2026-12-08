#pragma once

#include <QElapsedTimer>
#include <QFile>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QUrl>

class QNetworkReply;

struct PdDownloadItem {
	enum class State { Queued, Running, Done, Failed, Cancelled };
	QString repo; // Hugging Face repo, or a label for plain URLs
	QString path; // path inside the repo / display name
	QUrl url;
	QString dest; // final file on disk
	qint64 total = 0;
	qint64 received = 0;
	double bytesPerSec = 0;
	State state = State::Queued;
	QString error;
};

// Sequential, resumable downloads from Hugging Face (.part files + HTTP Range).
class PdDownloadManager : public QObject {
	Q_OBJECT
  public:
	explicit PdDownloadManager(QObject* parent = nullptr);

	void setToken(const QString& token) { m_token = token; }
	// returns false if the file is already complete on disk
	bool enqueue(const QString& repo, const QString& path, qint64 size, const QString& destRoot);
	// plain URL download (GitHub release assets)
	bool enqueueUrl(const QUrl& url, const QString& label, const QString& dest, qint64 size);
	void cancel(int index);
	void retry(int index);
	void clearFinished();

	[[nodiscard]] const QList<PdDownloadItem>& items() const { return m_items; }
	[[nodiscard]] bool busy() const { return m_current >= 0; }
	static QString destinationFor(const QString& repo, const QString& path, const QString& destRoot);
	static QString stateName(PdDownloadItem::State s);

  signals:
	void itemsChanged();
	void itemProgress(int index);
	void fileCompleted(const QString& dest);

  private:
	void startNext();
	void finishCurrent(PdDownloadItem::State state, const QString& error = {});

	QNetworkAccessManager m_net;
	QList<PdDownloadItem> m_items;
	int m_current = -1;
	QPointer<QNetworkReply> m_reply;
	QFile m_file;
	bool m_firstChunk = false; // the ignored-Range check only applies to the first chunk of a reply
	QElapsedTimer m_rateTimer;
	qint64 m_rateBytes = 0;
	QElapsedTimer m_emitTimer;
	QString m_token;
};
