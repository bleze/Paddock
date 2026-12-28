#pragma once

#include <QDialog>

struct PdLlamaInstall;

// "About Paddock": version, author, licenses, and the llama.cpp build in use.
class PdAboutDialog : public QDialog {
	Q_OBJECT
  public:
	explicit PdAboutDialog(const PdLlamaInstall& llama, QWidget* parent = nullptr);
};
