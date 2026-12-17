#include "core/PdLaunchConfig.h"

#include "core/PdHardware.h"
#include "core/PdWebTools.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QProcess>
#include <QRegularExpression>

QList<int> PdLaunchConfig::gpuList() const {
	QList<int> out;
	for (const auto& p : gpus.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
		bool ok = false;
		const int i = p.trimmed().toInt(&ok);
		if (ok && i >= 0 && !out.contains(i))
			out << i;
	}
	std::sort(out.begin(), out.end());
	return out;
}

QList<double> PdLaunchConfig::tensorSplitList() const {
	QList<double> out;
	for (const auto& p : tensorSplit.split(QRegularExpression(QStringLiteral("[,/\\s]+")), Qt::SkipEmptyParts))
		out << std::max(0.0, p.toDouble());
	return out;
}

QStringList PdLaunchConfig::buildArgs() const {
	QStringList a;
	a << "-m" << QDir::toNativeSeparators(modelPath);
	for (const auto& f : pleFiles)
		a << "--ple" << QDir::toNativeSeparators(f);
	if (!mmprojPath.isEmpty())
		a << "--mmproj" << QDir::toNativeSeparators(mmprojPath);
	if (!mmprojPath.isEmpty() && visionHighDetail)
		a << "--image-min-tokens" << QString::number(kVisionHdMinTokens) << "--image-max-tokens"
		  << QString::number(kVisionHdMaxTokens);
	// llama.cpp's -fit refuses to place anything once a tensor override is set ("tensor_buft_overrides
	// already set by user, abort"), so the table can only be pinned with explicit placement
	if (lookupOnCpu && !autoFit)
		a << "-ot" << "per_layer_token_embd=CPU";
	if (!alias.isEmpty())
		a << "--alias" << alias;

	if (jinja)
		a << "--jinja";
	if (webAccess)
		a << "--mcp-servers-config" << QDir::toNativeSeparators(PdWebTools::configPath());
	if (!flashAttn.isEmpty())
		a << "-fa" << flashAttn;
	a << "-c" << QString::number(ctx);
	if (cacheK != "f16")
		a << "-ctk" << cacheK;
	if (cacheV != "f16")
		a << "-ctv" << cacheV;
	if (parallel > 0)
		a << "-np" << QString::number(parallel);
	if (batch > 0)
		a << "-b" << QString::number(batch);
	if (ubatch > 0)
		a << "-ub" << QString::number(ubatch);

	if (const QList<int> use = gpuList(); !use.isEmpty()) {
		QStringList names;
		for (int i : use)
			names << PdHardware::llamaDeviceName(i);
		a << "-dev" << names.join(',');
	}
	if (autoFit) {
		a << "-fit" << "on";
		if (fitTargetMiB != 1024)
			a << "-fitt" << QString::number(fitTargetMiB);
	} else {
		a << "-fit" << "off";
		a << "-ngl" << (ngl < 0 ? QStringLiteral("all") : QString::number(ngl));
		if (nCpuMoe > 0)
			a << "--n-cpu-moe" << QString::number(nCpuMoe);
		if (moeCacheMiB > 0)
			a << "--moe-cache-mib" << QString::number(moeCacheMiB);
		if (!tensorSplit.trimmed().isEmpty())
			a << "-ts" << tensorSplit.trimmed();
	}

	if (threads > 0)
		a << "-t" << QString::number(threads);
	if (threadsBatch > 0)
		a << "-tb" << QString::number(threadsBatch);

	if (!repack)
		a << "--no-repack";
	if (cacheRamMiB != -2)
		a << "-cram" << QString::number(cacheRamMiB);
	if (cacheRamMiB == 0)
		a << "--no-cache-idle-slots"; // needs the prompt cache; llama-server warns otherwise
	if (!loadMode.isEmpty() && loadMode != "auto")
		a << "--load-mode" << loadMode;

	if (!reasoningPreserve)
		a << "--no-reasoning-preserve";
	if (!reasoningEffort.isEmpty() && reasoningEffort != "default")
		a << "--reasoning-effort" << reasoningEffort;
	if (setSampling) {
		a << "--temp" << QString::number(temp, 'g', 4);
		a << "--top-p" << QString::number(topP, 'g', 4);
		a << "--top-k" << QString::number(topK);
		a << "--min-p" << QString::number(minP, 'g', 4);
	}

	if (!specType.isEmpty() && specType != "none") {
		a << "--spec-type" << specType;
		a << "--spec-draft-n-max" << QString::number(specNMax);
		if (!draftModel.isEmpty())
			a << "-md" << QDir::toNativeSeparators(draftModel);
	}

	a << "--host" << host << "--port" << QString::number(port);
	if (!apiKey.isEmpty())
		a << "--api-key" << apiKey;
	if (!extraArgs.trimmed().isEmpty())
		a << QProcess::splitCommand(extraArgs);
	return a;
}

