#include "ui/PdModelsPage.h"

#include <QApplication>

#include "core/PdFormat.h"
#include "core/PdPlanner.h"
#include "core/PdSettings.h"
#include "ui/PdAppContext.h"
#include "ui/PdMemoryBar.h"
#include "ui/PdTheme.h"

#include <QIcon>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

using PdFormat::bytes;

PdModelsPage::PdModelsPage(PdAppContext* ctx, QWidget* parent) : QWidget(parent), m_ctx(ctx) {
	auto* page = new QVBoxLayout(this);
	page->setContentsMargins(24, 20, 24, 24);
	page->setSpacing(12);
	auto* head = new QHBoxLayout;
	head->addWidget(PdTheme::heading(tr("Local models")));
	head->addStretch();
	m_rescan = new QPushButton(tr("Rescan"));
	auto* addDir = new QPushButton(tr("Add folder…"));
	auto* openDir = new QPushButton(tr("Open folder"));
	head->addWidget(addDir);
	head->addWidget(openDir);
	head->addWidget(m_rescan);
	page->addLayout(head);
	m_status = PdTheme::dim({});
	page->addWidget(m_status);

	auto* split = new QSplitter(Qt::Vertical);
	page->addWidget(split, 1);

	m_tree = new QTreeWidget;
	m_tree->setHeaderLabels({tr("Model"), tr("Alias"), tr("Quant"), tr("Size"), tr("Architecture"), tr("Layers"),
							 tr("Experts"), tr("Max context"), tr("Status")});
	m_tree->setRootIsDecorated(false);
	m_tree->setAlternatingRowColors(true);
	m_tree->setUniformRowHeights(true);
	PdTheme::resizableColumns(m_tree);
	split->addWidget(m_tree);

	QVBoxLayout* b = nullptr;
	auto* detailsCard = PdTheme::card(tr("Details"), nullptr, &b);
	m_details = new QLabel;
	m_details->setTextFormat(Qt::RichText);
	m_details->setWordWrap(true);
	m_details->setTextInteractionFlags(Qt::TextSelectableByMouse);
	b->addWidget(m_details);
	m_composition = new PdMemoryBar;
	m_composition->setTitle(tr("What the file is made of"));
	b->addWidget(m_composition);
	auto* row = new QHBoxLayout;
	m_configure = new QPushButton(tr("Configure launch"));
	m_configure->setIcon(QIcon(QStringLiteral(":/icons/next.svg")));
	m_configure->setIconSize(QSize(16, 16));
	m_configure->setLayoutDirection(Qt::RightToLeft); // chevron on the right
	m_configure->setObjectName("primary");
	row->addStretch();
	row->addWidget(m_configure);
	b->addLayout(row);
	b->addStretch();
	split->addWidget(detailsCard);
	split->setSizes({320, 260});

	connect(m_rescan, &QPushButton::clicked, ctx, &PdAppContext::rescanModels);
	connect(addDir, &QPushButton::clicked, this, [this] {
		const QString d = QFileDialog::getExistingDirectory(this, tr("Folder with GGUF models"));
		if (d.isEmpty())
			return;
		QStringList dirs = m_ctx->effectiveModelDirs();
		if (!dirs.contains(d, Qt::CaseInsensitive))
			dirs << QDir::fromNativeSeparators(d);
		PdSettings::setModelDirs(dirs);
		m_ctx->rescanModels();
	});
	connect(openDir, &QPushButton::clicked, this, [this] {
		const QString id = selectedId();
		const QString dir = id.isEmpty() ? m_ctx->effectiveModelDirs().value(0) : QFileInfo(id).absolutePath();
		if (!dir.isEmpty())
			QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
	});
	connect(m_tree, &QTreeWidget::itemSelectionChanged, this, &PdModelsPage::showDetails);
	// only the alias can be edited: double-click on it, or F2 anywhere on the row
	m_tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
	auto* f2 = new QShortcut(QKeySequence(Qt::Key_F2), m_tree, nullptr, nullptr, Qt::WidgetShortcut);
	connect(f2, &QShortcut::activated, this, [this] {
		if (QTreeWidgetItem* it = m_tree->currentItem())
			m_tree->editItem(it, 1);
	});
	connect(m_tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* it, int col) {
		if (col == 1) {
			m_tree->editItem(it, 1);
			return;
		}
		if (!selectedId().isEmpty())
			emit m_ctx->configureModel(selectedId());
	});
	connect(m_tree, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* it, int col) {
		if (m_filling || col != 1)
			return;
		const QString id = it->data(0, Qt::UserRole).toString();
		QString err;
		if (!m_ctx->setAlias(id, it->text(1), &err) && !err.isEmpty())
			QMessageBox::warning(this, tr("Alias"), err);
		refreshAliases();
		showDetails();
	});
	connect(ctx, &PdAppContext::modelSettingsChanged, this, &PdModelsPage::refreshAliases);
	connect(ctx, &PdAppContext::activeConfigChanged, this, &PdModelsPage::refreshAliases);
	connect(m_configure, &QPushButton::clicked, this, [this] {
		if (!selectedId().isEmpty())
			emit m_ctx->configureModel(selectedId());
	});
	connect(ctx, &PdAppContext::modelsChanged, this, &PdModelsPage::rebuild);
	rebuild();
}

