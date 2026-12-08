#include "ui/PdFit.h"

#include "core/PdFormat.h"
#include "ui/PdTheme.h"

#include <QCoreApplication>
#include <QRegularExpression>

using PdFormat::GiB;

namespace PdFit {

namespace {
QString tr(const char* s) {
	return QCoreApplication::translate("PdFit", s);
}
} // namespace

Fit evaluate(const PdHardwareSnapshot& s, qint64 size, bool moe) {
	const qint64 vram = s.vramTotal();
	const qint64 vramUsable = std::max<qint64>(0, vram - qint64(3.5 * GiB)); // desktop + KV + compute
	qint64 ramUsable = std::max<qint64>(0, s.mem.totalPhys - 8 * GiB);	   // Windows + apps
	if (s.pageFile.missing())
		ramUsable = std::max<qint64>(0, ramUsable - 2 * GiB);
	if (size <= vramUsable)
		return {Verdict::Vram, tr("Fits in VRAM · fastest"), tr("VRAM"), PdTheme::kOk, 100};
	if (size <= vramUsable + ramUsable)
		return moe ? Fit{Verdict::MoeOffload, tr("GPU + RAM (MoE) · fast"), tr("GPU + RAM"), PdTheme::kOk, 90}
				   : Fit{Verdict::DenseOffload, tr("GPU + RAM · slow (dense)"), tr("GPU + RAM, slow"), PdTheme::kWarn,
						 40};
	if (moe && size <= vramUsable + s.mem.totalPhys + 8 * GiB)
		return {Verdict::Streams, tr("Streams from SSD · very slow"), tr("SSD, very slow"), PdTheme::kWarn, 10};
	return {Verdict::TooBig, tr("Too big for this PC"), tr("too big"), PdTheme::kError, 0};
}

bool isMoe(const QString& repoId, const QStringList& tags) {
	static const QRegularExpression active(QStringLiteral(R"(-A\d+(\.\d+)?B)"), QRegularExpression::CaseInsensitiveOption);
	if (active.match(repoId).hasMatch())
		return true;
	for (const auto& t : tags)
		if (t.contains(QLatin1String("moe"), Qt::CaseInsensitive))
			return true;
	return false;
}

int bestGroup(const PdHardwareSnapshot& hw, const QList<PdHfGroup>& groups, bool moe, Fit* fit) {
	static const QRegularExpression full(QStringLiteral("^(BF16|F16|F32)$"), QRegularExpression::CaseInsensitiveOption);
	int best = -1;
	Fit bestFit;
	for (int i = 0; i < groups.size(); ++i) {
		const auto& g = groups[i];
		if (g.kind != PdHfGroup::Kind::Quant || full.match(g.name).hasMatch())
			continue;
		const Fit f = evaluate(hw, g.totalBytes, moe);
		if (best < 0 || f.rank > bestFit.rank || (f.rank == bestFit.rank && g.totalBytes > groups[best].totalBytes)) {
			best = i;
			bestFit = f;
		}
	}
	if (fit)
		*fit = bestFit;
	return best;
}

} // namespace PdFit