QStringList PdLaunchConfig::presetLines(const QStringList& args) {
	// "-1" and "-0.5" are values, not options
	static const QRegularExpression number(QStringLiteral(R"(^-\d)"));
	static const QStringList routerOwned = {QStringLiteral("host"), QStringLiteral("port"), QStringLiteral("api-key"),
											QStringLiteral("alias"), QStringLiteral("a")};
	QList<QPair<QString, QString>> kv;
	for (qsizetype i = 0; i < args.size(); ++i) {
		const QString& a = args[i];
		if (!a.startsWith('-') || number.match(a).hasMatch())
			continue; // a stray value
		QString key = a.mid(a.startsWith(QLatin1String("--")) ? 2 : 1);
		QString value = QStringLiteral("true");
		if (const qsizetype eq = key.indexOf('='); eq > 0) {
			value = key.mid(eq + 1);
			key = key.left(eq);
		} else if (i + 1 < args.size() && (!args[i + 1].startsWith('-') || number.match(args[i + 1]).hasMatch())) {
			value = args[++i];
		}
		if (key == QLatin1String("m"))
			key = QStringLiteral("model");
		if (routerOwned.contains(key))
			continue;
		bool merged = false;
		for (auto& e : kv)
			if (e.first == key) { // --ple a --ple b: one comma-separated list
				e.second += ',' + value;
				merged = true;
			}
		if (!merged)
			kv.append({key, value});
	}
	QStringList out;
	for (const auto& e : kv)
		out << e.first + QStringLiteral(" = ") + e.second;
	return out;
}

QString PdLaunchConfig::corsOrigins() const {
	const QStringList a = QProcess::splitCommand(extraArgs);
	const QString opt = QStringLiteral("--cors-origins");
	for (qsizetype i = 0; i < a.size(); ++i) {
		if (a[i] == opt)
			return a.value(i + 1).trimmed();
		if (a[i].startsWith(opt + '='))
			return a[i].mid(opt.size() + 1).trimmed();
	}
	return {};
}

QString PdLaunchConfig::presetSection(const QString& name) const {
	return QStringLiteral("[%1]\n%2\n").arg(name, presetLines(buildArgs()).join('\n'));
}

QString PdLaunchConfig::baseUrl() const {
	const QString h = (host == "0.0.0.0" || host.isEmpty()) ? QStringLiteral("127.0.0.1") : host;
	return QStringLiteral("http://%1:%2").arg(h).arg(port);
}

QJsonObject PdLaunchConfig::toJson() const {
	QJsonObject o;
	o["modelPath"] = modelPath;
	o["pleFiles"] = QJsonArray::fromStringList(pleFiles);
	o["lookupOnCpu"] = lookupOnCpu;
	o["mmprojPath"] = mmprojPath;
	o["visionHighDetail"] = visionHighDetail;
	o["ctx"] = ctx;
	o["cacheK"] = cacheK;
	o["cacheV"] = cacheV;
	o["parallel"] = parallel;
	o["flashAttn"] = flashAttn;
	o["batch"] = batch;
	o["ubatch"] = ubatch;
	o["autoFit"] = autoFit;
	o["fitTargetMiB"] = fitTargetMiB;
	o["ngl"] = ngl;
	o["nCpuMoe"] = nCpuMoe;
	o["moeCacheMiB"] = moeCacheMiB;
	o["profile"] = profile;
	o["gpus"] = gpus;
	o["tensorSplit"] = tensorSplit;
	o["threads"] = threads;
	o["threadsBatch"] = threadsBatch;
	o["repack"] = repack;
	o["cacheRamMiB"] = cacheRamMiB;
	o["loadMode"] = loadMode;
	o["jinja"] = jinja;
	o["webAccess"] = webAccess;
	o["reasoningEffort"] = reasoningEffort;
	o["reasoningPreserve"] = reasoningPreserve;
	o["setSampling"] = setSampling;
	o["temp"] = temp;
	o["topP"] = topP;
	o["topK"] = topK;
	o["minP"] = minP;
	o["specType"] = specType;
	o["specNMax"] = specNMax;
	o["draftModel"] = draftModel;
	o["host"] = host;
	o["port"] = port;
	o["apiKey"] = apiKey;
	o["alias"] = alias;
	o["extraArgs"] = extraArgs;
	return o;
}

