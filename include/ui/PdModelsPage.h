#pragma once

#include "core/PdMakers.h"

#include <QColor>
#include <QHash>
#include <QList>
#include <QWidget>

class PdAppContext;
class PdMemoryBar;
class QLabel;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QTreeWidget;

// What a model card shows, worked out once per scan (the planner estimate is not free).
struct PdModelCard {
	QString id;
	QString name;
	QString sub;   // "Qwen · quantized by Unsloth"
	QString alias;
	QString facts; // "35B · 3B active · UD-Q4_K_XL · 43.3 GB · 1M context"
	QString speed; // "62 tok/s measured" / "≈ 57 tok/s estimated"
	bool measured = false;
	QList<QPair<QString, QColor>> badges;
	PdMaker maker;
};

class PdModelsPage : public QWidget {
	Q_OBJECT
  public:
	explicit PdModelsPage(PdAppContext* ctx, QWidget* parent = nullptr);

  private:
	void rebuild();
	void showDetails();
	void refreshAliases();
	void refreshCards(); // badges and speed: server state, new measurements
	void setView(const QString& view);
	void select(const QString& id);
	[[nodiscard]] PdModelCard cardFor(const QString& id) const;
	[[nodiscard]] QString selectedId() const;

	PdAppContext* m_ctx;
	QStackedWidget* m_views = nullptr;
	QListWidget* m_cards = nullptr;
	QTreeWidget* m_tree = nullptr;
	QPushButton* m_cardsBtn = nullptr;
	QPushButton* m_listBtn = nullptr;
	QLabel* m_status = nullptr;
	QLabel* m_detailIcon = nullptr;
	QLabel* m_details = nullptr;
	PdMemoryBar* m_composition = nullptr;
	QPushButton* m_configure = nullptr;
	QPushButton* m_bench = nullptr;
	QPushButton* m_rescan = nullptr;
	QHash<QString, PdModelCard> m_cardData;
	QString m_lastSelected; // shown in Details; never left empty while there are models
	bool m_filling = false;
};
