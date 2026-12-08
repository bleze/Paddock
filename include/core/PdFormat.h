#pragma once

#include <QString>

namespace PdFormat {

constexpr qint64 KiB = 1024;
constexpr qint64 MiB = 1024 * KiB;
constexpr qint64 GiB = 1024 * MiB;

// "21.8 GB" style (binary units, labelled GB/MB like Windows does)
[[nodiscard]] QString bytes(double b, int decimals = 1);
[[nodiscard]] QString count(qint64 n);	   // 17,046,819 -> "17.0M"
[[nodiscard]] QString contextTokens(int n); // 32768 -> "32k"
[[nodiscard]] QString duration(qint64 secs);

} // namespace PdFormat
