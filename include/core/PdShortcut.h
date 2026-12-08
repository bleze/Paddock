#pragma once

#include <QString>

namespace PdShortcut {

// Creates a .lnk on the user's desktop that runs `target`.
[[nodiscard]] bool createDesktopShortcut(const QString& target, const QString& name, const QString& description,
										 const QString& iconPath, QString* error);
[[nodiscard]] QString desktopDir();

} // namespace PdShortcut
