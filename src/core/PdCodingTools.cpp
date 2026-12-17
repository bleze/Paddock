#include "core/PdCodingTools.h"
#include "core/PdSettings.h"
#include "core/PdWebTools.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QProcess>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <functional>

namespace {

QString home() {
	return QDir::homePath();
}

// PATH as Windows has it now (machine + user, from the registry), not the copy this process started with:
// tools installed while Paddock runs add themselves there
QStringList freshPath() {
	QStringList out;
#ifdef Q_OS_WIN
	auto expand = [](const QString& s) {
		wchar_t buf[32767];
		const DWORD n = ExpandEnvironmentStringsW(reinterpret_cast<const wchar_t*>(s.utf16()), buf, 32767);
		return n > 0 && n <= 32767 ? QString::fromWCharArray(buf, int(n) - 1) : s;
	};
	const QSettings machine(QStringLiteral("HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Control\\Session "
										   "Manager\\Environment"),
							QSettings::NativeFormat);
	const QSettings user(QStringLiteral("HKEY_CURRENT_USER\\Environment"), QSettings::NativeFormat);
	for (const QString& part : {machine.value(QStringLiteral("Path")).toString(), user.value(QStringLiteral("Path")).toString()})
		for (const QString& d : expand(part).split(QLatin1Char(';'), Qt::SkipEmptyParts))
			if (!out.contains(d.trimmed(), Qt::CaseInsensitive))
				out << d.trimmed();
#endif
	for (const QString& d : qEnvironmentVariable("PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts))
		if (!out.contains(d, Qt::CaseInsensitive))
			out << d;
	return out;
}

QString findExe(const QString& name) {
	QString exe = QStandardPaths::findExecutable(name, freshPath());
	if (!exe.isEmpty())
		return exe;
	const QString appData = qEnvironmentVariable("APPDATA");
	const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
	const QStringList extra = {home() + "/.local/bin",
							   appData + "/npm",
							   home() + "/.bun/bin",
							   home() + "/." + name + "/bin",
							   localAppData + "/Programs/" + name,
							   home() + "/.cargo/bin",
							   home() + "/scoop/shims"};
	return QStandardPaths::findExecutable(name, extra);
}

// Paddock's web search and page reader as an MCP server: Paddock.exe --mcp-web over stdin/stdout
QString webToolsExe() {
	return QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
}
const QString kWebToolsName = QStringLiteral("paddock-web");

// ── JSON helpers ────────────────────────────────────────────────────────────

bool readJson(const QString& path, QJsonObject* out, QString* error) {
	*out = {};
	QFile f(path);
	if (!f.exists())
		return true;
	if (!f.open(QIODevice::ReadOnly)) {
		*error = f.errorString();
		return false;
	}
	const QByteArray data = f.readAll();
	if (data.trimmed().isEmpty())
		return true;
	QJsonParseError pe{};
	const auto doc = QJsonDocument::fromJson(data, &pe);
	if (!doc.isObject()) {
		*error = QStringLiteral("%1 is not plain JSON (%2). Edit it by hand or use the launcher script instead.")
					 .arg(QDir::toNativeSeparators(path), pe.errorString());
		return false;
	}
	*out = doc.object();
	return true;
}

bool backup(const QString& path) {
	if (!QFileInfo::exists(path))
		return true;
	const QString stamp = path + ".paddock-backup-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
	QString b = stamp;
	for (int n = 2; QFileInfo::exists(b); ++n) // two changes within a second
		b = stamp + '-' + QString::number(n);
	return QFile::copy(path, b);
}

bool writeText(const QString& path, const QByteArray& data, QString* error) {
	QDir().mkpath(QFileInfo(path).absolutePath());
	QSaveFile f(path);
	if (!f.open(QIODevice::WriteOnly)) {
		*error = f.errorString();
		return false;
	}
	f.write(data);
	if (!f.commit()) {
		*error = f.errorString();
		return false;
	}
	return true;
}

bool writeJson(const QString& path, const QJsonObject& o, QString* error) {
	if (!backup(path)) {
		*error = QStringLiteral("Could not back up %1").arg(path);
		return false;
	}
	return writeText(path, QJsonDocument(o).toJson(QJsonDocument::Indented), error);
}

// remembered state per tool (previous values we replaced)
QSettings& state() {
	static QSettings s;
	return s;
}

QJsonObject loadState(const QString& id) {
	return QJsonDocument::fromJson(state().value("tools/" + id).toByteArray()).object();
}

void saveState(const QString& id, const QJsonObject& o) {
	if (o.isEmpty())
		state().remove("tools/" + id);
	else
		state().setValue("tools/" + id, QJsonDocument(o).toJson(QJsonDocument::Compact));
	state().sync();
}

// ── Claude Code ─────────────────────────────────────────────────────────────

QString claudeSettingsPath() {
	return home() + "/.claude/settings.json";
}

QList<QPair<QString, QString>> claudeEnv(const PdToolEndpoint& ep) {
	const QString token = ep.apiKey.isEmpty() ? QStringLiteral("paddock-local") : ep.apiKey;
	QList<QPair<QString, QString>> env = {
		{"ANTHROPIC_BASE_URL", ep.baseUrl},
		{"ANTHROPIC_AUTH_TOKEN", token},
		{"ANTHROPIC_MODEL", ep.model},
		{"ANTHROPIC_DEFAULT_OPUS_MODEL", ep.model},
		{"ANTHROPIC_DEFAULT_SONNET_MODEL", ep.model},
		{"ANTHROPIC_DEFAULT_HAIKU_MODEL", ep.model},
		{"CLAUDE_CODE_SUBAGENT_MODEL", ep.model},
		{"API_TIMEOUT_MS", "3000000"},
		{"CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC", "1"},
	};
	if (ep.ctx > 0) {
		// Claude Code doesn't know local model names and would assume a 1M window; tell it the server's real
		// context so it compacts in time, and keep one reply to a quarter of it (Claude Code's default is 32k)
		env.append({"CLAUDE_CODE_MAX_CONTEXT_TOKENS", QString::number(ep.ctx)});
		env.append({"CLAUDE_CODE_MAX_OUTPUT_TOKENS", QString::number(std::min(32000, ep.ctx / 4))});
	}
	return env;
}

bool applyClaude(const PdToolEndpoint& ep, QString* error) {
	const QString path = claudeSettingsPath();
	QJsonObject root;
	if (!readJson(path, &root, error))
		return false;
	QJsonObject env = root.value("env").toObject();
	QJsonObject st = loadState("claude");
	QJsonObject prev = st.value("prev").toObject();
	QJsonObject applied;
	const bool firstTime = !st.contains("applied");
	for (const auto& [k, v] : claudeEnv(ep)) {
		// remember the user's own value the first time only, never one we wrote
		if (firstTime || !prev.contains(k))
			prev[k] = env.contains(k) ? env.value(k) : QJsonValue(QJsonValue::Null);
		env[k] = v;
		applied[k] = v;
	}
	root["env"] = env;
	if (!writeJson(path, root, error))
		return false;
	st["prev"] = prev;
	st["applied"] = applied;
	saveState("claude", st);
	return true;
}

bool removeClaude(QString* error) {
	const QString path = claudeSettingsPath();
	QJsonObject root;
	if (!readJson(path, &root, error))
		return false;
	QJsonObject env = root.value("env").toObject();
	const QJsonObject st = loadState("claude");
	const QJsonObject prev = st.value("prev").toObject();
	const QJsonObject applied = st.value("applied").toObject();
	for (auto it = applied.begin(); it != applied.end(); ++it) {
		if (env.value(it.key()) != it.value())
			continue; // user changed it since: leave alone
		const QJsonValue p = prev.value(it.key());
		if (p.isNull() || p.isUndefined())
			env.remove(it.key());
		else
			env[it.key()] = p;
	}
	if (env.isEmpty())
		root.remove("env");
	else
		root["env"] = env;
	if (!writeJson(path, root, error))
		return false;
	saveState("claude", {});
	return true;
}

// ── OpenCode ────────────────────────────────────────────────────────────────

QString openCodePath() {
	return home() + "/.config/opencode/opencode.json";
}

QJsonObject openCodeProvider(const PdToolEndpoint& ep) {
	auto entry = [](const QString& alias, const QString& name, int ctx) {
		ctx = ctx > 0 ? ctx : 32768;
		return QJsonObject{{"name", name.isEmpty() ? alias : name},
						   {"limit", QJsonObject{{"context", ctx}, {"output", std::min(32000, ctx / 4)}}}};
	};
	// every model on this PC: OpenCode's /models lists them and Paddock loads the one asked for
	QJsonObject models{{ep.model, entry(ep.model, ep.displayName, ep.ctx)}};
	for (const auto& m : ep.others)
		if (!m.alias.isEmpty() && !models.contains(m.alias))
			models.insert(m.alias, entry(m.alias, m.displayName, m.ctx));
	QJsonObject options{{"baseURL", ep.baseUrl + "/v1"}};
	if (!ep.apiKey.isEmpty())
		options["apiKey"] = ep.apiKey;
	return QJsonObject{{"npm", "@ai-sdk/openai-compatible"},
					   {"name", "llama.cpp (Paddock)"},
					   {"options", options},
					   {"models", models}};
}

// OpenCode's "mcp" entry for Paddock's web tools
QJsonObject openCodeMcp() {
	return QJsonObject{{"type", "local"},
					   {"command", QJsonArray{webToolsExe(), QString::fromLatin1(PdWebTools::kMcpFlag)}},
					   {"enabled", true}};
}

// adds or takes out Paddock's web tools in an OpenCode config
void setOpenCodeMcp(QJsonObject& root, bool on) {
	QJsonObject mcp = root.value("mcp").toObject();
	if (on)
		mcp[kWebToolsName] = openCodeMcp();
	else
		mcp.remove(kWebToolsName);
	if (mcp.isEmpty())
		root.remove("mcp");
	else
		root["mcp"] = mcp;
}

bool applyOpenCode(const PdToolEndpoint& ep, QString* error) {
	const QString path = openCodePath();
	if (QFileInfo::exists(home() + "/.config/opencode/opencode.jsonc")) {
		*error = QStringLiteral("OpenCode uses opencode.jsonc (with comments) here; use the launcher script instead.");
		return false;
	}
	QJsonObject root;
	if (!readJson(path, &root, error))
		return false;
	QJsonObject st = loadState("opencode");
	if (!st.contains("prevModel"))
		st["prevModel"] = root.contains("model") ? root.value("model") : QJsonValue(QJsonValue::Null);
	if (!root.contains("$schema"))
		root["$schema"] = "https://opencode.ai/config.json";
	QJsonObject providers = root.value("provider").toObject();
	providers["paddock"] = openCodeProvider(ep);
	root["provider"] = providers;
	root["model"] = "paddock/" + ep.model;
	setOpenCodeMcp(root, ep.webTools);
	if (!writeJson(path, root, error))
		return false;
	st["model"] = root["model"];
	saveState("opencode", st);
	return true;
}

bool removeOpenCode(QString* error) {
	const QString path = openCodePath();
	QJsonObject root;
	if (!readJson(path, &root, error))
		return false;
	const QJsonObject st = loadState("opencode");
	QJsonObject providers = root.value("provider").toObject();
	providers.remove("paddock");
	if (providers.isEmpty())
		root.remove("provider");
	else
		root["provider"] = providers;
	setOpenCodeMcp(root, false);
	if (root.value("model") == st.value("model")) {
		const QJsonValue p = st.value("prevModel");
		if (p.isNull() || p.isUndefined())
			root.remove("model");
		else
			root["model"] = p;
	}
	if (!writeJson(path, root, error))
		return false;
	saveState("opencode", {});
	return true;
}

// ── Codex CLI (managed TOML block, used with --profile paddock) ─────────────

const QString kBlockBegin = QStringLiteral("# >>> Paddock managed block (remove it from Paddock) >>>");
const QString kBlockEnd = QStringLiteral("# <<< Paddock managed block <<<");

QString codexPath() {
	const QString env = qEnvironmentVariable("CODEX_HOME");
	return (env.isEmpty() ? home() + "/.codex" : env) + "/config.toml";
}

QString tomlString(const QString& s) {
	QString e = s;
	e.replace('\\', "\\\\").replace('"', "\\\"");
	return '"' + e + '"';
}

QString stripBlock(const QString& text, bool* had) {
	const auto b = text.indexOf(kBlockBegin);
	const auto e = text.indexOf(kBlockEnd);
	if (had)
		*had = b >= 0 && e > b;
	if (b < 0 || e < b)
		return text;
	QString out = text.left(b) + text.mid(e + kBlockEnd.size());
	while (out.endsWith("\n\n"))
		out.chop(1);
	return out;
}

QString readAll(const QString& path) {
	QFile f(path);
	return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

bool applyCodex(const PdToolEndpoint& ep, QString* error) {
	const QString path = codexPath();
	QString text = stripBlock(readAll(path), nullptr);
	QStringList b;
	b << kBlockBegin;
	b << "[model_providers.paddock]";
	b << "name = \"llama.cpp (Paddock)\"";
	b << "base_url = " + tomlString(ep.baseUrl + "/v1");
	b << "wire_api = \"responses\"";
	if (!ep.apiKey.isEmpty())
		b << "http_headers = { \"Authorization\" = " + tomlString("Bearer " + ep.apiKey) + " }";
	b << "";
	b << "[profiles.paddock]";
	b << "model_provider = \"paddock\"";
	b << "model = " + tomlString(ep.model);
	if (ep.ctx > 0)
		b << QStringLiteral("model_context_window = %1").arg(ep.ctx);
	if (ep.webTools) {
		b << "";
		b << "[mcp_servers." + kWebToolsName + "]";
		b << "command = " + tomlString(webToolsExe());
		b << "args = [" + tomlString(QString::fromLatin1(PdWebTools::kMcpFlag)) + "]";
		b << "tool_timeout_sec = 90"; // a slow page takes up to a minute
	}
	b << kBlockEnd;
	if (!text.isEmpty() && !text.endsWith('\n'))
		text += '\n';
	if (!text.isEmpty())
		text += '\n';
	text += b.join('\n') + '\n';
	if (!backup(path)) {
		*error = QStringLiteral("Could not back up %1").arg(path);
		return false;
	}
	return writeText(path, text.toUtf8(), error);
}

bool removeCodex(QString* error) {
	const QString path = codexPath();
	bool had = false;
	const QString text = stripBlock(readAll(path), &had);
	if (!had)
		return true;
	if (!backup(path)) {
		*error = QStringLiteral("Could not back up %1").arg(path);
		return false;
	}
	return writeText(path, text.toUtf8(), error);
}

// ── VSCodium and the Continue extension ─────────────────────────────────────

// VSCodium.exe: the per-user install, a machine-wide one, Scoop's, or the one whose bin\codium.cmd is on PATH
QString vscodiumExe() {
	const QString local = qEnvironmentVariable("LOCALAPPDATA"), pf = qEnvironmentVariable("ProgramFiles");
	for (const QString& c : {local + "/Programs/VSCodium/VSCodium.exe", pf + "/VSCodium/VSCodium.exe",
							 home() + "/scoop/apps/vscodium/current/VSCodium.exe"})
		if (QFileInfo::exists(c))
			return QDir::cleanPath(c);
	const QString cmd = QStandardPaths::findExecutable(QStringLiteral("codium"), freshPath());
	if (!cmd.isEmpty()) {
		const QString exe = QDir::cleanPath(QFileInfo(cmd).absolutePath() + "/../VSCodium.exe");
		if (QFileInfo::exists(exe))
			return exe;
	}
	return {};
}

// its command line (installs extensions)
QString codiumCli(const QString& exe) {
	return QDir::toNativeSeparators(QFileInfo(exe).absolutePath() + "/bin/codium.cmd");
}

// the version its installer registered (the release number, 1.143.17232), else the one in its package.json
QString vscodiumVersion(const QString& exe) {
	const QString dir = QDir::cleanPath(QFileInfo(exe).absolutePath());
#ifdef Q_OS_WIN
	for (const char* root : {"HKEY_CURRENT_USER", "HKEY_LOCAL_MACHINE"}) {
		QSettings un(QStringLiteral("%1\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall").arg(QLatin1String(root)),
					 QSettings::NativeFormat);
		for (const QString& g : un.childGroups()) {
			un.beginGroup(g);
			const QString name = un.value(QStringLiteral("DisplayName")).toString();
			const QString loc = QDir::cleanPath(QDir::fromNativeSeparators(un.value(QStringLiteral("InstallLocation")).toString()));
			const QString ver = un.value(QStringLiteral("DisplayVersion")).toString();
			un.endGroup();
			if (name.startsWith(QLatin1String("VSCodium")) && loc.compare(dir, Qt::CaseInsensitive) == 0 && !ver.isEmpty())
				return ver;
		}
	}
#endif
	QFile f(dir + "/resources/app/package.json");
	if (f.open(QIODevice::ReadOnly))
		return QJsonDocument::fromJson(f.readAll()).object().value("version").toString();
	return {};
}

// where VSCodium keeps extensions; the newest Continue in it and its version
QString continueDir(QString* version) {
	const QDir ext(home() + "/.vscode-oss/extensions");
	static const QRegularExpression re(QStringLiteral("^continue\\.continue-(\\d+\\.\\d+\\.\\d+)"),
									   QRegularExpression::CaseInsensitiveOption);
	QString best, bestVer;
	for (const QString& d : ext.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
		const auto m = re.match(d);
		if (m.hasMatch() && (bestVer.isEmpty() || PdCodingTools::compareVersions(m.captured(1), bestVer) > 0)) {
			best = ext.filePath(d);
			bestVer = m.captured(1);
		}
	}
	if (version)
		*version = bestVer;
	return best;
}

QString continueConfigPath() {
	return home() + "/.continue/config.yaml";
}

// Paddock's models sit in a marked part of the models list; nothing else in the file is touched
const QString kYamlBegin = QStringLiteral("# >>> Paddock models (remove them from Paddock) >>>");
const QString kYamlEnd = QStringLiteral("# <<< Paddock models <<<");
const QString kYamlMcpBegin = QStringLiteral("# >>> Paddock web tools (remove them from Paddock) >>>");
const QString kYamlMcpEnd = QStringLiteral("# <<< Paddock web tools <<<");
const QString kYamlSkeleton = QStringLiteral("name: Local Config\nversion: 1.0.0\nschema: v1\nmodels:\n");

// a list Paddock keeps a marked part of: "models" (state keys addedKey, emptyList) and "mcpServers"
// (mcpAddedKey, mcpEmptyList)
struct YamlList {
	QString key, begin, end, state;
};
const YamlList kYamlModels{QStringLiteral("models"), kYamlBegin, kYamlEnd, QString()};
const YamlList kYamlMcp{QStringLiteral("mcpServers"), kYamlMcpBegin, kYamlMcpEnd, QStringLiteral("mcp")};

QString stateKey(const YamlList& l, const char* name) {
	const QString n = QString::fromLatin1(name);
	return l.state.isEmpty() ? n : l.state + n.left(1).toUpper() + n.mid(1);
}

QString yamlString(const QString& s) {
	QString e = s;
	e.replace('\\', "\\\\").replace('"', "\\\"");
	return '"' + e + '"';
}

QStringList stripYamlBlock(const QStringList& lines, const YamlList& list, bool* had) {
	QStringList out;
	bool inside = false;
	*had = false;
	for (const QString& l : lines) {
		if (l.trimmed() == list.begin) {
			inside = *had = true;
			continue;
		}
		if (inside) {
			if (l.trimmed() == list.end)
				inside = false;
			continue;
		}
		out << l;
	}
	return out;
}

// the "<key>:" line, or -1
qsizetype yamlKeyLine(const QStringList& lines, const QString& key) {
	const QRegularExpression re(QStringLiteral(R"(^%1:\s*(\[\s*\])?\s*(#.*)?$)").arg(QRegularExpression::escape(key)));
	for (qsizetype i = 0; i < lines.size(); ++i)
		if (re.match(lines[i]).hasMatch())
			return i;
	return -1;
}

// the indentation of the list under line i ("  " when it has no item yet); *items: whether it has one
QString yamlItemIndent(const QStringList& lines, qsizetype i, bool* items) {
	*items = false;
	for (qsizetype j = i + 1; j < lines.size(); ++j) {
		const QString t = lines[j].trimmed();
		if (t.isEmpty() || t.startsWith('#'))
			continue;
		if (t.startsWith('-')) {
			*items = true;
			return lines[j].left(lines[j].indexOf('-'));
		}
		break; // the next key: an empty list
	}
	return QStringLiteral("  ");
}

// puts entries (made for an indentation) at the top of the list, in a marked part
void insertYamlBlock(QStringList& lines, const YamlList& list, const std::function<QStringList(const QString&)>& entries,
					 QJsonObject* st) {
	qsizetype i = yamlKeyLine(lines, list.key);
	if (i < 0) {
		while (!lines.isEmpty() && lines.last().isEmpty())
			lines.removeLast();
		lines << list.key + ':' << QString();
		i = lines.size() - 2;
		st->insert(stateKey(list, "addedKey"), true);
	} else if (lines[i].contains('[')) {
		lines[i] = list.key + ':'; // models: []
		st->insert(stateKey(list, "emptyList"), true);
	}
	bool items = false;
	const QString in = yamlItemIndent(lines, i, &items);
	QStringList block = {in + list.begin};
	block << entries(in) << in + list.end;
	for (qsizetype k = 0; k < block.size(); ++k)
		lines.insert(i + 1 + k, block[k]);
}

// takes the marked part out again and puts back the list as it was before Paddock's entries
QStringList removeYamlBlock(const QStringList& in, const YamlList& list, const QJsonObject& st, bool* had) {
	QStringList lines = stripYamlBlock(in, list, had);
	if (const qsizetype i = yamlKeyLine(lines, list.key); *had && i >= 0) {
		bool items = false;
		yamlItemIndent(lines, i, &items);
		if (!items && st.value(stateKey(list, "addedKey")).toBool()) {
			lines.removeAt(i);
			if (i < lines.size() && lines[i].isEmpty() && i > 0 && lines[i - 1].isEmpty())
				lines.removeAt(i);
		} else if (!items && st.value(stateKey(list, "emptyList")).toBool()) {
			lines[i] = list.key + QStringLiteral(": []");
		}
	}
	return lines;
}

QStringList continueEntries(const PdToolEndpoint& ep, const QString& in) {
	QStringList l;
	auto add = [&](const QString& alias, const QString& name, int ctx) {
		l << in + "- name: " + yamlString((name.isEmpty() ? alias : name) + " (Paddock)");
		l << in + "  provider: openai";
		l << in + "  model: " + yamlString(alias);
		l << in + "  apiBase: " + yamlString(ep.baseUrl + "/v1");
		l << in + "  apiKey: " + yamlString(ep.apiKey.isEmpty() ? QStringLiteral("paddock-local") : ep.apiKey);
		l << in + "  roles: [chat, edit, apply]";
		l << in + "  capabilities: [tool_use]";
		if (ctx > 0)
			l << in + "  defaultCompletionOptions:" << in + "    contextLength: " + QString::number(ctx);
	};
	add(ep.model, ep.displayName, ep.ctx); // first: Continue's default chat model
	for (const auto& m : ep.others)
		if (!m.alias.isEmpty() && m.alias != ep.model)
			add(m.alias, m.displayName, m.ctx);
	return l;
}

// config.yaml with Paddock's models (and web tools) in it; st records what Paddock had to add around them
QString continueText(const QString& current, const PdToolEndpoint& ep, QJsonObject* st) {
	QString text = current;
	text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
	if (text.trimmed().isEmpty()) {
		text = kYamlSkeleton;
		st->insert("createdFile", true);
	}
	bool had = false;
	QStringList lines = stripYamlBlock(text.split('\n'), kYamlModels, &had);
	// web tools turned off: their part goes, and the list as it was comes back
	lines = ep.webTools ? stripYamlBlock(lines, kYamlMcp, &had) : removeYamlBlock(lines, kYamlMcp, *st, &had);
	insertYamlBlock(lines, kYamlModels, [&](const QString& in) { return continueEntries(ep, in); }, st);
	if (ep.webTools)
		insertYamlBlock(lines, kYamlMcp, [](const QString& in) {
			return QStringList{in + "- name: " + yamlString(QStringLiteral("Paddock web search")),
							   in + "  command: " + yamlString(webToolsExe()),
							   in + "  args: [" + yamlString(QString::fromLatin1(PdWebTools::kMcpFlag)) + "]"};
		}, st);
	return lines.join('\n');
}

bool applyContinue(const PdToolEndpoint& ep, QString* error) {
	const QString path = continueConfigPath();
	if (QFileInfo::exists(home() + "/.continue/config.json") && !QFileInfo::exists(path)) {
		*error = QStringLiteral("Continue uses the old config.json here. Open Continue once so it moves to config.yaml, "
								"then try again.");
		return false;
	}
	const QString current = readAll(path);
	QJsonObject st = loadState("continue");
	const QString next = continueText(current, ep, &st);
	if (next == QString(current).replace(QLatin1String("\r\n"), QLatin1String("\n")))
		return true; // already like this: no backup, no write
	if (!backup(path)) {
		*error = QStringLiteral("Could not back up %1").arg(path);
		return false;
	}
	if (!writeText(path, next.toUtf8(), error))
		return false;
	saveState("continue", st);
	return true;
}

bool removeContinue(QString* error) {
	const QString path = continueConfigPath();
	const QJsonObject st = loadState("continue");
	QString text = readAll(path);
	text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
	bool hadModels = false, hadMcp = false;
	QStringList lines = removeYamlBlock(text.split('\n'), kYamlModels, st, &hadModels);
	lines = removeYamlBlock(lines, kYamlMcp, st, &hadMcp);
	if (!hadModels && !hadMcp) {
		saveState("continue", {});
		return true;
	}
	const QString out = lines.join('\n');
	if (!backup(path)) {
		*error = QStringLiteral("Could not back up %1").arg(path);
		return false;
	}
	if (st.value("createdFile").toBool() && out == kYamlSkeleton) {
		QFile::remove(path); // Paddock made it, and nothing else was added since
	} else if (!writeText(path, out.toUtf8(), error)) {
		return false;
	}
	saveState("continue", {});
	return true;
}

// opens the folder in VSCodium (for Continue: its config brought up to date first)
bool openInVscodium(const QString& id, const PdToolEndpoint& ep, const QString& workDir, QString* error) {
	const QString exe = vscodiumExe();
	if (exe.isEmpty()) {
		*error = QStringLiteral("VSCodium was not found. Install it from the VSCodium row.");
		return false;
	}
	if (id == QLatin1String("continue") && !applyContinue(ep, error))
		return false;
	QProcess p;
	p.setProgram(exe);
	p.setArguments({QDir::toNativeSeparators(workDir)});
	p.setWorkingDirectory(workDir);
	QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
	env.insert(QStringLiteral("PATH"), freshPath().join(QLatin1Char(';')));
	env.remove(QStringLiteral("ELECTRON_RUN_AS_NODE"));
	p.setProcessEnvironment(env);
	if (!p.startDetached()) {
		*error = QStringLiteral("Could not start VSCodium: %1").arg(p.errorString());
		return false;
	}
	return true;
}

bool isEditorTool(const QString& id) {
	return id == QLatin1String("vscodium") || id == QLatin1String("continue");
}

// ── launcher scripts ────────────────────────────────────────────────────────

QString batEscape(const QString& s) {
	QString e = s;
	return e.replace('%', "%%").replace('^', "^^").replace('&', "^&").replace('|', "^|").replace('<', "^<").replace(
		'>', "^>");
}

QString launcherName(const QString& id) {
	return id + "-local.cmd";
}

// the MCP config claude-local passes with --mcp-config
QString claudeMcpPath() {
	return PdCodingTools::launcherDir() + "/claude-mcp.json";
}

// GROK_HOME of the grok-local launcher
QString grokHome() {
	return QDir::fromNativeSeparators(home() + "/.paddock/grok");
}

QString grokConfig(const PdToolEndpoint& ep) {
	const QString key = ep.apiKey.isEmpty() ? QStringLiteral("paddock-local") : ep.apiKey;
	QStringList l;
	l << "# Generated by Paddock for grok-local: the local llama-server as Grok Build's model"
	  << "[model.paddock]"
	  << "name = " + tomlString((ep.displayName.isEmpty() ? ep.model : ep.displayName) + " (Paddock)")
	  << "model = " + tomlString(ep.model) << "base_url = " + tomlString(ep.baseUrl + "/v1")
	  << "api_key = " + tomlString(key) << "api_backend = \"chat_completions\"";
	if (ep.ctx > 0)
		l << "context_window = " + QString::number(ep.ctx);
	// the other models on this PC, so /model can pick them; Paddock loads the one asked for
	for (const auto& m : ep.others) {
		QString id = m.alias.toLower();
		id.replace(QRegularExpression(QStringLiteral("[^a-z0-9_-]")), QStringLiteral("-"));
		if (id.isEmpty() || id == QLatin1String("paddock"))
			continue;
		l << "" << "[model." + id + "]"
		  << "name = " + tomlString((m.displayName.isEmpty() ? m.alias : m.displayName) + " (Paddock)")
		  << "model = " + tomlString(m.alias) << "base_url = " + tomlString(ep.baseUrl + "/v1")
		  << "api_key = " + tomlString(key) << "api_backend = \"chat_completions\"";
		if (m.ctx > 0)
			l << "context_window = " + QString::number(m.ctx);
	}
	l << "" << "[models]" << "default = \"paddock\"";
	return l.join('\n') + '\n';
}

QString launcherBody(const QString& id, const PdToolEndpoint& ep) {
	QStringList l;
	l << "@echo off" << "rem Generated by Paddock: runs " + id + " against the local llama-server"
	  << "setlocal";
	auto set = [&](const QString& k, const QString& v) { l << "set \"" + k + "=" + batEscape(v) + "\""; };
	const QString key = ep.apiKey.isEmpty() ? QStringLiteral("paddock-local") : ep.apiKey;
	if (id == "claude") {
		for (const auto& [k, v] : claudeEnv(ep))
			set(k, v);
		// auto mode can't work against a local model (its safety check runs on Anthropic's servers), so start
		// in a mode that does instead of failing mid-turn
		QString web;
		if (ep.webTools)
			// Paddock's search next to the user's own MCP servers; Claude Code's WebSearch runs on Anthropic's
			// servers, so it is switched off for this session
			web = " --mcp-config \"" + batEscape(QDir::toNativeSeparators(claudeMcpPath())) +
				  "\" --disallowedTools WebSearch";
		// both take lists, so they go before a flag that ends them, never next to the user's own arguments
		l << "claude" + web + " --permission-mode " + PdSettings::claudePermissionMode() + " %*";
	} else if (id == "opencode") {
		const QString cfg = PdCodingTools::launcherDir() + "/opencode-paddock.json";
		set("OPENCODE_CONFIG", QDir::toNativeSeparators(cfg));
		l << "opencode %*";
	} else if (id == "qwen") {
		set("OPENAI_BASE_URL", ep.baseUrl + "/v1");
		set("OPENAI_API_KEY", key);
		set("OPENAI_MODEL", ep.model);
		l << "qwen %*";
	} else if (id == "aider") {
		set("OPENAI_API_BASE", ep.baseUrl + "/v1");
		set("OPENAI_API_KEY", key);
		l << "aider --model openai/" + batEscape(ep.model) + " %*";
	} else if (id == "codex") {
		l << "codex %* --profile paddock";
	} else if (id == "grok") {
		// its own home with only the local model: the user's ~/.grok login and sessions stay untouched, and
		// no xAI session token (which Grok prefers over XAI_API_KEY) is sent to llama-server
		set("GROK_HOME", QDir::toNativeSeparators(grokHome()));
		l << "grok %*";
	}
	l << "endlocal";
	return l.join("\r\n") + "\r\n";
}

struct ToolDef {
	QString id;
	QString name;
	QString exe;
	bool config;
	bool launcher;
};

// tools installed from their official GitHub release builds
struct ReleaseInstall {
	QString repo;	  // owner/name on GitHub
	QString assetX64; // release asset for x64 Windows
	QString assetArm; // ... for ARM64 Windows (empty: use the x64 build)
	QString folder;	  // %LOCALAPPDATA%\Programs\<folder>
	QStringList pathDirs; // sub-folders added to the user PATH ("." = the folder itself)
};
const ReleaseInstall* releaseInstall(const QString& id) {
	static const QHash<QString, ReleaseInstall> r = {
		{"opencode",
		 {"anomalyco/opencode", "opencode-windows-x64.zip", "opencode-windows-arm64.zip", "opencode", {"."}}},
		{"codex",
		 {"openai/codex", "codex-package-x86_64-pc-windows-msvc.tar.gz", "codex-package-aarch64-pc-windows-msvc.tar.gz",
		  "codex", {"bin", "codex-path"}}},
		{"qwen", {"QwenLM/qwen-code", "qwen-code-win-x64.zip", {}, "qwen-code", {"qwen-code\\bin"}}},
	};
	const auto it = r.constFind(id);
	return it == r.constEnd() ? nullptr : &it.value();
}

const QList<ToolDef>& tools() {
	static const QList<ToolDef> t = {
		{"claude", "Claude Code", "claude", true, true}, {"opencode", "OpenCode", "opencode", true, true},
		{"codex", "Codex CLI", "codex", true, true},	 {"qwen", "Qwen Code", "qwen", false, true},
		{"aider", "Aider", "aider", false, true},		 {"grok", "Grok Build", "grok", false, true},
		{"vscodium", "VSCodium", "", false, true},		 {"continue", "Continue (VSCodium)", "", true, true},
	};
	return t;
}

} // namespace

namespace PdCodingTools {

QString toolName(const QString& id) {
	for (const auto& t : tools())
		if (t.id == id)
			return t.name;
	return id;
}

QString installSummary(const QString& id) {
	if (id == QLatin1String("claude"))
		return QStringLiteral("Runs Anthropic's official installer:\n  irm https://claude.ai/install.ps1 | iex");
	if (const ReleaseInstall* r = releaseInstall(id))
		return QStringLiteral("Downloads the latest official Windows build from github.com/%1, unpacks it to "
							  "%LOCALAPPDATA%\\Programs\\%2 and adds it to your user PATH.")
			.arg(r->repo, r->folder);
	if (id == QLatin1String("grok"))
		return QStringLiteral("Runs xAI's official installer:\n  irm https://x.ai/cli/unified/install.ps1 | iex");
	if (id == QLatin1String("aider"))
		return QStringLiteral("Installs uv (Astral's Python tool manager) if it is missing, then:\n"
							  "  uv tool install --python python3.12 aider-chat@latest");
	if (id == QLatin1String("vscodium"))
		return QStringLiteral("Downloads the latest VSCodium user installer from github.com/VSCodium/vscodium and runs "
							  "it without questions: VSCodium goes to %LOCALAPPDATA%\\Programs\\VSCodium and codium on "
							  "your PATH, no admin rights needed.");
	if (id == QLatin1String("continue") && !vscodiumExe().isEmpty())
		return QStringLiteral("Installs the Continue extension from Open VSX into VSCodium:\n"
							  "  codium --install-extension Continue.continue");
	return {};
}

QString installScript(const QString& id, bool update) {
	QString body;
	if (id == QLatin1String("claude") && update) {
		// Claude Code updates itself, whichever way it was installed
		body = QStringLiteral("Update-PdPath\n"
							  "claude update\n"
							  "if ($LASTEXITCODE -ne 0) { throw \"claude update failed (exit $LASTEXITCODE)\" }\n");
	} else if (id == QLatin1String("claude")) {
		body = QStringLiteral("irm https://claude.ai/install.ps1 | iex\n");
	} else if (id == QLatin1String("grok") && update) {
		body = QStringLiteral("Update-PdPath\n"
							  "grok update\n"
							  "if ($LASTEXITCODE -ne 0) { throw \"grok update failed (exit $LASTEXITCODE)\" }\n");
	} else if (id == QLatin1String("grok")) {
		body = QStringLiteral("irm https://x.ai/cli/unified/install.ps1 | iex\n");
	} else if (const ReleaseInstall* r = releaseInstall(id)) {
		QStringList dirs;
		for (const auto& d : r->pathDirs)
			dirs << "'" + d + "'";
		body = QStringLiteral("$asset = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64' -and '%1') { '%1' } else { '%2' }\n"
							  "Install-PdRelease -Repo '%3' -Asset $asset -Folder '%4' -PathDirs @(%5)\n")
				   .arg(r->assetArm, r->assetX64, r->repo, r->folder, dirs.join(", "));
	} else if (id == QLatin1String("vscodium")) {
		body = QStringLiteral("$asset = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'VSCodiumUserSetup-arm64-*.exe' } "
							  "else { 'VSCodiumUserSetup-x64-*.exe' }\n"
							  "Install-PdSetup -Repo 'VSCodium/vscodium' -Pattern $asset -Arguments @('/VERYSILENT', "
							  "'/NORESTART', '/SP-', '/MERGETASKS=!runcode')\n");
	} else if (id == QLatin1String("continue")) {
		const QString exe = vscodiumExe();
		if (exe.isEmpty())
			return {};
		// --force: the newest release over an older one
		body = QStringLiteral("& '%1' --install-extension Continue.continue --force\n"
							  "if ($LASTEXITCODE -ne 0) { throw \"codium failed (exit $LASTEXITCODE)\" }\n"
							  "Write-Host 'Reload VSCodium windows that are open (Developer: Reload Window) to use it.'\n")
				   .arg(QString(codiumCli(exe)).replace('\'', QLatin1String("''")));
	} else if (id == QLatin1String("aider")) {
		body = QStringLiteral(R"ps(if (-not (Get-Command uv -ErrorAction SilentlyContinue)) {
	Write-Host 'Installing uv...' -ForegroundColor Cyan
	irm https://astral.sh/uv/install.ps1 | iex
	Update-PdPath
	if (-not (Get-Command uv -ErrorAction SilentlyContinue)) { $env:Path = "$HOME\.local\bin;$env:Path" }
}
uv tool install --force --python python3.12 --with pip aider-chat@latest
if ($LASTEXITCODE -ne 0) { throw "uv failed (exit $LASTEXITCODE)" }
)ps");
	} else {
		return {};
	}
	QString name = id;
	for (const auto& t : tools())
		if (t.id == id)
			name = t.name;
	const QString script =
		QStringLiteral(R"ps(# Generated by Paddock: %2 %1
$ErrorActionPreference = 'Stop'
$Host.UI.RawUI.WindowTitle = '%2 %1'
function Update-PdPath {
	$env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
}
function Add-PdUserPath([string]$Dir) {
	$userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
	if ($null -eq $userPath) { $userPath = '' }
	if (-not (($userPath -split ';') -contains $Dir)) {
		[Environment]::SetEnvironmentVariable('Path', ($userPath.TrimEnd(';') + ';' + $Dir), 'User')
		Write-Host "Added $Dir to your user PATH." -ForegroundColor Cyan
	}
}
# newest stable release of a GitHub project that has the asset; unpacked to %LOCALAPPDATA%\Programs\<Folder>
function Install-PdRelease([string]$Repo, [string]$Asset, [string]$Folder, [string[]]$PathDirs) {
	$ProgressPreference = 'SilentlyContinue'
	$rels = Invoke-RestMethod "https://api.github.com/repos/$Repo/releases?per_page=40" -Headers @{ 'User-Agent' = 'Paddock' }
	$rel = $rels | Where-Object { -not $_.draft -and -not $_.prerelease -and $_.tag_name -match '^(rust-)?v?\d+\.\d+\.\d+$' -and ($_.assets.name -contains $Asset) } | Select-Object -First 1
	if (-not $rel) { throw "No stable release of $Repo offers $Asset" }
	$a = $rel.assets | Where-Object { $_.name -eq $Asset } | Select-Object -First 1
	Write-Host "Downloading $($rel.tag_name) ($([math]::Round($a.size / 1MB)) MB)..." -ForegroundColor Cyan
	$file = Join-Path $env:TEMP $a.name
	Invoke-WebRequest $a.browser_download_url -OutFile $file -UseBasicParsing
	$target = Join-Path $env:LOCALAPPDATA "Programs\$Folder"
	# the old version moves aside in one step: a folder whose files are in use can't be renamed, so a running
	# tool fails here with nothing changed, and a failed unpack puts the old version back
	$old = "$target.old"
	if (Test-Path $old) { Remove-Item $old -Recurse -Force -ErrorAction SilentlyContinue }
	if (Test-Path $target) {
		try { Rename-Item $target $old -ErrorAction Stop } catch { throw "Close $Folder first: it is running ($target is in use). Nothing was changed." }
	}
	try {
		New-Item -ItemType Directory -Force $target | Out-Null
		Write-Host 'Unpacking...' -ForegroundColor Cyan
		if ($file -like '*.zip') {
			Expand-Archive $file -DestinationPath $target -Force
		} else {
			& "$env:SystemRoot\System32\tar.exe" -xzf $file -C $target
			if ($LASTEXITCODE -ne 0) { throw "Unpacking failed (tar exit $LASTEXITCODE)" }
		}
	} catch {
		if (Test-Path $old) {
			Remove-Item $target -Recurse -Force -ErrorAction SilentlyContinue
			Rename-Item $old $target
			Write-Host 'The previous version was put back.' -ForegroundColor Yellow
		}
		throw
	}
	if (Test-Path $old) { Remove-Item $old -Recurse -Force -ErrorAction SilentlyContinue }
	Remove-Item $file
	foreach ($d in $PathDirs) {
		$p = (Get-Item (Join-Path $target $d)).FullName.TrimEnd('\')
		Add-PdUserPath $p
	}
}
# runs the installer of the newest stable release whose asset name is like Pattern
function Install-PdSetup([string]$Repo, [string]$Pattern, [string[]]$Arguments) {
	$ProgressPreference = 'SilentlyContinue'
	$rels = Invoke-RestMethod "https://api.github.com/repos/$Repo/releases?per_page=20" -Headers @{ 'User-Agent' = 'Paddock' }
	$rel = $rels | Where-Object { -not $_.draft -and -not $_.prerelease -and $_.tag_name -match '^v?\d+\.\d+\.\d+$' -and ($_.assets.name -like $Pattern) } | Select-Object -First 1
	if (-not $rel) { throw "No stable release of $Repo offers $Pattern" }
	$a = $rel.assets | Where-Object { $_.name -like $Pattern } | Select-Object -First 1
	Write-Host "Downloading $($rel.tag_name) ($([math]::Round($a.size / 1MB)) MB)..." -ForegroundColor Cyan
	$file = Join-Path $env:TEMP $a.name
	Invoke-WebRequest $a.browser_download_url -OutFile $file -UseBasicParsing
	Write-Host 'Running the installer...' -ForegroundColor Cyan
	$p = Start-Process $file -ArgumentList $Arguments -Wait -PassThru
	Remove-Item $file -ErrorAction SilentlyContinue
	if ($p.ExitCode -ne 0) { throw "The installer stopped with exit code $($p.ExitCode)" }
}
try {
	Write-Host '%2 %1...' -ForegroundColor Cyan
)ps")
			.arg(name, update ? QStringLiteral("Updating") : QStringLiteral("Installing")) +
		body +
		QStringLiteral(R"ps(	Write-Host ''
	Write-Host '%1 is %2. This window closes in a few seconds.' -ForegroundColor Green
	Start-Sleep -Seconds 4
	exit 0
} catch {
	Write-Host ''
	Write-Host "%3 failed: $_" -ForegroundColor Red
	Read-Host 'Press Enter to close'
	exit 1
}
)ps")
			.arg(name, update ? QStringLiteral("updated") : QStringLiteral("installed"),
				 update ? QStringLiteral("Update") : QStringLiteral("Install"));
	return script;
}

bool startInstall(const QString& id, QProcess* proc, QString* error, bool update) {
	auto fail = [error](const QString& e) {
		if (error)
			*error = e;
		return false;
	};
	const QString script = installScript(id, update);
	if (script.isEmpty())
		return fail(update ? QStringLiteral("Paddock can't update this tool.") : QStringLiteral("Paddock can't install this tool."));
	const QString path = launcherDir() + (update ? "/update-" : "/install-") + id + ".ps1";
	QDir().mkpath(launcherDir());
	QString err;
	// UTF-8 with BOM: Windows PowerShell 5.1 reads BOM-less scripts as ANSI
	if (!writeText(path, "\xEF\xBB\xBF" + script.toUtf8(), &err))
		return fail(err);
#ifdef Q_OS_WIN
	proc->setProgram(QStringLiteral("powershell.exe"));
	proc->setArguments({QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
						QStringLiteral("-File"), QDir::toNativeSeparators(path)});
	QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
	env.insert(QStringLiteral("PATH"), freshPath().join(QLatin1Char(';')));
	proc->setProcessEnvironment(env);
	proc->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) {
		a->flags |= 0x00000010; // CREATE_NEW_CONSOLE: a visible window
		// ...that reads the keyboard of that window: with QProcess's pipes as stdin, "Press Enter" never returns
		a->startupInfo->dwFlags &= ~STARTF_USESTDHANDLES;
	});
	proc->start();
	return true;
#else
	return fail(QStringLiteral("Installing is only supported on Windows."));
#endif
}

QStringList versionArgs(const QString& id) {
	return id == QLatin1String("grok") ? QStringList{QStringLiteral("version")} : QStringList{QStringLiteral("--version")};
}

QString parseVersion(const QString& text) {
	static const QRegularExpression re(QStringLiteral("(\\d+)\\.(\\d+)\\.(\\d+)"));
	const auto m = re.match(text);
	return m.hasMatch() ? m.captured(0) : QString();
}

int compareVersions(const QString& a, const QString& b) {
	const QStringList x = a.split(QLatin1Char('.')), y = b.split(QLatin1Char('.'));
	for (qsizetype i = 0; i < std::max(x.size(), y.size()); ++i) {
		const int p = x.value(i).toInt(), q = y.value(i).toInt();
		if (p != q)
			return p < q ? -1 : 1;
	}
	return 0;
}

QString latestVersionUrl(const QString& id) {
	if (id == QLatin1String("claude"))
		return QStringLiteral("https://registry.npmjs.org/-/package/@anthropic-ai/claude-code/dist-tags");
	if (const ReleaseInstall* r = releaseInstall(id))
		return QStringLiteral("https://api.github.com/repos/%1/releases?per_page=40").arg(r->repo);
	if (id == QLatin1String("aider"))
		return QStringLiteral("https://pypi.org/pypi/aider-chat/json");
	if (id == QLatin1String("vscodium"))
		return QStringLiteral("https://api.github.com/repos/VSCodium/vscodium/releases?per_page=20");
	if (id == QLatin1String("continue"))
		return QStringLiteral("https://open-vsx.org/api/-/query?namespaceName=Continue&extensionName=continue&"
							  "includeAllVersions=true&targetPlatform=win32-x64");
	return {};
}

QString parseLatestVersion(const QString& id, const QByteArray& reply) {
	const QJsonDocument doc = QJsonDocument::fromJson(reply);
	if (id == QLatin1String("claude")) {
		// the channel `claude update` follows
		QJsonObject root;
		QString err;
		readJson(claudeSettingsPath(), &root, &err);
		const QString channel = root.value("autoUpdatesChannel").toString() == QLatin1String("stable")
									? QStringLiteral("stable")
									: QStringLiteral("latest");
		return parseVersion(doc.object().value(channel).toString());
	}
	if (const ReleaseInstall* r = releaseInstall(id)) {
		// the same pick as the install script: the newest stable release with the Windows build
		const bool arm = !r->assetArm.isEmpty() && (qEnvironmentVariable("PROCESSOR_ARCHITECTURE") == "ARM64" ||
													qEnvironmentVariable("PROCESSOR_ARCHITEW6432") == "ARM64");
		const QString asset = arm ? r->assetArm : r->assetX64;
		static const QRegularExpression stable(QStringLiteral("^(rust-)?v?\\d+\\.\\d+\\.\\d+$"));
		for (const auto& v : doc.array()) {
			const QJsonObject rel = v.toObject();
			const QString tag = rel.value("tag_name").toString();
			if (rel.value("draft").toBool() || rel.value("prerelease").toBool() || !stable.match(tag).hasMatch())
				continue;
			for (const auto& a : rel.value("assets").toArray())
				if (a.toObject().value("name").toString() == asset)
					return parseVersion(tag);
		}
		return {};
	}
	if (id == QLatin1String("aider"))
		return parseVersion(doc.object().value("info").toObject().value("version").toString());
	if (id == QLatin1String("vscodium")) {
		// the same pick as the install script: the newest stable release with the user installer
		const bool arm = qEnvironmentVariable("PROCESSOR_ARCHITECTURE") == "ARM64";
		static const QRegularExpression stable(QStringLiteral("^v?\\d+\\.\\d+\\.\\d+$"));
		const QString prefix = arm ? QStringLiteral("VSCodiumUserSetup-arm64-") : QStringLiteral("VSCodiumUserSetup-x64-");
		for (const auto& v : doc.array()) {
			const QJsonObject rel = v.toObject();
			const QString tag = rel.value("tag_name").toString();
			if (rel.value("draft").toBool() || rel.value("prerelease").toBool() || !stable.match(tag).hasMatch())
				continue;
			for (const auto& a : rel.value("assets").toArray()) {
				const QString n = a.toObject().value("name").toString();
				if (n.startsWith(prefix) && n.endsWith(QLatin1String(".exe")))
					return parseVersion(tag);
			}
		}
		return {};
	}
	if (id == QLatin1String("continue")) {
		// newest first; codium installs the newest release, not a pre-release
		for (const auto& v : doc.object().value("extensions").toArray())
			if (!v.toObject().value("preRelease").toBool())
				return parseVersion(v.toObject().value("version").toString());
		return {};
	}
	return {};
}

bool isRunning(const QString& exePath) {
#ifdef Q_OS_WIN
	// a running program's exe can't be opened for writing (sharing violation); one that isn't, can
	const HANDLE h = CreateFileW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(exePath).utf16()),
								 GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE)
		return GetLastError() == ERROR_SHARING_VIOLATION;
	CloseHandle(h);
#else
	Q_UNUSED(exePath);
#endif
	return false;
}

