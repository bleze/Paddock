#include "core/PdFormat.h"

#include <cmath>

namespace PdFormat {

QString bytes(double b, int decimals) {
	const char* units[] = {"B", "KB", "MB", "GB", "TB"};
	int u = 0;
	double v = b;
	while (std::abs(v) >= 1024.0 && u < 4) {
		v /= 1024.0;
		++u;
	}
	if (u == 0)
		return QStringLiteral("%1 B").arg(qint64(v));
	return QStringLiteral("%1 %2").arg(v, 0, 'f', decimals).arg(QLatin1String(units[u]));
}

QString count(qint64 n) {
	if (n >= 1000000000)
		return QStringLiteral("%1B").arg(n / 1e9, 0, 'f', 1);
	if (n >= 1000000)
		return QStringLiteral("%1M").arg(n / 1e6, 0, 'f', 1);
	if (n >= 1000)
		return QStringLiteral("%1k").arg(n / 1e3, 0, 'f', 1);
	return QString::number(n);
}

QString contextTokens(int n) {
	if (n >= 1048576 && n % 1048576 == 0)
		return QStringLiteral("%1M").arg(n / 1048576);
	if (n >= 1024 && n % 1024 == 0)
		return QStringLiteral("%1k").arg(n / 1024);
	return QString::number(n);
}

QString duration(qint64 secs) {
	if (secs < 60)
		return QStringLiteral("%1s").arg(secs);
	if (secs < 3600)
		return QStringLiteral("%1m %2s").arg(secs / 60).arg(secs % 60);
	return QStringLiteral("%1h %2m").arg(secs / 3600).arg((secs % 3600) / 60);
}

} // namespace PdFormat
