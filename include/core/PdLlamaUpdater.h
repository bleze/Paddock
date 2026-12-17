#pragma once

#include <QDateTime>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QStringList>
#include <QUrl>

// What is installed in the configured llama.cpp folder.
struct PdLlamaInstall {
	QString dir;
	QString exe;
	bool exists = false;
	int build = 0;			  // "build 13026"
	QString versionText;	  // first lines of --version
	QString variant;		  // "cuda-13.5", "vulkan", "cpu" ...
	QString buildCuda;		  // "13.5" for CUDA builds
	bool hasGgmlCuda = false; // ggml-cuda.dll present
	QStringList cudaDlls;	  // cudart/cublas DLLs found
	QStringList missingCudaDlls;
	QString driverCuda;		  // highest CUDA version the driver supports, from nvidia-smi
	bool hasRouter = false;	  // router mode: llama-server without -m runs a llama-server per model (--models-preset)
	bool hasSleep = false;	  // --sleep-idle-seconds: frees the model's memory while idle, wakes on a request
	bool hasCors = false;	  // --cors-origins: which web pages may call the server from a browser
	[[nodiscard]] bool cudaOk() const { return !hasGgmlCuda || missingCudaDlls.isEmpty(); }
	[[nodiscard]] bool driverTooOld() const;
};

struct PdLlamaRelease {
	int build = 0;
	QString tag;
	QDateTime published;
	QString summary; // first change line of the release notes
	QUrl zipUrl;
	QString zipName;
	qint64 zipSize = 0;
	QUrl cudartUrl;
	QString cudartName;
	qint64 cudartSize = 0;
};

class PdLlamaUpdater : public QObject {
	Q_OBJECT
  public:
	explicit PdLlamaUpdater(QObject* parent = nullptr);

	// blocking (runs llama-server --version and nvidia-smi); call off the UI thread
	[[nodiscard]] static PdLlamaInstall inspect(const QString& llamaDir);
	[[nodiscard]] static QString findLlamaDir(); // best guess on first run
	// highest CUDA version the NVIDIA driver supports ("13.5"), empty without NVIDIA; blocking
	[[nodiscard]] static QString driverCudaVersion();
	// Removes older llama.cpp release builds next to currentDir so that `keep` builds remain (current
	// included). Only folders named like a release zip (llama-bNNNN-bin-win-...) that hold llama-server.exe
	// and no sub-folders count, so a folder with models or other files of yours is never touched; inUseDir
	// (the running server's build) is skipped too. Returns the removed folders; *freed gets their size.
	static QStringList pruneOldBuilds(const QString& currentDir, const QString& inUseDir, int keep, qint64* freed);
	// pick a release variant ("cuda-13.5", "vulkan", "cpu" ...) for this PC
	[[nodiscard]] static QString recommendVariant(const QStringList& variants, const QString& driverCuda,
												  const QStringList& adapters, QString* why = nullptr);

	void checkForUpdates(const PdLlamaInstall& local);
	// extracts zip into a sibling folder of the current install and carries the
	// CUDA runtime DLLs over (or extracts cudartZip when given)
	// targetRoot: folder that receives the new build's folder (default: next to the current install)
	void install(const QString& zipPath, const QString& cudartZip, const PdLlamaInstall& current,
				 const QString& targetRoot = {});

	[[nodiscard]] const QList<PdLlamaRelease>& newer() const { return m_newer; }
	[[nodiscard]] QDateTime localBuildDate() const { return m_localDate; }
	// x64 variants offered by the newest release seen in the last check
	[[nodiscard]] QStringList variants() const { return m_variants; }

  signals:
	void updatesChecked(const QString& error);
	void installFinished(const QString& newDir, const QString& error);
	void installProgress(const QString& message);

  private:
	QNetworkAccessManager m_net;
	QList<PdLlamaRelease> m_newer; // newest first
	QDateTime m_localDate;
	QStringList m_variants;
};
