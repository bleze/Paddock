#include "core/PdSettings.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>

namespace {
QSettings& s() {
	static QSettings settings;
	return settings;
}
QString modelKey(const QString& id) {
	// file paths make poor INI keys; hash them
	return "models/" + QString::fromLatin1(QCryptographicHash::hash(id.toLower().toUtf8(), QCryptographicHash::Sha1)
											   .toHex()
											   .left(16));
}
} // namespace

namespace PdSettings {

namespace {
QString g_test;
}
void useTestFolder(const QString& dir) {
	g_test = QDir(dir).absolutePath();
	QDir().mkpath(g_test);
	QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, g_test);
}
QString testFolder() {
	return g_test;
}

QString llamaDir() {
	return s().value("llama/dir").toString();
}
void setLlamaDir(const QString& dir) {
	// cleanPath drops a trailing slash, which would make "the folder next to it" the folder itself
	s().setValue("llama/dir", dir.isEmpty() ? QString() : QDir::cleanPath(QDir::fromNativeSeparators(dir)));
}
QString llamaServerExe() {
	const QString d = llamaDir();
	return d.isEmpty() ? QString() : QDir(d).filePath("llama-server.exe");
}

QStringList modelDirs() {
	return s().value("models/dirs").toStringList();
}
void setModelDirs(const QStringList& dirs) {
	s().setValue("models/dirs", dirs);
}

QString downloadDir() {
	return s().value("downloads/dir").toString();
}
void setDownloadDir(const QString& dir) {
	s().setValue("downloads/dir", QDir::fromNativeSeparators(dir));
}

QString hfToken() {
	return s().value("hf/token").toString();
}
void setHfToken(const QString& token) {
	s().setValue("hf/token", token);
}

bool watchdogEnabled() {
	return s().value("watchdog/enabled", true).toBool();
}
void setWatchdogEnabled(bool on) {
	s().setValue("watchdog/enabled", on);
}
int watchdogMinCommitMiB() {
	return s().value("watchdog/minCommitMiB", 1024).toInt();
}
void setWatchdogMinCommitMiB(int mib) {
	s().setValue("watchdog/minCommitMiB", mib);
}

QString lastModel() {
	return s().value("launch/lastModel").toString();
}
void setLastModel(const QString& id) {
	s().setValue("launch/lastModel", id);
}

bool hasLaunchConfig(const QString& modelId) {
	return s().contains(modelKey(modelId));
}

PdLaunchConfig launchConfig(const QString& modelId) {
	const auto doc = QJsonDocument::fromJson(s().value(modelKey(modelId)).toByteArray());
	PdLaunchConfig c = doc.isObject() ? PdLaunchConfig::fromJson(doc.object()) : serverDefaults();
	const PdLaunchConfig d = serverDefaults();
	c.host = d.host;
	c.port = d.port;
	c.apiKey = d.apiKey;
	return c;
}

void setLaunchConfig(const QString& modelId, const PdLaunchConfig& cfg) {
	s().setValue(modelKey(modelId), QJsonDocument(cfg.toJson()).toJson(QJsonDocument::Compact));
	setServerDefaults(cfg);
}

PdLaunchConfig serverDefaults() {
	PdLaunchConfig c;
	c.host = s().value("server/host", c.host).toString();
	c.port = s().value("server/port", c.port).toInt();
	c.apiKey = s().value("server/apiKey").toString();
	return c;
}

void setServerDefaults(const PdLaunchConfig& cfg) {
	s().setValue("server/host", cfg.host);
	s().setValue("server/port", cfg.port);
	s().setValue("server/apiKey", cfg.apiKey);
}

double measuredTps(const QString& modelId, QDateTime* when) {
	const QString key = QString(modelKey(modelId)).replace("models/", "measured/");
	if (when)
		*when = s().value(key + "_at").toDateTime();
	return s().value(key).toDouble();
}

void setMeasuredTps(const QString& modelId, double tps) {
	const QString key = QString(modelKey(modelId)).replace("models/", "measured/");
	s().setValue(key, tps);
	s().setValue(key + "_at", QDateTime::currentDateTime());
}