bool canUpdate(const QString& id, const QString& exePath, QString* why) {
	auto no = [why](const QString& w) {
		if (why)
			*why = w;
		return false;
	};
	if (exePath.isEmpty())
		return no(QStringLiteral("Not installed."));
	if (id == QLatin1String("claude") || id == QLatin1String("grok"))
		return true; // `claude update` / `grok update` work for every kind of install
	const QString exe = QDir::fromNativeSeparators(QFileInfo(exePath).absoluteFilePath());
	auto under = [&](const QString& dir) {
		return exe.startsWith(QDir::fromNativeSeparators(dir) + QLatin1Char('/'), Qt::CaseInsensitive);
	};
	const QString elsewhere =
		QStringLiteral("Installed outside Paddock (%1), so Paddock doesn't touch it: update it the way it was "
					   "installed (npm, Scoop, winget…).")
			.arg(QDir::toNativeSeparators(exePath));
	if (const ReleaseInstall* r = releaseInstall(id))
		return under(qEnvironmentVariable("LOCALAPPDATA") + "/Programs/" + r->folder) ? true : no(elsewhere);
	if (id == QLatin1String("aider"))
		return under(home() + "/.local/bin") ? true : no(elsewhere);
	if (id == QLatin1String("vscodium"))
		return under(qEnvironmentVariable("LOCALAPPDATA") + "/Programs/VSCodium") ? true : no(elsewhere);
	if (id == QLatin1String("continue"))
		return vscodiumExe().isEmpty() ? no(QStringLiteral("VSCodium was not found.")) : true;
	return no(QStringLiteral("Paddock can't update this tool."));
}