QString PdModelsPage::selectedId() const {
	const auto items = m_tree->selectedItems();
	return items.isEmpty() ? QString() : items.first()->data(0, Qt::UserRole).toString();
}

void PdModelsPage::rebuild() {
	const QString keep = selectedId();
	m_rescan->setEnabled(!m_ctx->scanning);
	if (m_ctx->scanning) {
		m_status->setText(tr("Scanning %1…").arg(m_ctx->effectiveModelDirs().join(", ")));
		return;
	}
	m_filling = true;
	m_tree->clear();
	int models = 0;
	for (const auto& m : m_ctx->scan.models) {
		if (m.kind != PdModelKind::Model)
			continue;
		++models;
		const auto& s = m.summary;
		auto* it = new QTreeWidgetItem(m_tree);
		it->setData(0, Qt::UserRole, m.id);
		it->setText(0, m.displayName);
		it->setToolTip(0, QDir::toNativeSeparators(m.id));
		it->setText(1, m_ctx->aliasOf(m));
		it->setFlags(it->flags() | Qt::ItemIsEditable);
		it->setToolTip(1, tr("The name programs ask for this model by. Double-click or press F2 to change it.\n"
							 "In Claude Code: /model %1").arg(m_ctx->aliasOf(m)));
		it->setText(2, s.quantLabel);
		it->setText(3, bytes(double(m.sizeBytes)));
		it->setText(4, s.arch);
		it->setText(5, s.nKvLayers != s.nLayer ? tr("%1 (%2 attention)").arg(s.nLayer).arg(s.nKvLayers)
											   : QString::number(s.nLayer));
		it->setText(6, s.nExpert > 0 ? tr("%1 of %2").arg(s.nExpertUsed).arg(s.nExpert) : tr("dense"));
		it->setText(7, s.ctxTrain > 0 ? PdFormat::contextTokens(int(s.ctxTrain)) : QString());
		if (m.missingParts > 0) {
			it->setText(8, tr("✖ %1 shard(s) missing").arg(m.missingParts));
			it->setForeground(8, PdTheme::kError);
		} else if (!m.sidecarFiles.isEmpty()) {
			it->setText(8, tr("✔ with table %1").arg(QFileInfo(m.sidecarFiles.first()).fileName()));
			it->setForeground(8, PdTheme::kOk);
		} else {
			it->setText(8, m.files.size() > 1 ? tr("✔ %1 shards").arg(m.files.size()) : tr("✔ ready"));
			it->setForeground(8, PdTheme::kOk);
		}
		if (m.id == keep)
			it->setSelected(true);
	}
	m_filling = false;
	PdTheme::fitColumns(m_tree);
	QString status = tr("%1 model(s) in %2").arg(models).arg(m_ctx->effectiveModelDirs().join(", "));
	if (!m_ctx->scan.sidecars.isEmpty())
		status += tr(" · %1 lookup table file(s)").arg(m_ctx->scan.sidecars.size());
	if (!m_ctx->scan.errors.isEmpty())
		status += tr(" · %1 unreadable: %2").arg(m_ctx->scan.errors.size()).arg(m_ctx->scan.errors.join("; "));
	m_status->setText(status);
	if (m_tree->selectedItems().isEmpty() && m_tree->topLevelItemCount() > 0)
		m_tree->topLevelItem(0)->setSelected(true);
	showDetails();
}

void PdModelsPage::refreshAliases() {
	m_filling = true;
	for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
		QTreeWidgetItem* it = m_tree->topLevelItem(i);
		if (const PdLocalModel* m = m_ctx->model(it->data(0, Qt::UserRole).toString())) {
			const QString a = m_ctx->aliasOf(*m);
			if (it->text(1) != a)
				it->setText(1, a);
		}
	}
	m_filling = false;
}

