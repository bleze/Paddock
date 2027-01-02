#pragma once

#include <QDateTime>

#include "core/PdLaunchConfig.h"

#include <QString>
#include <QStringList>

// Persistent preferences (%APPDATA%/Paddock/Paddock.ini).
namespace PdSettings {

// Test: everything Paddock keeps goes in this folder, and it doesn't touch what starts with Windows. Before any other call.
void useTestFolder(const QString& dir);
[[nodiscard]] QString testFolder();

[[nodiscard]] QString llamaDir();
void setLlamaDir(const QString& dir);
[[nodiscard]] QString llamaServerExe();

[[nodiscard]] QStringList modelDirs();
void setModelDirs(const QStringList& dirs);

[[nodiscard]] QString downloadDir();
void setDownloadDir(const QString& dir);

[[nodiscard]] QString hfToken();
void setHfToken(const QString& token);

[[nodiscard]] bool watchdogEnabled();
void setWatchdogEnabled(bool on);
[[nodiscard]] int watchdogMinCommitMiB();
void setWatchdogMinCommitMiB(int mib);

[[nodiscard]] QString lastModel();
void setLastModel(const QString& id);

[[nodiscard]] bool hasLaunchConfig(const QString& modelId);
[[nodiscard]] PdLaunchConfig launchConfig(const QString& modelId);
void setLaunchConfig(const QString& modelId, const PdLaunchConfig& cfg);
// last measured generation speed for a model (0 = never measured)
[[nodiscard]] double measuredTps(const QString& modelId, QDateTime* when = nullptr);
void setMeasuredTps(const QString& modelId, double tps);
// host/port/api key shared by all models
[[nodiscard]] PdLaunchConfig serverDefaults();
void setServerDefaults(const PdLaunchConfig& cfg);

[[nodiscard]] QString lastServerUrl(); // for coding tools when nothing is running
[[nodiscard]] bool checkUpdatesOnStart();
void setCheckUpdatesOnStart(bool on);
// Paddock's own updates (PdAppUpdater): look for a new release on start; a version the user skipped
[[nodiscard]] bool checkAppUpdatesOnStart();
void setCheckAppUpdatesOnStart(bool on);
// what this PC is called in /health, for programs that list several: the name the user gave it (may be empty), else Windows' name for it
[[nodiscard]] QString serverName();
[[nodiscard]] QString serverNameOrDefault();
void setServerName(const QString& name);
[[nodiscard]] QString serverDescription(); // shown with the name; may be empty
void setServerDescription(const QString& text);
// while another program uses the GPU, requests load no model and an idle one is unloaded
[[nodiscard]] bool yieldGpu();
void setYieldGpu(bool on);
[[nodiscard]] QStringList yieldIgnored(); // programs that may use it without Paddock giving way
void setYieldIgnored(const QStringList& names);
[[nodiscard]] QString skippedAppVersion();
void setSkippedAppVersion(const QString& version);
// first-run setup finished at least once
[[nodiscard]] bool setupDone();
// permission mode Claude Code starts in against the local model: default (Manual), acceptEdits or plan.
// Auto mode needs Anthropic's server-side safety check, which a local llama-server can't provide.
[[nodiscard]] QString claudePermissionMode();
void setClaudePermissionMode(const QString& mode);
// load a model's vision projector (--mmproj) when one is on disk: lets it read images, costs ~1 GB VRAM
[[nodiscard]] bool useVision();
void setUseVision(bool on);
// use a separate MTP draft head file (-md) when one is on disk: usually newer/faster than the built-in one
[[nodiscard]] bool useMtpFile();
void setUseMtpFile(bool on);
// project folder coding tools were last started in
[[nodiscard]] QString toolProjectDir();
// project folders coding tools were started in, most recent first
[[nodiscard]] QStringList recentProjects();
void addRecentProject(const QString& dir); // also becomes toolProjectDir()
[[nodiscard]] QString selectedTool();
void setSelectedTool(const QString& id);
// coding tools get Paddock's web search and page reader (its MCP server) next to the local model
[[nodiscard]] bool toolsWebSearch();
void setToolsWebSearch(bool on);
// the last tool-calling check of a model (PdToolCheck::Result as JSON); empty = never checked
[[nodiscard]] QJsonObject toolCheck(const QString& modelId);
void setToolCheck(const QString& modelId, const QJsonObject& result);
// a coding tool version the user chose to start without updating to (not offered again before starting)
[[nodiscard]] QString skippedToolUpdate(const QString& id);
void setSkippedToolUpdate(const QString& id, const QString& version);
void setToolProjectDir(const QString& dir);
void setSetupDone(bool done);
// where Paddock installs llama.cpp builds by default (%LOCALAPPDATA%/Paddock/llama.cpp)
[[nodiscard]] QString defaultLlamaRoot();

// ── in the background ──
// closing the window keeps Paddock (and the server) running in the notification area
// Models page: "cards" or "list"
[[nodiscard]] QString modelsView();
void setModelsView(const QString& view);
[[nodiscard]] bool keepInTray();
void setKeepInTray(bool on);
// Paddock starts (hidden in the tray) when the user signs in to Windows: the HKCU Run key
[[nodiscard]] bool startWithWindows();
bool setStartWithWindows(bool on);
// Paddock answers on the server port itself and loads the model when a request comes in (PdGateway)
[[nodiscard]] bool loadOnDemand();
void setLoadOnDemand(bool on);
// unload the model after this many minutes without requests, 0 = never (needs loadOnDemand)
[[nodiscard]] int idleUnloadMinutes();
void setIdleUnloadMinutes(int minutes);
// a request that names another model on this PC loads that model (needs loadOnDemand)
[[nodiscard]] bool switchModels();
void setSwitchModels(bool on);
// run models through llama.cpp's router (llama-server without -m) when the build has it (needs loadOnDemand)
[[nodiscard]] bool useRouter();
void setUseRouter(bool on);
// how many models the router keeps loaded at once; a new one unloads the least recently used
[[nodiscard]] int maxModels();
void setMaxModels(int n);
// llama-server's --sleep-idle-seconds in minutes: the model leaves memory but its server stays, 0 = never
[[nodiscard]] int sleepMinutes();
void setSleepMinutes(int minutes);
// the --models-preset file Paddock writes for the router
[[nodiscard]] QString routerPresetPath();
// start the server with the last model when Paddock starts
[[nodiscard]] bool startServerOnLaunch();
void setStartServerOnLaunch(bool on);

// benchmark results, newest last (JSON array, see PdBenchPage)
[[nodiscard]] QByteArray benchmarkResults();
void setBenchmarkResults(const QByteArray& json);

} // namespace PdSettings
