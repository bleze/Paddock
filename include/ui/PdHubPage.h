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
	void rebuildQueue();
	void updateQueueRow(int index);
	void applyFilter();
	[[nodiscard]] bool isMoe(const QString& repo) const;
	[[nodiscard]] QString currentRepo() const;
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
	QPushButton* m_download = nullptr;
	QTreeWidget* m_queue = nullptr;

	QList<PdHfRepo> m_results;
	QHash<QString, QList<PdHfFile>> m_fileCache;
	QStringList m_scanQueue;
	QSet<QString> m_pending;
	bool m_scanning = false;
	bool m_searchedOnce = false;
};