QString lastServerUrl() {
	return serverDefaults().baseUrl();
}

QString selectedTool() {
	return s().value("tools/selected").toString();
}
void setSelectedTool(const QString& id) {
	s().setValue("tools/selected", id);
}
bool toolsWebSearch() {
	return s().value("tools/webSearch", false).toBool();
}
void setToolsWebSearch(bool on) {
	s().setValue("tools/webSearch", on);
}
QJsonObject toolCheck(const QString& modelId) {
	return QJsonDocument::fromJson(s().value(QString(modelKey(modelId)).replace("models/", "toolCheck/")).toByteArray()).object();
}
void setToolCheck(const QString& modelId, const QJsonObject& result) {
	s().setValue(QString(modelKey(modelId)).replace("models/", "toolCheck/"), QJsonDocument(result).toJson(QJsonDocument::Compact));
}
QString skippedToolUpdate(const QString& id) {
	return s().value("tools/skipUpdate/" + id).toString();
}
void setSkippedToolUpdate(const QString& id, const QString& version) {
	s().setValue("tools/skipUpdate/" + id, version);
}
QStringList recentProjects() {
	QStringList out = s().value("tools/recentProjects").toStringList();
	const QString last = s().value("tools/projectDir").toString();
	if (!last.isEmpty() && !out.contains(last, Qt::CaseInsensitive))
		out.prepend(last);
	// deleted folders drop out of the list for good; a folder whose drive is missing (USB stick, network
	// share) stays, so it is back when the drive is
	const qsizetype before = out.size();
	out.removeIf([](const QString& d) {
		if (QFileInfo(d).isDir())
			return false;
		// the drive ("D:/") or share ("//server/share") the folder was on
		const QString p = QDir::fromNativeSeparators(QFileInfo(d).absoluteFilePath());
		const QString volume = p.startsWith(QLatin1String("//")) ? p.section(QLatin1Char('/'), 0, 3)
																 : p.section(QLatin1Char('/'), 0, 0) + QLatin1Char('/');
		return QFileInfo(volume).isDir();
	});
	if (out.size() != before) {
		s().setValue("tools/recentProjects", out);
		if (!last.isEmpty() && !out.contains(last, Qt::CaseInsensitive))
			s().setValue("tools/projectDir", out.value(0));
	}
	return out;
}
void addRecentProject(const QString& dir) {
	QStringList l = recentProjects();
	l.removeIf([&](const QString& x) { return x.compare(dir, Qt::CaseInsensitive) == 0; });
	l.prepend(dir);
	while (l.size() > 12)
		l.removeLast();
	s().setValue("tools/recentProjects", l);
	s().setValue("tools/projectDir", dir);
}
QString toolProjectDir() {
	return s().value("tools/projectDir").toString();
}
void setToolProjectDir(const QString& dir) {
	s().setValue("tools/projectDir", dir);
}
bool useVision() {
	return s().value("models/useVision", false).toBool();
}
void setUseVision(bool on) {
	s().setValue("models/useVision", on);
}
bool useMtpFile() {
	return s().value("models/useMtpFile", true).toBool();
}
void setUseMtpFile(bool on) {
	s().setValue("models/useMtpFile", on);
}
QString claudePermissionMode() {
	const QString m = s().value("tools/claudePermissionMode", "default").toString();
	return m == "acceptEdits" || m == "plan" ? m : QStringLiteral("default");
}
void setClaudePermissionMode(const QString& mode) {
	s().setValue("tools/claudePermissionMode", mode);
}
bool setupDone() {
	return s().value("setup/done", false).toBool();
}
void setSetupDone(bool done) {
	s().setValue("setup/done", done);
}
QString defaultLlamaRoot() {
	return (g_test.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Paddock") : g_test) + QStringLiteral("/llama.cpp");
}

QString modelsView() {
	return s().value("ui/modelsView", QStringLiteral("cards")).toString();
}
void setModelsView(const QString& view) {
	s().setValue("ui/modelsView", view);
}

bool keepInTray() {
	return s().value("background/keepInTray", true).toBool();
}
void setKeepInTray(bool on) {
	s().setValue("background/keepInTray", on);
}

namespace {
QSettings& runKey() {
	static QSettings run(QStringLiteral(R"(HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run)"),
						 QSettings::NativeFormat);
	return run;
}
} // namespace

bool startWithWindows() {
	return g_test.isEmpty() ? runKey().contains(QStringLiteral("Paddock")) : s().value("test/startWithWindows", false).toBool();
}
bool setStartWithWindows(bool on) {
	if (!g_test.isEmpty()) {
		s().setValue("test/startWithWindows", on);
		return true;
	}
	if (on)
		runKey().setValue(QStringLiteral("Paddock"),
						  QStringLiteral("\"%1\" --tray")
							  .arg(QDir::toNativeSeparators(QCoreApplication::applicationFilePath())));
	else
		runKey().remove(QStringLiteral("Paddock"));
	runKey().sync();
	return runKey().status() == QSettings::NoError;
}
bool loadOnDemand() {
	return s().value("background/loadOnDemand", true).toBool();
}
void setLoadOnDemand(bool on) {
	s().setValue("background/loadOnDemand", on);
}
int idleUnloadMinutes() {
	return s().value("background/idleUnloadMinutes", 30).toInt();
}
void setIdleUnloadMinutes(int minutes) {
	s().setValue("background/idleUnloadMinutes", minutes);
}
bool switchModels() {
	return s().value("background/switchModels", true).toBool();
}
void setSwitchModels(bool on) {
	s().setValue("background/switchModels", on);
}
bool useRouter() {
	return s().value("background/useRouter", true).toBool();
}
void setUseRouter(bool on) {
	s().setValue("background/useRouter", on);
}
int maxModels() {
	return std::clamp(s().value("background/maxModels", 1).toInt(), 1, 8);
}
void setMaxModels(int n) {
	s().setValue("background/maxModels", n);
}
QString serverName() {
	return s().value("background/serverName").toString();
}
QString serverNameOrDefault() {
	const QString name = serverName();
	return name.isEmpty() ? QSysInfo::machineHostName() : name;
}
void setServerName(const QString& name) {
	s().setValue("background/serverName", name);
}
QString serverDescription() {
	return s().value("background/serverDescription").toString();
}
void setServerDescription(const QString& text) {
	s().setValue("background/serverDescription", text);
}
bool yieldGpu() {
	return s().value("background/yieldGpu", true).toBool();
}
void setYieldGpu(bool on) {
	s().setValue("background/yieldGpu", on);
}
QStringList yieldIgnored() {
	return s().value("background/yieldIgnored").toStringList();
}
void setYieldIgnored(const QStringList& names) {
	s().setValue("background/yieldIgnored", names);
}
int sleepMinutes() {
	return s().value("background/sleepMinutes", 0).toInt();
}
void setSleepMinutes(int minutes) {
	s().setValue("background/sleepMinutes", minutes);
}
QString routerPresetPath() {
	const QString dir = (g_test.isEmpty() ? QDir::homePath() : g_test) + QStringLiteral("/.paddock");
	QDir().mkpath(dir);
	return dir + QStringLiteral("/router-models.ini");
}
bool startServerOnLaunch() {
	return s().value("background/startServerOnLaunch", false).toBool();
}
void setStartServerOnLaunch(bool on) {
	s().setValue("background/startServerOnLaunch", on);
}
QByteArray benchmarkResults() {
	return s().value("benchmark/results").toByteArray();
}
void setBenchmarkResults(const QByteArray& json) {
	s().setValue("benchmark/results", json);
}

bool checkUpdatesOnStart() {
	return s().value("llama/checkUpdatesOnStart", true).toBool();
}
void setCheckUpdatesOnStart(bool on) {
	s().setValue("llama/checkUpdatesOnStart", on);
}
bool checkAppUpdatesOnStart() {
	return s().value("app/checkUpdatesOnStart", true).toBool();
}
void setCheckAppUpdatesOnStart(bool on) {
	s().setValue("app/checkUpdatesOnStart", on);
}
QString skippedAppVersion() {
	return s().value("app/skipVersion").toString();
}
void setSkippedAppVersion(const QString& version) {
	s().setValue("app/skipVersion", version);
}

} // namespace PdSettings