int hasSessions(const QString& id, const QString& dir) {
	if (dir.isEmpty() || !QFileInfo(dir).isDir())
		return 0;
	if (id == QLatin1String("claude")) {
		// Claude Code names a folder's session store after its path, every other character than a letter or
		// digit made "-": D:\Development\app -> D--Development-app
		const QString cfg = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
		const QDir projects((cfg.isEmpty() ? home() + "/.claude" : cfg) + "/projects");
		if (!projects.exists())
			return 0;
		QString key = QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(dir).absoluteFilePath()));
		key.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9]")), QStringLiteral("-"));
		if (key.size() > 200)
			return -1; // long paths get a hash added; don't guess
		for (const QString& d : projects.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
			if (d.compare(key, Qt::CaseInsensitive) == 0)
				return QDir(projects.filePath(d)).entryList({QStringLiteral("*.jsonl")}, QDir::Files).isEmpty() ? 0 : 1;
		return 0;
	}
	if (id == QLatin1String("aider")) {
		const QFileInfo h(QDir(dir).filePath(QStringLiteral(".aider.chat.history.md")));
		return h.exists() && h.size() > 0 ? 1 : 0;
	}
	return -1;
}

QList<PdSession> sessionModes(const QString& id) {
	if (id == QLatin1String("claude") || id == QLatin1String("codex"))
		return {PdSession::New, PdSession::Continue, PdSession::Pick};
	if (id == QLatin1String("grok"))
		return {PdSession::New, PdSession::Continue, PdSession::Pick};
	if (id == QLatin1String("opencode") || id == QLatin1String("aider"))
		return {PdSession::New, PdSession::Continue};
	return {PdSession::New};
}

