#pragma once

#include <QList>
#include <QString>

class QProcess;

// Where the local server can be reached, as coding tools should see it.
struct PdToolEndpoint {
	QString baseUrl; // http://127.0.0.1:8080 (no /v1)
	QString apiKey;
	QString model; // llama-server --alias
	QString displayName;
	int ctx = 0;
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
};

// Detects coding CLIs and adds/removes settings that point them at the local
// llama-server. Every config edit is backed up first and remembers previous
// values so removal restores exactly what was there.
// how a tool starts: a fresh session, the most recent one in the folder, or the tool's own session picker
enum class PdSession { New, Continue, Pick };

namespace PdCodingTools {

[[nodiscard]] QList<PdToolStatus> detect(const PdToolEndpoint& ep);
[[nodiscard]] bool applyConfig(const QString& id, const PdToolEndpoint& ep, QString* error);
[[nodiscard]] bool removeConfig(const QString& id, QString* error);
[[nodiscard]] bool writeLauncher(const QString& id, const PdToolEndpoint& ep, QString* error);
[[nodiscard]] bool removeLauncher(const QString& id, QString* error);
// what installing the tool runs, for the confirmation dialog (empty = can't install)
[[nodiscard]] QString installSummary(const QString& id);
[[nodiscard]] QString toolName(const QString& id); // display name, or the id when unknown
// the PowerShell install script (empty = can't install)
[[nodiscard]] QString installScript(const QString& id);
// starts the install in a visible PowerShell window; proc emits finished() when it is done
[[nodiscard]] bool startInstall(const QString& id, QProcess* proc, QString* error);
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
