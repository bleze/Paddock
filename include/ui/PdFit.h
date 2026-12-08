#pragma once

#include "core/PdHardware.h"
#include "core/PdHfClient.h"

#include <QColor>
#include <QString>

// "Will this quant run well on this PC?" — shared by the Hugging Face page and the setup screen.
namespace PdFit {

enum class Verdict { Vram, MoeOffload, DenseOffload, Streams, TooBig, NotApplicable };

struct Fit {
	Verdict verdict = Verdict::NotApplicable;
	QString text;  // "GPU + RAM (MoE) · fast"
	QString brief; // "GPU + RAM"
	QColor color;
	int rank = 0; // higher = better; 90+ runs well
};

[[nodiscard]] Fit evaluate(const PdHardwareSnapshot& hw, qint64 bytes, bool moe);
// mixture-of-experts from the repository name ("-A3B") or its tags
[[nodiscard]] bool isMoe(const QString& repoId, const QStringList& tags);
// index of the quant group that suits this PC best (best verdict, then the largest), -1 if none
[[nodiscard]] int bestGroup(const PdHardwareSnapshot& hw, const QList<PdHfGroup>& groups, bool moe, Fit* fit);

} // namespace PdFit