QString sessionArgs(const QString& id, PdSession mode) {
	if (mode == PdSession::New)
		return {};
	if (id == QLatin1String("claude"))
		return mode == PdSession::Continue ? QStringLiteral("--continue") : QStringLiteral("--resume");
	if (id == QLatin1String("codex"))
		return mode == PdSession::Continue ? QStringLiteral("resume --last") : QStringLiteral("resume");
	if (id == QLatin1String("grok"))
		return mode == PdSession::Continue ? QStringLiteral("--continue") : QStringLiteral("--resume");
	if (id == QLatin1String("opencode") && mode == PdSession::Continue)
		return QStringLiteral("--continue");
	if (id == QLatin1String("aider") && mode == PdSession::Continue)
		return QStringLiteral("--restore-chat-history");
	return {};
}

QString sessionHint(const QString& id) {
	if (id == QLatin1String("opencode"))
		return QStringLiteral("Older sessions: type /sessions inside OpenCode.");
	if (id == QLatin1String("qwen"))
		return QStringLiteral("Earlier sessions: type /resume inside Qwen Code.");
	return {};
}

bool startInTerminal(const QString& id, const PdToolEndpoint& ep, const QString& workDir, QString* error,
					 PdSession session) {
	if (!QFileInfo(workDir).isDir()) {
		if (error)
			*error = QStringLiteral("Folder not found: %1").arg(QDir::toNativeSeparators(workDir));
		return false;
	}
	if (isEditorTool(id))
		return openInVscodium(id, ep, workDir, error);
	if (!writeLauncher(id, ep, error))
		return false;
	const QString launcher = QDir::toNativeSeparators(launcherDir() + "/" + launcherName(id));
#ifdef Q_OS_WIN
	QString title = id;
	for (const auto& t : tools())
		if (t.id == id)
			title = t.name;
	QProcess p;
	p.setProgram(QStringLiteral("cmd.exe"));
	// cmd strips the outer quotes of a /k line that starts with one, keeping the quoted path intact
	const QString extra = sessionArgs(id, session);
	p.setNativeArguments(QStringLiteral("/k \"title %1 (local) & \"%2\"%3\"")
							  .arg(batEscape(title), launcher, extra.isEmpty() ? QString() : " " + extra));
	p.setWorkingDirectory(workDir);
	QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
	env.insert(QStringLiteral("PATH"), freshPath().join(QLatin1Char(';')));
	p.setProcessEnvironment(env);
	p.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) {
		a->flags |= 0x00000010; // CREATE_NEW_CONSOLE: its own window (Windows Terminal if that is the default)
	});
	if (!p.startDetached()) {
		if (error)
			*error = QStringLiteral("Could not open a terminal: %1").arg(p.errorString());
		return false;
	}
	return true;
