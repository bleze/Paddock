#pragma once

#include "core/PdHardware.h"

#include <QStringList>

#include <memory>

// Graphics cards as Windows itself reports them, whoever made them: name, memory and load. Paddock uses this
// for AMD and Intel cards, and for NVIDIA ones without nvidia-smi. Windows doesn't say how warm a card is, how
// much power it draws or how fast its memory runs.
class PdWinGpu {
  public:
	PdWinGpu();
	~PdWinGpu();

	// Cards with memory of their own (2 GB or more). Graphics built into the processor use the PC's RAM, so a
	// model on them is planned as RAM.
	[[nodiscard]] static QList<PdGpuInfo> cards();
	// Fills in memory use and load. The first call can't tell the load yet: it needs two readings.
	void update(QList<PdGpuInfo>& gpus);

  private:
	struct Counters;
	std::unique_ptr<Counters> m_counters;
};
