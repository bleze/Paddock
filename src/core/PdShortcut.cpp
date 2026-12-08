#include "core/PdShortcut.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <objbase.h>
#include <shlobj.h>
#include <windows.h>
#endif

namespace PdShortcut {

QString desktopDir() {
	return QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
}

bool createDesktopShortcut(const QString& target, const QString& name, const QString& description,
						   const QString& iconPath, QString* error) {
#ifdef Q_OS_WIN
	QString safe = name;
	safe.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
	const QString lnk = QDir(desktopDir()).filePath(safe + ".lnk");
	const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	IShellLinkW* link = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
								  reinterpret_cast<void**>(&link));
	if (SUCCEEDED(hr)) {
		const std::wstring t = QDir::toNativeSeparators(target).toStdWString();
		const std::wstring wd = QDir::toNativeSeparators(QFileInfo(target).absolutePath()).toStdWString();
		const std::wstring desc = description.left(250).toStdWString();
		link->SetPath(t.c_str());
		link->SetWorkingDirectory(wd.c_str());
		link->SetDescription(desc.c_str());
		if (!iconPath.isEmpty()) {
			const std::wstring ic = QDir::toNativeSeparators(iconPath).toStdWString();
			link->SetIconLocation(ic.c_str(), 0);
		}
		IPersistFile* file = nullptr;
		hr = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file));
		if (SUCCEEDED(hr)) {
			const std::wstring l = QDir::toNativeSeparators(lnk).toStdWString();
			hr = file->Save(l.c_str(), TRUE);
			file->Release();
		}
		link->Release();
	}
	if (SUCCEEDED(init))
		CoUninitialize();
	if (FAILED(hr)) {
		*error = QStringLiteral("Could not create shortcut (HRESULT 0x%1)").arg(quint32(hr), 8, 16, QChar('0'));
		return false;
	}
	return true;
#else
	Q_UNUSED(target) Q_UNUSED(name) Q_UNUSED(description) Q_UNUSED(iconPath)
	*error = QStringLiteral("Only supported on Windows");
	return false;
#endif
}

} // namespace PdShortcut