#else
	if (error)
		*error = QStringLiteral("Starting a terminal is only supported on Windows.");
	return false;
#endif
}

QString launcherDir() {
	return QDir::fromNativeSeparators(home() + "/.paddock/bin");
}

QList<PdToolStatus> detect(const PdToolEndpoint& ep) {
	QList<PdToolStatus> out;
	const QString codium = vscodiumExe();
	for (const auto& d : tools()) {
		PdToolStatus s;
		s.id = d.id;
		s.name = d.name;
		if (isEditorTool(d.id)) {
			s.opensEditor = true;
			s.supportsConfig = d.config;
			s.supportsLauncher = true; // Start opens VSCodium
			if (d.id == QLatin1String("vscodium")) {
				s.exePath = codium;
				s.version = codium.isEmpty() ? QString() : parseVersion(vscodiumVersion(codium));
				s.usage = QStringLiteral("Start opens the project folder in VSCodium");
				s.notes = QStringLiteral("VS Code built from its open-source code, without Microsoft's telemetry; "
										 "extensions come from Open VSX. Pick Continue below for an AI assistant in "
										 "it that uses this PC's models. The Claude Code extension reads "
										 "~/.claude/settings.json: \"Add to config\" on the Claude Code row points it "
										 "here too.");
			} else {
				QString ver;
				s.exePath = continueDir(&ver);
				s.version = ver;
				s.configPath = continueConfigPath();
				const QString text = readAll(s.configPath);
				s.configured = text.contains(kYamlBegin);
				QJsonObject st;
				s.configCurrent = s.configured && continueText(text, ep, &st) ==
													  QString(text).replace(QLatin1String("\r\n"), QLatin1String("\n"));
				s.usage = QStringLiteral("Start opens VSCodium with Continue set up; pick a \"(Paddock)\" model in it");
				s.notes = codium.isEmpty()
							  ? QStringLiteral("An AI chat and agent extension for VSCodium. Install VSCodium first "
											   "(the VSCodium row).")
							  : QStringLiteral("An AI chat and agent extension for VSCodium. Start (or \"Add to "
											   "config\") adds every model on this PC to ~/.continue/config.yaml as "
											   "\"<name> (Paddock)\", for chat, edit and agent mode; Paddock loads "
											   "the one you pick. Autocomplete is left out: it would load a chat "
											   "model on every keystroke. Your own models in the file stay as they "
											   "are.");
			}
			s.installed = !s.exePath.isEmpty();
			out << s;
			continue;
		}
		s.exePath = findExe(d.exe);
		s.installed = !s.exePath.isEmpty();
		s.supportsConfig = d.config;
		s.supportsLauncher = d.launcher;
		s.launcherPath = launcherDir() + "/" + launcherName(d.id);
		s.launcherPresent = QFileInfo::exists(s.launcherPath);
		QString err;
		if (d.id == "claude") {
			s.configPath = claudeSettingsPath();
			QJsonObject root;
			readJson(s.configPath, &root, &err);
			const QJsonObject env = root.value("env").toObject();
			s.configured = loadState("claude").contains("applied") ||
						   env.value("ANTHROPIC_BASE_URL").toString().contains("127.0.0.1");
			s.configCurrent = env.value("ANTHROPIC_BASE_URL").toString() == ep.baseUrl &&
							  env.value("ANTHROPIC_MODEL").toString() == ep.model &&
							  (ep.ctx <= 0 ||
							   env.value("CLAUDE_CODE_MAX_CONTEXT_TOKENS").toString() == QString::number(ep.ctx));
			s.usage = s.launcherPresent ? QStringLiteral("Run claude-local (or %1)").arg(s.launcherPath)
										: QStringLiteral("Write the launcher, then run claude-local");
			s.notes = QStringLiteral("The launcher only affects sessions started with it. Injecting into "
									 "~/.claude/settings.json redirects every Claude Code session, including "
									 "ones you run against Anthropic, until you remove it.");
		} else if (d.id == "opencode") {
			s.configPath = openCodePath();
			QJsonObject root;
			readJson(s.configPath, &root, &err);
			const QJsonObject prov = root.value("provider").toObject().value("paddock").toObject();
			s.configured = !prov.isEmpty();
			s.configCurrent = s.configured &&
							  prov.value("options").toObject().value("baseURL").toString() == ep.baseUrl + "/v1" &&
							  prov.value("models").toObject().contains(ep.model) &&
							  root.value("mcp").toObject().contains(kWebToolsName) == ep.webTools;
			s.usage = QStringLiteral("opencode (model paddock/%1)").arg(ep.model);
			s.notes = QStringLiteral("Adds a \"paddock\" provider and makes it the default model. The "
									 "launcher uses a separate config file via OPENCODE_CONFIG instead.");
		} else if (d.id == "codex") {
			s.configPath = codexPath();
			const QString text = readAll(s.configPath);
			s.configured = text.contains(kBlockBegin);
			s.configCurrent = s.configured && text.contains(tomlString(ep.baseUrl + "/v1")) &&
							  text.contains("model = " + tomlString(ep.model)) &&
							  text.contains("[mcp_servers." + kWebToolsName + "]") == ep.webTools;
			s.usage = QStringLiteral("codex --profile paddock");
			s.notes = QStringLiteral("Adds a managed [profiles.paddock] block; your default profile is unchanged.");
		} else if (d.id == "qwen") {
			s.usage = QStringLiteral("qwen-local");
			s.notes = QStringLiteral("Uses the OpenAI-compatible endpoint via environment variables.");
		} else if (d.id == "grok") {
			s.configPath = grokHome() + "/config.toml";
			s.usage = QStringLiteral("grok-local");
			s.notes = QStringLiteral("The launcher runs Grok Build with its own home folder (%1) whose config.toml "
									 "has the local server as its only model, so your xAI login and sessions in "
									 "~/.grok are not touched. Grok Build updates itself.")
						  .arg(QDir::toNativeSeparators(grokHome()));
		} else if (d.id == "aider") {
			s.usage = QStringLiteral("aider-local");
			s.notes = QStringLiteral("Runs aider with --model openai/%1 against the local endpoint.").arg(ep.model);
		}
		out << s;
	}
	return out;
}

