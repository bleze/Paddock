#include "ui/PdDonateDialog.h"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>

namespace {

QPushButton* iconButton(const QString& icon, const QString& tip) {
	auto* b = new QPushButton(QIcon(icon), QString());
	b->setFixedSize(32, 28);
	b->setStyleSheet(QStringLiteral("padding: 0;")); // the theme's padding leaves no room for the icon
	b->setToolTip(tip);
	b->setAccessibleName(tip);
	b->setAutoDefault(false);
	return b;
}

QLabel* title(const QString& text) {
	auto* l = new QLabel(text);
	l->setStyleSheet(QStringLiteral("font-weight: 600;"));
	l->setAlignment(Qt::AlignHCenter);
	return l;
}

QLabel* qrCode(const QString& file) {
	constexpr int kSize = 180;
	auto* l = new QLabel;
	const qreal dpr = qApp->devicePixelRatio();
	QPixmap qr = QPixmap(file).scaled(QSize(kSize, kSize) * dpr, Qt::KeepAspectRatio, Qt::SmoothTransformation);
	qr.setDevicePixelRatio(dpr);
	l->setPixmap(qr);
	l->setAlignment(Qt::AlignHCenter);
	return l;
}

// the address with a copy button, and one that opens `url` when there is a page to open
QHBoxLayout* addressRow(const QString& address, const QString& copy, const QUrl& url = {}) {
	auto* row = new QHBoxLayout;
	row->setSpacing(6);
	auto* edit = new QLineEdit(address);
	edit->setReadOnly(true);
	edit->setFrame(false);
	edit->setStyleSheet(QStringLiteral("background: transparent; border: none; padding: 0;"));
	row->addWidget(edit, 1);
	auto* copyBtn = iconButton(QStringLiteral(":/icons/copy.svg"), PdDonateDialog::tr("Copy to clipboard"));
	QObject::connect(copyBtn, &QPushButton::clicked, copyBtn, [copy] { QApplication::clipboard()->setText(copy); });
	row->addWidget(copyBtn);
	if (!url.isEmpty()) {
		auto* open = iconButton(QStringLiteral(":/icons/open.svg"), PdDonateDialog::tr("Open in browser"));
		QObject::connect(open, &QPushButton::clicked, open, [url] { QDesktopServices::openUrl(url); });
		row->addWidget(open);
	}
	return row;
}

} // namespace

PdDonateDialog::PdDonateDialog(QWidget* parent) : QDialog(parent) {
	setWindowTitle(tr("Support Paddock"));
	setFixedWidth(500);

	auto* v = new QVBoxLayout(this);
	v->setContentsMargins(20, 18, 20, 16);
	v->setSpacing(16);

	auto* intro = new QLabel(tr("If Paddock saves you time or just makes running models on your own PC less painful, "
								"consider saying thanks or supporting continued development."));
	intro->setWordWrap(true);
	v->addWidget(intro);

	auto* badge = new QLabel(tr("★  Preferred"));
	badge->setStyleSheet(QStringLiteral("color: white; background-color: #F7931A; border-radius: 4px; "
										"padding: 3px 12px; font-weight: bold;"));
	badge->ensurePolished();

	auto* columns = new QHBoxLayout;
	columns->setSpacing(16);

	auto* paypal = new QVBoxLayout;
	paypal->setSpacing(8);
	// level with the Lightning column: its badge, 1 px border and 10 px margin
	paypal->setContentsMargins(0, badge->sizeHint().height() + 11, 0, 11);
	paypal->addWidget(title(tr("PayPal")));
	paypal->addWidget(qrCode(QStringLiteral(":/donate/paypal_qr.png")));
	const QString paypalUrl = QStringLiteral("https://paypal.me/blezedk");
	paypal->addLayout(addressRow(QStringLiteral("paypal.me/blezedk"), paypalUrl, QUrl(paypalUrl)));
	paypal->addStretch();
	columns->addLayout(paypal, 1);

	// the badge rests on the panel's border
	auto* lightningOuter = new QVBoxLayout;
	lightningOuter->setSpacing(0);
	lightningOuter->addWidget(badge, 0, Qt::AlignHCenter);
	auto* panel = new QFrame;
	panel->setObjectName("lightningPanel");
	panel->setStyleSheet(QStringLiteral("#lightningPanel { border: 1px solid #F7931A; border-radius: 8px; }"));
	auto* lightning = new QVBoxLayout(panel);
	lightning->setSpacing(8);
	lightning->setContentsMargins(10, 10, 10, 10);
	lightning->addWidget(title(tr("⚡ Lightning")));
	lightning->addWidget(qrCode(QStringLiteral(":/donate/lightning_qr.png")));
	const QString address = QStringLiteral("bleze@cake.cash");
	lightning->addLayout(addressRow(address, address));
	lightning->addStretch();
	lightningOuter->addWidget(panel, 1);
	columns->addLayout(lightningOuter, 1);
	v->addLayout(columns);

	auto* box = new QDialogButtonBox(QDialogButtonBox::Close);
	connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
	v->addWidget(box);
	box->button(QDialogButtonBox::Close)->setFocus();
}