void PdModelsPage::showDetails() {
	const PdLocalModel* m = m_ctx->model(selectedId());
	m_configure->setEnabled(m != nullptr);
	if (!m) {
		m_details->setText(m_ctx->scan.models.isEmpty()
							   ? tr("No models found yet. Add a folder, or download one from the Hugging Face page.")
							   : QString());
		m_composition->setSegments({});
		return;
	}
	const auto& s = m->summary;
	const double kv = PdPlanner::kvBytesPerToken(s, "q8_0", "q8_0");
	QStringList files;
	for (const auto& f : m->files)
		files << QFileInfo(f).fileName().toHtmlEscaped();
	for (const auto& f : m->sidecarFiles)
		files << QFileInfo(f).fileName().toHtmlEscaped() + tr(" <i>(via --ple)</i>");
	const auto titleFont = [] { // the 12pt bold name the pill sits next to
		QFont f = QApplication::font();
		f.setPointSizeF(12);
		f.setBold(true);
		return f;
	};
	QString html = QStringLiteral("<b style='font-size:12pt'>%1</b>&nbsp;&nbsp;%2<br>")
					   .arg(s.name.toHtmlEscaped(), s.quantizedBy.isEmpty()
														? QString()
														: PdTheme::badge(tr("by %1").arg(s.quantizedBy),
																		 PdTheme::kAccent, titleFont()));
	html += tr("<table cellspacing=4>"
			   "<tr><td style='color:#8b93a7'>Files</td><td>%1</td></tr>"
			   "<tr><td style='color:#8b93a7'>Architecture</td><td>%2 · %3 layers%4%5</td></tr>"
			   "<tr><td style='color:#8b93a7'>Experts</td><td>%6</td></tr>"
			   "<tr><td style='color:#8b93a7'>KV cache</td><td>%7 per 1k tokens (q8_0) · trained for %8</td></tr>"
			   "<tr><td style='color:#8b93a7'>Extras</td><td>%9</td></tr>"
			   "</table>")
				.arg(files.join("<br>"))
				.arg(s.arch.toHtmlEscaped())
				.arg(s.nLayer)
				.arg(s.nKvLayers != s.nLayer ? tr(" (%1 with attention, %2 recurrent)")
												   .arg(s.nKvLayers)
												   .arg(s.nRecurrentLayers)
											 : QString())
				.arg(s.sizeLabel.isEmpty() ? QString() : " · " + s.sizeLabel.toHtmlEscaped())
				.arg(s.nExpert > 0 ? tr("%1 routed experts, %2 active per token → only ~%3 of expert weights are "
										"read per token")
										 .arg(s.nExpert)
										 .arg(s.nExpertUsed)
										 .arg(bytes(double(s.expertBytes) * s.nExpertUsed / std::max(1, s.nExpert)))
								   : tr("dense model (every weight is read for every token)"))
				.arg(bytes(kv * 1024))
				.arg(s.ctxTrain > 0 ? PdFormat::contextTokens(int(s.ctxTrain)) + tr(" tokens") : tr("?"))
				.arg(QStringList{s.nextnLayers > 0 ? tr("built-in MTP head (speculative decoding)") : QString(),
								 s.hasChatTemplate ? tr("chat template") : QString(),
								 s.hasSampling ? tr("sampling defaults") : QString()}
						 .filter(QRegularExpression(".+"))
						 .join(" · "));
	html += tr("<p>Alias <b>%1</b> · switch to it from Claude Code with <code>/model %1</code>, or with any part of "
			   "its name only this model has. Double-click the alias above or press F2 to change it.</p>")
				.arg(m_ctx->aliasOf(*m).toHtmlEscaped());
	if (!m->note.isEmpty())
		html += QStringLiteral("<p style='color:%1'>%2</p>")
					.arg(PdTheme::colorHex(m->missingParts > 0 ? PdTheme::kError : PdTheme::kDim),
						 m->note.toHtmlEscaped());
	m_details->setText(html);

	m_composition->setCapacity(double(s.totalBytes));
	m_composition->setSegments({{tr("attention & shared"), double(s.layerDenseBytes), PdTheme::kGpu},
								{tr("routed experts"), double(s.expertBytes), PdTheme::kRam},
								{tr("lookup tables"), double(s.lookupBytes), PdTheme::kDisk},
								{tr("output head"), double(s.outputBytes), PdTheme::kKv}});
}
