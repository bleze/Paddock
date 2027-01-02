#pragma once

#include <QStringList>
#include <QWidget>

#include "core/PdHfClient.h"

class PdAppContext;
class PdLlamaUpdater;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
struct PdLocalModel;

// One button for someone who only has Paddock for their photos in Mosavo: it gets llama.cpp and a model that
// can see pictures and fits this PC, lets the home network in with a key, and starts Paddock with Windows.
// Nothing here is only for Mosavo: what it ends with is the same server any other program can use.
class PdMosavoPage : public QWidget {
	Q_OBJECT
  public:
	explicit PdMosavoPage(PdAppContext* ctx, QWidget* parent = nullptr);

  private:
	enum Step { Engine, Model, Network, Startup, StepCount };
	enum class Mark { Todo, Busy, Ok, Problem };
	struct Choice {
		QString name; // as people say it
		QString repo;
		QString file;
		qint64 bytes = 0; // about, with the projector; to say before it is looked up
	};

	void start();
	void next(); // the first step that isn't done yet
	void fail(Step step, const QString& why);
	void getEngine();
	void onReleases(const QString& error);
	void tryInstall();
	void getModel();
	void onFiles(const QString& repo, const QList<PdHfFile>& files, const QString& error);
	void useModel(const PdLocalModel& m);
	void openNetwork();
	void refresh();
	void updateProgress();
	void setMark(Step step, Mark mark, const QString& text);

	[[nodiscard]] bool engineOk() const;
	[[nodiscard]] Choice choice() const;
	// the model it chose, or another that was chosen here before, when it is on this PC with its projector
	[[nodiscard]] const PdLocalModel* localModel() const;
	[[nodiscard]] bool modelInUse() const;
	[[nodiscard]] bool networkOk() const;

	PdAppContext* m_ctx;
	PdLlamaUpdater* m_updater;
	PdHfClient* m_hf;
	bool m_running = false;
	bool m_firewall = false; // as last looked up
	bool m_lookedUp = false;

	QStringList m_adapters;
	QString m_driverCuda;
	bool m_probed = false;
	QString m_variant;
	QString m_zip, m_cudart;
	bool m_installing = false;
	QStringList m_modelFiles;
	bool m_waitsForScan = false;

	QLabel* m_intro = nullptr;
	QLabel* m_marks[StepCount] = {};
	QLabel* m_texts[StepCount] = {};
	QProgressBar* m_bar = nullptr;
	QPushButton* m_go = nullptr;
	QWidget* m_connect = nullptr;
	QLineEdit* m_address = nullptr;
	QLineEdit* m_key = nullptr;
};