bool applyConfig(const QString& id, const PdToolEndpoint& ep, QString* error) {
	if (ep.model.isEmpty()) {
		*error = QStringLiteral("Set a model alias on the Configure page first.");
		return false;
	}
	if (id == "claude")
		return applyClaude(ep, error);
	if (id == "opencode")
		return applyOpenCode(ep, error);
	if (id == "codex")
		return applyCodex(ep, error);
	if (id == "continue")
		return applyContinue(ep, error);
	*error = QStringLiteral("No config integration for %1; use the launcher script.").arg(id);
	return false;
}

bool removeConfig(const QString& id, QString* error) {
	if (id == "claude")
		return removeClaude(error);
	if (id == "opencode")
		return removeOpenCode(error);
	if (id == "codex")
		return removeCodex(error);
	if (id == "continue")
		return removeContinue(error);
	return true;
}

bool writeLauncher(const QString& id, const PdToolEndpoint& ep, QString* error) {
	if (ep.model.isEmpty()) {
		*error = QStringLiteral("Set a model alias on the Configure page first.");
		return false;
	}
	if (isEditorTool(id))
		return id == QLatin1String("continue") ? applyContinue(ep, error) : true; // no script: Start opens VSCodium
	const QString dir = launcherDir();
	QDir().mkpath(dir);
	if (id == "claude" && ep.webTools) {
		const QJsonObject server{{"type", "stdio"},
								 {"command", webToolsExe()},
								 {"args", QJsonArray{QString::fromLatin1(PdWebTools::kMcpFlag)}}};
		const QJsonObject cfg{{"mcpServers", QJsonObject{{kWebToolsName, server}}}};
		if (!writeText(claudeMcpPath(), QJsonDocument(cfg).toJson(), error))
			return false;
	} else if (id == "claude") {
		QFile::remove(claudeMcpPath());
	}
	if (id == "opencode") {
		QJsonObject cfg{{"$schema", "https://opencode.ai/config.json"},
						{"provider", QJsonObject{{"paddock", openCodeProvider(ep)}}},
						{"model", "paddock/" + ep.model}};
		setOpenCodeMcp(cfg, ep.webTools);
		if (!writeText(dir + "/opencode-paddock.json", QJsonDocument(cfg).toJson(), error))
			return false;
	}
	if (id == "codex" && !readAll(codexPath()).contains(kBlockBegin) && !applyCodex(ep, error))
		return false;
	if (id == "grok") {
		QDir().mkpath(grokHome());
		if (!writeText(grokHome() + "/config.toml", grokConfig(ep).toUtf8(), error))
			return false;
	}
	return writeText(dir + "/" + launcherName(id), launcherBody(id, ep).toUtf8(), error);
}

