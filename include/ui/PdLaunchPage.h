#pragma once

#include "core/PdLaunchConfig.h"
#include "core/PdPlanner.h"

#include <QTimer>
#include <QWidget>

class PdAppContext;
class PdMemoryBar;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QHBoxLayout;
class QVBoxLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QSlider;
class QSpinBox;

class PdLaunchPage : public QWidget {
	Q_OBJECT
  public:
	explicit PdLaunchPage(PdAppContext* ctx, QWidget* parent = nullptr);

	void selectModel(const QString& id);
	[[nodiscard]] const PdPlan& plan() const { return m_plan; }

  private:
	QWidget* buildForm();
	QWidget* buildPlanPanel();
	void populateModels();
	// table files and vision projectors that fit this model, and nothing else
	void fillCompanions(const PdLocalModel* m);
	[[nodiscard]] bool visionHdAvailable() const; // the chosen projector is Qwen-VL
	void updateVisionHd();
	void loadConfig(const PdLaunchConfig& c);
	void rebuildGpuChoices();
	PdLaunchConfig readConfig() const;
	void onChanged();
	void recompute();
	void applyRecommendation(PdProfile profile);
	// hardware as it was before our own llama-server started (its memory is not "other programs")
	[[nodiscard]] PdHardwareSnapshot planningSnapshot() const;
	void startOrStop();
	void startServer(bool switchPage);
	void saveBat();
	void makeShortcut();
	void updateContextRange();
	void updateServerButtons();
	[[nodiscard]] const PdLocalModel* currentModel() const;
	[[nodiscard]] bool portBusy(const PdLaunchConfig& c) const;
	[[nodiscard]] QString batPath() const;

	PdAppContext* m_ctx;
	PdLaunchConfig m_cfg;
	PdPlan m_plan;
	bool m_updating = false;
	bool m_provisional = false; // recommended before hardware detection finished
	QStringList m_reasons;
	QString m_profile; // preset the shown settings came from (PdLaunchConfig::profile)
	QTimer m_saveTimer;
	QTimer m_recomputeTimer;

	// form
	QComboBox* m_model = nullptr;
	QComboBox* m_ple = nullptr;
	QComboBox* m_vision = nullptr;
	QCheckBox* m_visionHd = nullptr;
	QFormLayout* m_modelForm = nullptr;
	QCheckBox* m_lookupCpu = nullptr;
	QLineEdit* m_alias = nullptr;
	QSlider* m_ctxSlider = nullptr;
	QSpinBox* m_ctxSpin = nullptr;
	QLabel* m_ctxInfo = nullptr;
	QComboBox* m_cacheK = nullptr;
	QComboBox* m_cacheV = nullptr;
	QSpinBox* m_parallel = nullptr;
	QComboBox* m_fa = nullptr;
	QSpinBox* m_batch = nullptr;
	QSpinBox* m_ubatch = nullptr;
	QRadioButton* m_autoFit = nullptr;
	QRadioButton* m_manualFit = nullptr;
	QSpinBox* m_fitt = nullptr;
	QSpinBox* m_ngl = nullptr;
	QSpinBox* m_ncmoe = nullptr;
	QSpinBox* m_moeCache = nullptr;
	QFormLayout* m_placeForm = nullptr;
	QWidget* m_gpuRow = nullptr; // one checkbox per GPU, shown with two or more
	QHBoxLayout* m_gpuRowLayout = nullptr;
	QList<QCheckBox*> m_gpuChecks;
	QString m_loadedGpus; // config value until the checkboxes exist
	QLineEdit* m_tsplit = nullptr;
	QVBoxLayout* m_expectLayout = nullptr;
	QList<PdMemoryBar*> m_moreVramBars; // GPUs after the first
	QSpinBox* m_threads = nullptr;
	QSpinBox* m_threadsBatch = nullptr;
	QCheckBox* m_repack = nullptr;
	QComboBox* m_cram = nullptr;
	QComboBox* m_loadMode = nullptr;
	QCheckBox* m_jinja = nullptr;
	QCheckBox* m_webAccess = nullptr;
	QComboBox* m_reasoning = nullptr;
	QCheckBox* m_reasoningPreserve = nullptr;
	QCheckBox* m_setSampling = nullptr;
	QDoubleSpinBox* m_temp = nullptr;
	QDoubleSpinBox* m_topP = nullptr;
	QSpinBox* m_topK = nullptr;
	QDoubleSpinBox* m_minP = nullptr;
	QComboBox* m_specType = nullptr;
	QSpinBox* m_specNMax = nullptr;
	QLineEdit* m_draftModel = nullptr;
	QComboBox* m_host = nullptr;
	QSpinBox* m_port = nullptr;
	QLineEdit* m_apiKey = nullptr;
	QLineEdit* m_extra = nullptr;

	// plan panel
	PdMemoryBar* m_vramBar = nullptr;
	PdMemoryBar* m_ramBar = nullptr;
	PdMemoryBar* m_commitBar = nullptr;
	QLabel* m_speed = nullptr;
	QLabel* m_speedDetail = nullptr;
	QLabel* m_placement = nullptr;
	QLabel* m_checks = nullptr;
	QLabel* m_why = nullptr;
	QPlainTextEdit* m_command = nullptr;
	QPushButton* m_start = nullptr;
	QList<QPushButton*> m_profileButtons; // Fast, Balanced, Long context
};
