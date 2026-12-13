#pragma once

#include <QList>
#include <QString>

class QProcess;

// Another model the server can switch to when a tool asks for it by alias (Paddock's gateway).
struct PdToolModel {
	QString alias;
	QString displayName;
	int ctx = 0;
};

// Where the local server can be reached, as coding tools should see it.
struct PdToolEndpoint {
	QString baseUrl; // http://127.0.0.1:8080 (no /v1)
	QString apiKey;
	QString model; // llama-server --alias
	QString displayName;
	int ctx = 0;
	QList<PdToolModel> others; // the other models on this PC, for tools that list models in their config
	bool webTools = false; // add Paddock's web search and page reader (Paddock.exe --mcp-web) as an MCP server
};

struct PdToolStatus {
	QString id;
	QString name;
	QString exePath;
	bool installed = false;
	bool supportsConfig = false;
	bool supportsLauncher = false;
	QString configPath;
	bool configured = false;	 // our settings are present in its config
	bool configCurrent = false; // ...and point at the current endpoint/model
	QString launcherPath;
	bool launcherPresent = false;
	QString usage; // how to start it against the local model
	QString notes;
	bool opensEditor = false; // Start opens the project in VSCodium instead of a terminal; no launcher script
	QString version;		  // known without running the tool (VSCodium, the Continue extension); else empty
};

// Detects coding CLIs and adds/removes settings that point them at the local
// llama-server. Every config edit is backed up first and remembers previous
// values so removal restores exactly what was there.
// how a tool starts: a fresh session, the most recent one in the folder, or the tool's own session picker
enum class PdSession { New, Continue, Pick };

namespace PdCodingTools {

// Whether the tool has an earlier conversation in this folder to continue: 1 yes, 0 no, -1 can't tell
// (Claude Code: ~/.claude/projects/<folder>/*.jsonl; Aider: .aider.chat.history.md in the folder).
[[nodiscard]] int hasSessions(const QString& id, const QString& dir);

[[nodiscard]] QList<PdToolStatus> detect(const PdToolEndpoint& ep);
[[nodiscard]] bool applyConfig(const QString& id, const PdToolEndpoint& ep, QString* error);
[[nodiscard]] bool removeConfig(const QString& id, QString* error);
[[nodiscard]] bool writeLauncher(const QString& id, const PdToolEndpoint& ep, QString* error);
[[nodiscard]] bool removeLauncher(const QString& id, QString* error);
// what installing the tool runs, for the confirmation dialog (empty = can't install)
[[nodiscard]] QString installSummary(const QString& id);
[[nodiscard]] QString toolName(const QString& id); // display name, or the id when unknown
// the PowerShell install script, or with update the script that updates an existing install (empty = can't)
[[nodiscard]] QString installScript(const QString& id, bool update = false);
// starts the install (or update) in a visible PowerShell window; proc emits finished() when it is done
[[nodiscard]] bool startInstall(const QString& id, QProcess* proc, QString* error, bool update = false);

// ── versions and updates ──
// what prints the installed version (--version, or `grok version`)
[[nodiscard]] QStringList versionArgs(const QString& id);
// the first x.y.z in a tool's --version output ("opencode v2.4.6" → "2.4.6"); empty if there is none
[[nodiscard]] QString parseVersion(const QString& text);
// <0, 0, >0 like strcmp, by numeric parts
[[nodiscard]] int compareVersions(const QString& a, const QString& b);
// where the newest version is published (npm, GitHub releases, PyPI); empty = no update check for this tool
[[nodiscard]] QString latestVersionUrl(const QString& id);
// the newest version in that reply: for GitHub the newest stable release that has the Windows build Paddock
// installs, for Claude Code the release channel set in its settings (latest unless set to stable)
[[nodiscard]] QString parseLatestVersion(const QString& id, const QByteArray& reply);
// whether Paddock can update this install: Claude Code updates itself; the others only when Paddock's own
// installer put them there. Otherwise *why says how it was installed and where to update it.
[[nodiscard]] bool canUpdate(const QString& id, const QString& exePath, QString* why = nullptr);
// whether a program is running from this exe (its file is locked); an update that replaces it would fail
[[nodiscard]] bool isRunning(const QString& exePath);
// the modes the tool supports from the command line (New is always first)
[[nodiscard]] QList<PdSession> sessionModes(const QString& id);
// arguments added to the launcher for a mode
[[nodiscard]] QString sessionArgs(const QString& id, PdSession mode);
// where older sessions are found inside the tool, when it has no command-line picker (may be empty)
[[nodiscard]] QString sessionHint(const QString& id);
// refreshes the launcher, then opens a new terminal window in workDir running it
[[nodiscard]] bool startInTerminal(const QString& id, const PdToolEndpoint& ep, const QString& workDir, QString* error,
								   PdSession session = PdSession::New);

[[nodiscard]] QString launcherDir();
[[nodiscard]] bool launcherDirOnPath();
[[nodiscard]] bool addLauncherDirToPath(QString* error);

} // namespace PdCodingTools
