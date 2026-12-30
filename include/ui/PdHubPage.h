#pragma once

#include "core/PdHfClient.h"
#include "ui/PdFit.h"

#include <QHash>
#include <QSet>
#include <QWidget>

class PdAppContext;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTextBrowser;
class QTreeWidget;
class QTreeWidgetItem;

class PdHubPage : public QWidget {
	Q_OBJECT
  public:
	explicit PdHubPage(PdAppContext* ctx, QWidget* parent = nullptr);

	using Verdict = PdFit::Verdict;
	using Fit = PdFit::Fit;
	[[nodiscard]] Fit evaluate(qint64 bytes, bool moe) const;

  protected:
	void showEvent(QShowEvent* e) override;

  private:
	void search();
	void scanForPc();
	void scanNext();
	void onSearchDone(const QList<PdHfRepo>& repos, const QString& error);
	void onFilesDone(const QString& repo, const QList<PdHfFile>& files, const QString& error);
	void showRepo(const QString& repo);
	void fillFiles(const QString& repo);
	void updateRepoRow(const QString& repo);
	void downloadSelected();
	// the "Get it" tab: a version and the features wanted, turned into the files to download
	void fillPlan(const QString& repo);
	void updatePlan();
	void downloadPlan();
	struct PlanFile {
		QString path;
		qint64 size = 0;
		bool have = false; // already on this PC
	};
	[[nodiscard]] QList<PlanFile> planFiles() const;
	[[nodiscard]] bool haveFile(const QString& repo, const PdHfFile& f, const QHash<QString, qint64>& local) const;
	void rebuildQueue();
	void updateQueueRow(int index);
	void applyFilter();
	[[nodiscard]] bool isMoe(const QString& repo) const;
	[[nodiscard]] QString currentRepo() const;
	// index of the quant that was searched for, -1 if this repository doesn't have it
	[[nodiscard]] int wantedGroup(const QList<PdHfGroup>& groups, bool moe) const;
	// index of the quant group that suits this PC best, -1 if none
	[[nodiscard]] int bestGroup(const QList<PdHfGroup>& groups, bool moe, Fit* fit) const;
	// lower-case file name -> size of every model / table file the app has scanned locally
	[[nodiscard]] QHash<QString, qint64> localFiles() const;
	// quants of this repo that are on this PC (by file name, or by name pattern before the file list loads)
	[[nodiscard]] QStringList localQuants(const QString& repo) const;
	// all files of a quant are here, or its last split part is replaced by a local lookup table (--ple)
	[[nodiscard]] bool groupLocal(const PdHfGroup& g, const QHash<QString, qint64>& local, QString* note) const;

	PdAppContext* m_ctx;
	QLineEdit* m_author = nullptr;
	QLineEdit* m_query = nullptr;
	QComboBox* m_sort = nullptr;
	QPushButton* m_searchBtn = nullptr;
	QPushButton* m_scanBtn = nullptr;
	QCheckBox* m_onlySafe = nullptr;
	QLabel* m_status = nullptr;
	QTreeWidget* m_repos = nullptr;
	QTreeWidget* m_files = nullptr;
	QTextBrowser* m_readme = nullptr;
	QLabel* m_selection = nullptr;
	QLabel* m_best = nullptr;
	QWidget* m_plan = nullptr;
	QLabel* m_planIntro = nullptr;
	QLabel* m_planVersionLabel = nullptr;
	QLabel* m_planFeatures = nullptr;
	QComboBox* m_planQuant = nullptr;
	QLabel* m_planQuantNote = nullptr;
	QWidget* m_planTableRow = nullptr;
	QComboBox* m_planTable = nullptr;
	QLabel* m_planTableNote = nullptr;
	QCheckBox* m_planVision = nullptr;
	QCheckBox* m_planMtp = nullptr;
	QLabel* m_planVisionNote = nullptr;
	QLabel* m_planMtpNote = nullptr; // what a feature costs here, under its checkbox
	QLabel* m_planSummary = nullptr;
	QPushButton* m_planDownload = nullptr;
	QString m_planRepo;
	qint64 m_tableRoom = -1;	  // RAM left for a lookup table, from the local model's plan (-1 = not local)
	double m_tableMsPerGiB = 0; // extra ms per token per GiB of table read from the SSD
	double m_localTps = 0;		 // measured speed of this repo's model on this PC (0 = not here / not measured)
	QList<PdHfGroup> m_planGroups;
	QPushButton* m_download = nullptr;
	QTreeWidget* m_queue = nullptr;

	QString m_wantedQuant; // a version typed in the search box: only repositories that have it are shown
	QString m_wantedRepo; // the repository of a pasted link or "author/repository": selected when found
	QList<PdHfRepo> m_results;
	QHash<QString, QList<PdHfFile>> m_fileCache;
	QStringList m_scanQueue;
	QSet<QString> m_pending;
	bool m_scanning = false;
	bool m_searchedOnce = false;
};