PdLaunchConfig PdLaunchConfig::fromJson(const QJsonObject& o) {
	PdLaunchConfig c;
	auto str = [&](const char* k, QString& v) {
		if (o.contains(k))
			v = o.value(k).toString();
	};
	auto num = [&](const char* k, int& v) {
		if (o.contains(k))
			v = o.value(k).toInt();
	};
	auto dbl = [&](const char* k, double& v) {
		if (o.contains(k))
			v = o.value(k).toDouble();
	};
	auto flag = [&](const char* k, bool& v) {
		if (o.contains(k))
			v = o.value(k).toBool();
	};
	str("modelPath", c.modelPath);
	if (o.contains("pleFiles")) {
		c.pleFiles.clear();
		for (const auto& v : o.value("pleFiles").toArray())
			c.pleFiles.append(v.toString());
	}
	flag("lookupOnCpu", c.lookupOnCpu);
	str("mmprojPath", c.mmprojPath);
	flag("visionHighDetail", c.visionHighDetail);
	num("ctx", c.ctx);
	str("cacheK", c.cacheK);
	str("cacheV", c.cacheV);
	num("parallel", c.parallel);
	str("flashAttn", c.flashAttn);
	num("batch", c.batch);
	num("ubatch", c.ubatch);
	flag("autoFit", c.autoFit);
	num("fitTargetMiB", c.fitTargetMiB);
	num("ngl", c.ngl);
	num("nCpuMoe", c.nCpuMoe);
	num("moeCacheMiB", c.moeCacheMiB);
	str("profile", c.profile);
	str("gpus", c.gpus);
	str("tensorSplit", c.tensorSplit);
	num("threads", c.threads);
	num("threadsBatch", c.threadsBatch);
	flag("repack", c.repack);
	num("cacheRamMiB", c.cacheRamMiB);
	str("loadMode", c.loadMode);
	flag("jinja", c.jinja);
	flag("webAccess", c.webAccess);
	str("reasoningEffort", c.reasoningEffort);
	flag("reasoningPreserve", c.reasoningPreserve);
	flag("setSampling", c.setSampling);
	dbl("temp", c.temp);
	dbl("topP", c.topP);
	num("topK", c.topK);
	dbl("minP", c.minP);
	str("specType", c.specType);
	num("specNMax", c.specNMax);
	str("draftModel", c.draftModel);
	str("host", c.host);
	num("port", c.port);
	str("apiKey", c.apiKey);
	str("alias", c.alias);
	str("extraArgs", c.extraArgs);
	return c;
}

namespace {

bool isFlag(const QString& s) {
	return s.startsWith('-') && s.size() > 1 && !s.at(1).isDigit();
}

QString psQuote(const QString& s) {
	static const QString special = QStringLiteral(" \t\"'`$&|;<>(){}@#,");
	bool needs = s.isEmpty();
	for (QChar c : s)
		if (special.contains(c))
			needs = true;
	if (!needs)
		return s;
	QString e = s;
	e.replace('`', "``").replace('"', "`\"").replace('$', "`$");
	return '"' + e + '"';
}

QString cmdQuote(const QString& s) {
	static const QString special = QStringLiteral(" \t&|<>^(),;=");
	QString e = s;
	e.replace('%', "%%");
	bool needs = e.isEmpty();
	for (QChar c : e)
		if (special.contains(c))
			needs = true;
	return needs ? '"' + e + '"' : e;
}

// group "-flag value" pairs so each option lands on its own line
QList<QStringList> groupArgs(const QStringList& args) {
	QList<QStringList> lines;
	for (int i = 0; i < args.size(); ++i) {
		QStringList line{args[i]};
		while (i + 1 < args.size() && !isFlag(args[i + 1]))
			line << args[++i];
		lines << line;
	}
	return lines;
}

} // namespace

namespace PdCommandLine {

QString powershell(const QString& exe, const QStringList& args, bool hideSecrets) {
	QStringList out;
	// -dev and -ts number the GPUs as nvidia-smi does only in PCI bus order (Paddock sets this for its own launches)
	const QString order = args.contains(QStringLiteral("-dev")) || args.contains(QStringLiteral("-ts"))
							  ? QStringLiteral("$env:CUDA_DEVICE_ORDER = 'PCI_BUS_ID'\n")
							  : QString();
	out << order + "& " + psQuote(QDir::toNativeSeparators(exe));
	const auto lines = groupArgs(args);
	for (const auto& line : lines) {
		QStringList parts;
		for (int i = 0; i < line.size(); ++i) {
			const bool secret = hideSecrets && i > 0 && line[0] == "--api-key";
			parts << (secret ? QStringLiteral("\"sk-…\"") : psQuote(line[i]));
		}
		out << "  " + parts.join(' ');
	}
	return out.join(" `\n");
}

QString batchFile(const QString& exe, const QStringList& args, const QString& title) {
	QString s;
	s += "@echo off\r\n";
	s += "rem Generated by Paddock\r\n";
	s += "title " + QString(title).replace('%', "%%").remove(QRegularExpression("[&|<>^]")) + "\r\n";
	s += "cd /d " + cmdQuote(QDir::toNativeSeparators(QFileInfo(exe).absolutePath())) + "\r\n";
	s += "set CUDA_DEVICE_ORDER=PCI_BUS_ID\r\n"; // GPUs numbered as nvidia-smi and Paddock number them
	s += cmdQuote(QDir::toNativeSeparators(exe));
	for (const auto& line : groupArgs(args)) {
		QStringList parts;
		for (const auto& a : line)
			parts << cmdQuote(a);
		s += " ^\r\n  " + parts.join(' ');
	}
	s += "\r\necho.\r\necho llama-server exited with code %ERRORLEVEL%\r\npause\r\n";
	return s;
}

} // namespace PdCommandLine
