#include "ui/PdAboutDialog.h"

#include "core/PdLlamaUpdater.h"
#include "core/PdVersion.h"
#include "ui/PdTheme.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

PdAboutDialog::PdAboutDialog(const PdLlamaInstall& llama, QWidget* parent) : QDialog(parent) {
	setWindowTitle(tr("About Paddock"));
	setFixedWidth(500);

	auto* v = new QVBoxLayout(this);
	v->setContentsMargins(0, 0, 0, 16);
	v->setSpacing(16);

	auto* banner = new QFrame;
	banner->setObjectName("aboutBanner");
	banner->setStyleSheet(QStringLiteral("#aboutBanner { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, "
										 "stop:0 #1d2540, stop:1 #2b2145); border-bottom: 1px solid %1; }")
							  .arg(PdTheme::colorHex(PdTheme::kBorder)));
	auto* bv = new QVBoxLayout(banner);
	bv->setContentsMargins(20, 22, 20, 18);
	bv->setSpacing(4);
	auto* logo = new QLabel;
	logo->setPixmap(QApplication::windowIcon().pixmap(72, 72));
	bv->addWidget(logo, 0, Qt::AlignHCenter);
	bv->addSpacing(6);
	auto* name = new QLabel(QStringLiteral(PD_APP_NAME));
	name->setStyleSheet(QStringLiteral("font-size: 20pt; font-weight: 600;"));
	bv->addWidget(name, 0, Qt::AlignHCenter);
	auto* version = PdTheme::dim(tr("Version %1  ·  Bleze Software").arg(QStringLiteral(PD_VERSION_STRING)));
	version->setWordWrap(false);
	bv->addWidget(version, 0, Qt::AlignHCenter);
	v->addWidget(banner);

	auto* body = new QVBoxLayout;
	body->setContentsMargins(20, 0, 20, 0);
	body->setSpacing(16);
	auto* what = new QLabel(tr("Runs large language models on your own PC with llama.cpp: works out settings that fit "
							   "your hardware, starts and watches the server, and connects your coding tools to it."));
	what->setWordWrap(true);
	body->addWidget(what);

	auto* form = new QFormLayout;
	form->setHorizontalSpacing(16);
	form->setVerticalSpacing(8);
	form->setLabelAlignment(Qt::AlignLeft | Qt::AlignTop);
	const auto row = [form](const QString& key, const QString& html) {
		auto* l = new QLabel(html);
		l->setTextFormat(Qt::RichText);
		l->setWordWrap(true);
		l->setOpenExternalLinks(true);
		form->addRow(PdTheme::dim(key), l);
	};
	const auto link = [](const QString& url, const QString& text) {
		return QStringLiteral("<a href='%1' style='color:%2'>%3</a>")
			.arg(url, PdTheme::colorHex(PdTheme::kAccent), text);
	};
	const QString repo = QStringLiteral("https://github.com/bleze/Paddock");
	row(tr("Author"), QStringLiteral("Jacob Pedersen"));
	row(tr("License"), tr("%1, open source").arg(link(repo + "/blob/main/LICENSE", tr("MIT License"))));
	row(tr("Built with"), tr("Qt %1 (LGPL v3), see the %2")
							  .arg(QString::fromLatin1(qVersion()),
								   link(repo + "/blob/main/THIRD-PARTY-NOTICES.md", tr("third-party notices"))));
	QString build = tr("not installed");
	if (llama.exists) {
		build = llama.build > 0 ? tr("build %1").arg(llama.build) : tr("unknown build");
		if (!llama.variant.isEmpty())
			build += QStringLiteral(" (%1)").arg(llama.variant.toHtmlEscaped());
	}
	row(tr("llama.cpp"),
		QStringLiteral("%1, %2").arg(build, link(QStringLiteral("https://github.com/ggml-org/llama.cpp"),
												 QStringLiteral("github.com/ggml-org/llama.cpp"))));
	row(tr("Website"), link(repo, QStringLiteral("github.com/bleze/Paddock")));
	body->addLayout(form);

	auto* box = new QDialogButtonBox(QDialogButtonBox::Close);
	connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
	body->addWidget(box);
	v->addLayout(body);
	box->button(QDialogButtonBox::Close)->setFocus();
}
