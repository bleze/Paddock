#pragma once

#include "core/PdHfClient.h"
#include "ui/PdFit.h"

#include <QDialog>

class PdAppContext;
class PdLlamaUpdater;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QProgressBar;
class QPushButton;
class QStackedWidget;
class QTreeWidget;

// First-run setup: hardware check, folders, llama.cpp (+ CUDA runtime) and a starter model.
// Kept alive by the main window so downloads and the install finish after it is closed.
class PdSetupDialog : public QDialog {
	Q_OBJECT
  public:
	explicit PdSetupDialog(PdAppContext* ctx, QWidget* parent = nullptr);

	enum Step { Welcome, Folders, Llama, Model, Done, StepCount };
	void goTo(int step);

  private:
	QWidget* buildWelcome();
	QWidget* buildFolders();
	QWidget* buildLlama();
	QWidget* buildModel();
	QWidget* buildDone();

	void refreshWelcome();
	void refreshFolders();
	void enterLlama();
	void onReleases(const QString& error);
	void refreshLlamaState();
	void startLlamaInstall();
	void tryInstallLlama();
	void enterModel();
	void updateModelIntro(); // the "you already have" line, from the current scan
	void onModelSearch(const QList<PdHfRepo>& repos, const QString& error);
	void onModelFiles(const QString& repo, const QList<PdHfFile>& files, const QString& error);
	void scanNextModel();
	void showCandidates();
	void downloadModel();
	void refreshDone();
	void updateButtons();
	void updateProgress();
	void finish();

	[[nodiscard]] QString llamaRoot() const;
	[[nodiscard]] QString modelsDir() const;
	[[nodiscard]] bool llamaOk() const;

	PdAppContext* m_ctx;
	PdLlamaUpdater* m_updater = nullptr; // own instance: no interference with Settings
	PdHfClient* m_hf = nullptr;			 // own instance: no interference with the Hugging Face page
	int m_step = Welcome;

	QListWidget* m_steps = nullptr;
	QStackedWidget* m_pages = nullptr;
	QPushButton* m_back = nullptr;
	QPushButton* m_next = nullptr;

	// welcome
	QLabel* m_hwText = nullptr;
	QStringList m_adapters;
	QString m_driverCuda;
	bool m_probed = false;

	// folders
	QLineEdit* m_llamaRootEdit = nullptr;
	QLabel* m_existingLlama = nullptr;
	QTreeWidget* m_drives = nullptr;
	QLineEdit* m_modelsEdit = nullptr;
	QLabel* m_foldersNote = nullptr;
	bool m_modelsEdited = false;

	// llama.cpp
	QLabel* m_llamaState = nullptr;
	QCheckBox* m_reinstall = nullptr;
	QLabel* m_variantLabel = nullptr;
	QComboBox* m_variant = nullptr;
	QLabel* m_variantWhy = nullptr;
	QLabel* m_releaseInfo = nullptr;
	QPushButton* m_install = nullptr;
	QProgressBar* m_llamaBar = nullptr;
	QLabel* m_llamaStatus = nullptr;
	bool m_releasesLoaded = false;
	QString m_checkedVariant;
	bool m_installing = false;
	bool m_llamaInstalled = false;
	QString m_zipPath;
	QString m_cudartPath;
	QString m_installRoot;

	// model
	QLabel* m_modelIntro = nullptr;
	QTreeWidget* m_models = nullptr;
	QPushButton* m_download = nullptr;
	QCheckBox* m_wantVision = nullptr;
	QCheckBox* m_wantMtp = nullptr;
	QProgressBar* m_modelBar = nullptr;
	QLabel* m_modelStatus = nullptr;
	struct Candidate {
		PdHfRepo repo;
		PdHfGroup group;
		PdFit::Fit fit;
		bool local = false;
		PdHfGroup vision; // recommended projector (no files = none offered)
		PdHfGroup mtp;	  // recommended MTP head file
	};
	[[nodiscard]] const Candidate* selectedCandidate() const;
	void updateExtras();
	QList<PdHfRepo> m_repoList;
	QStringList m_scanQueue;
	int m_inFlight = 0;
	int m_scanned = 0;
	bool m_modelSearchStarted = false;
	QList<Candidate> m_candidates;
	QStringList m_modelDests;
	QString m_modelName;

	// done
	QLabel* m_summary = nullptr;
};
