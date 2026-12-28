#pragma once

#include <QDialog>

// "Support Paddock": PayPal and (preferred) Lightning side by side, each with a QR code and an address
// to copy. The same dialog as in MediaCurator (libs/donate there).
class PdDonateDialog : public QDialog {
	Q_OBJECT
  public:
	explicit PdDonateDialog(QWidget* parent = nullptr);
};