bool removeLauncher(const QString& id, QString* error) {
	const QString p = launcherDir() + "/" + launcherName(id);
	if (QFileInfo::exists(p) && !QFile::remove(p)) {
		*error = QStringLiteral("Could not delete %1").arg(p);
		return false;
	}
	if (id == "opencode")
		QFile::remove(launcherDir() + "/opencode-paddock.json");
	if (id == "claude")
		QFile::remove(claudeMcpPath());
	if (id == "grok")
		QFile::remove(grokHome() + "/config.toml"); // its sessions stay
	return true;
}

#ifdef Q_OS_WIN
namespace {
QString readUserPath(DWORD* type) {
	HKEY key;
	if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_READ, &key) != ERROR_SUCCESS)
		return {};
	DWORD size = 0;
	*type = REG_EXPAND_SZ;
	QString out;
	if (RegQueryValueExW(key, L"Path", nullptr, type, nullptr, &size) == ERROR_SUCCESS && size > 0) {
		std::wstring buf(size / sizeof(wchar_t) + 1, L'\0');
		if (RegQueryValueExW(key, L"Path", nullptr, type, reinterpret_cast<LPBYTE>(buf.data()), &size) ==
			ERROR_SUCCESS)
			out = QString::fromWCharArray(buf.c_str());
	}
	RegCloseKey(key);
	return out;
}
} // namespace
#endif

