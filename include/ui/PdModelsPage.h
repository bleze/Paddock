#pragma once

#include <QWidget>

class PdAppContext;
class PdMemoryBar;
class QLabel;
class QPushButton;
class QTreeWidget;

class PdModelsPage : public QWidget {
	Q_OBJECT
  public:
	explicit PdModelsPage(PdAppContext* ctx, QWidget* parent = nullptr);

  private:
	void rebuild();
	void showDetails();
	void refreshAliases();
	QString selectedId() const;

	PdAppContext* m_ctx;
	QTreeWidget* m_tree = nullptr;
	QLabel* m_status = nullptr;
	QLabel* m_details = nullptr;
	PdMemoryBar* m_composition = nullptr;
	QPushButton* m_configure = nullptr;
	QPushButton* m_rescan = nullptr;
	bool m_filling = false;
};
