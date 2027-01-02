#include "core/PdNetwork.h"

#include "core/PdSettings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QProcess>
#include <QRandomGenerator>

#include <windows.h>
#include <shellapi.h>

namespace {

QString netsh() {
	wchar_t dir[MAX_PATH] = {};
	GetSystemDirectoryW(dir, MAX_PATH);
	return QString::fromWCharArray(dir) + QStringLiteral("\\netsh.exe");
}

int run(const QStringList& args) {
	QProcess p;
	p.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags |= CREATE_NO_WINDOW; });
	p.start(netsh(), args);
	if (!p.waitForFinished(15000)) {
		p.kill();
		return -1;
	}
	return p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
}

// the port is in the name, as what netsh prints about a rule is in the language of Windows
QString ruleName(int port) {
	return QStringLiteral("Paddock (port %1)").arg(port);
}

} // namespace

namespace PdNetwork {

QString homeAddress() {
	QString best;
	for (const auto& nic : QNetworkInterface::allInterfaces()) {
		const auto f = nic.flags();
		if (!f.testFlag(QNetworkInterface::IsUp) || !f.testFlag(QNetworkInterface::IsRunning) ||
			f.testFlag(QNetworkInterface::IsLoopBack))
			continue;
		const bool wired = nic.type() == QNetworkInterface::Ethernet;
		if (!wired && nic.type() != QNetworkInterface::Wifi)
			continue;
		// virtual machines and containers have networks of their own, which nobody at home is on
		const QString name = nic.humanReadableName();
		if (name.contains(QLatin1String("vEthernet")) || name.contains(QLatin1String("VirtualBox")) ||
			name.contains(QLatin1String("VMware")))
			continue;
		for (const auto& e : nic.addressEntries()) {
			const QHostAddress a = e.ip();
			if (a.protocol() != QAbstractSocket::IPv4Protocol || !a.isPrivateUse())
				continue;
			if (best.isEmpty() || wired)
				best = a.toString();
		}
	}
	return best;
}

QString everywhere() {
	return PdSettings::testFolder().isEmpty() ? QStringLiteral("0.0.0.0") : QStringLiteral("127.0.0.1");
}

QString newKey() {
	static constexpr char kLetters[] = "abcdefghijkmnpqrstuvwxyz23456789"; // without those that look alike
	QString key = QStringLiteral("pk-");
	for (int i = 0; i < 32; ++i)
		key += QLatin1Char(kLetters[QRandomGenerator::system()->bounded(32)]);
	return key;
}

bool firewallIsOpen(int port) {
	if (!PdSettings::testFolder().isEmpty())
		return QFileInfo::exists(PdSettings::testFolder() + QStringLiteral("/firewall-open"));
	return run({"advfirewall", "firewall", "show", "rule", "name=" + ruleName(port)}) == 0;
}

int runFirewallHelper(int port) {
	if (port < 1 || port > 65535)
		return 2;
	const QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
	// Cancel in Windows' own question leaves rules that block Paddock, and those win over one that allows it
	run({"advfirewall", "firewall", "delete", "rule", "name=all", "dir=in", "program=" + exe});
	// Only from home: not on networks Windows calls public, like a hotel's, and not from outside the local network
	return run({"advfirewall", "firewall", "add", "rule", "name=" + ruleName(port), "dir=in", "action=allow",
				"protocol=TCP", "localport=" + QString::number(port), "profile=private,domain", "remoteip=localsubnet",
				"program=" + exe});
}

bool openFirewall(int port, QString* error) {
	if (!PdSettings::testFolder().isEmpty()) // a test changes nothing in Windows
		return QFile(PdSettings::testFolder() + QStringLiteral("/firewall-open")).open(QIODevice::WriteOnly);
	const std::wstring exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
	const std::wstring args = QStringLiteral("%1 %2").arg(QLatin1String(kFirewallFlag)).arg(port).toStdWString();
	SHELLEXECUTEINFOW info{};
	info.cbSize = sizeof(info);
	info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
	info.lpVerb = L"runas";
	info.lpFile = exe.c_str();
	info.lpParameters = args.c_str();
	info.nShow = SW_HIDE;
	if (!ShellExecuteExW(&info) || !info.hProcess) {
		if (error)
			*error = GetLastError() == ERROR_CANCELLED
						 ? QCoreApplication::translate("PdNetwork", "Windows was not allowed to open the firewall.")
						 : QCoreApplication::translate("PdNetwork", "Windows could not open the firewall.");
		return false;
	}
	WaitForSingleObject(info.hProcess, 40000);
	DWORD code = 1;
	GetExitCodeProcess(info.hProcess, &code);
	CloseHandle(info.hProcess);
	if (code != 0 && error)
		*error = QCoreApplication::translate("PdNetwork", "Windows could not open the firewall.");
	return code == 0;
}

} // namespace PdNetwork