bool launcherDirOnPath() {
	const QString dir = QDir::toNativeSeparators(launcherDir()).toLower();
	for (const auto& p : qEnvironmentVariable("PATH").split(';'))
		if (QDir::toNativeSeparators(p).toLower().trimmed() == dir)
			return true;
#ifdef Q_OS_WIN
	DWORD type = 0;
	for (const auto& p : readUserPath(&type).split(';'))
		if (QDir::toNativeSeparators(p).toLower().trimmed() == dir)
			return true;
#endif
	return false;
}

bool addLauncherDirToPath(QString* error) {
#ifdef Q_OS_WIN
	if (launcherDirOnPath())
		return true;
	DWORD type = REG_EXPAND_SZ;
	QString cur = readUserPath(&type);
	if (type != REG_SZ && type != REG_EXPAND_SZ)
		type = REG_EXPAND_SZ;
	if (!cur.isEmpty() && !cur.endsWith(';'))
		cur += ';';
	cur += QDir::toNativeSeparators(launcherDir());
	HKEY key;
	if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
		*error = QStringLiteral("Could not open HKCU\\Environment");
		return false;
	}
	const std::wstring w = cur.toStdWString();
	const LONG rc = RegSetValueExW(key, L"Path", 0, type, reinterpret_cast<const BYTE*>(w.c_str()),
								   DWORD((w.size() + 1) * sizeof(wchar_t)));
	RegCloseKey(key);
	if (rc != ERROR_SUCCESS) {
		*error = QStringLiteral("Could not update the user PATH (error %1)").arg(rc);
		return false;
	}
	DWORD_PTR res = 0;
	SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Environment"),
						SMTO_ABORTIFHUNG, 3000, &res);
	return true;
#else
	*error = QStringLiteral("Only supported on Windows");
	return false;
#endif
}

} // namespace PdCodingTools
