#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

// What Llama Chat's web tools may reach, and the record of what they did. Shared by the Paddock window
// and the `Paddock.exe --mcp-web` process llama-server starts, through two files in ~/.paddock:
// web-policy.json (the rules, re-read on every request) and web-activity.jsonl (one line per request).
struct PdWebPolicy {
	enum class Unknown { Allow, Ask, Block }; // sites on neither list
	Unknown unknown = Unknown::Allow;
	bool searches = true; // web_search, which always goes to DuckDuckGo
	QStringList allowed;  // entries: example.com (and its subdomains), or a bare ending like cn
	QStringList blocked;

	enum class Verdict { Allow, Ask, Block };
	struct Decision {
		Verdict verdict = Verdict::Allow;
		QString rule; // the entry that matched, empty when the unknown-site setting decided
	};
	// blocked entries win over allowed ones; then the unknown-site setting
	[[nodiscard]] Decision decide(const QString& host) const;

	[[nodiscard]] static PdWebPolicy load();
	bool save(QString* error = nullptr) const;
	// "https://Www.Example.com/x" -> "www.example.com", "*.cn" -> "cn"; empty when it isn't a site
	[[nodiscard]] static QString normalize(const QString& entry);
	[[nodiscard]] static bool matches(const QString& host, const QString& entry);
	// adds to one list and takes it off the other
	void allow(const QString& entry);
	void block(const QString& entry);

	[[nodiscard]] static QString policyPath();
};

namespace PdWebActivity {

[[nodiscard]] QString logPath();
// one request: tool ("search"/"fetch"), what was asked (query or address), the site, the outcome
// ("ok", "blocked", "failed"), why, and bytes received
void append(const QString& tool, const QString& asked, const QString& host, const QString& result,
			const QString& why = {}, qint64 bytes = 0);
// keeps the newest lines when the file grows past ~1 MB
void trim();

// the local channel the --mcp-web process uses to ask the Paddock window about a site
[[nodiscard]] QString askServerName();

} // namespace PdWebActivity
