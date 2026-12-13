#include "core/PdMakers.h"

#include <QRegularExpression>
#include <QStringList>

#include <array>

namespace {

struct Rule {
	const char* needles; // '|'-separated, matched in the lower-case name or architecture
	const char* org;
	const char* name;
};

// More specific names first: "codellama" before "llama", "gpt-oss" before anything with "gpt".
constexpr std::array kRules{
	Rule{"gpt-oss|gptoss|gpt_oss", "openai", "OpenAI"},
	Rule{"qwen|qwq", "Qwen", "Qwen"},
	Rule{"gemma|recurrentgemma", "google", "Google"},
	Rule{"mistral|ministral|devstral|magistral|mixtral|codestral|voxtral|pixtral", "mistralai", "Mistral AI"},
	Rule{"deepseek", "deepseek-ai", "DeepSeek"},
	Rule{"phi-|phi2|phi3|phi4|phimoe", "microsoft", "Microsoft"},
	Rule{"glm", "zai-org", "Z.ai"},
	Rule{"kimi", "moonshotai", "Moonshot AI"},
	Rule{"granite", "ibm-granite", "IBM"},
	Rule{"olmo", "allenai", "Ai2"},
	Rule{"nemotron", "nvidia", "NVIDIA"},
	Rule{"smollm", "HuggingFaceTB", "Hugging Face"},
	Rule{"minimax", "MiniMaxAI", "MiniMax"},
	Rule{"command-r|command-a|c4ai|aya-|cohere", "CohereLabs", "Cohere"},
	Rule{"hunyuan", "tencent", "Tencent"},
	Rule{"ernie", "baidu", "Baidu"},
	Rule{"falcon", "tiiuae", "TII"},
	Rule{"internlm|intern-s1|internvl", "internlm", "InternLM"},
	Rule{"exaone", "LGAI-EXAONE", "LG AI Research"},
	Rule{"seed-oss|seed-coder", "ByteDance-Seed", "ByteDance"},
	Rule{"grok", "xai-org", "xAI"},
	Rule{"lfm2|lfm-", "LiquidAI", "Liquid AI"},
	Rule{"apertus", "swiss-ai", "Swiss AI"},
	Rule{"ornith", "ornith-ai", "Ornith"},
	Rule{"llama", "meta-llama", "Meta"},
};

// people who publish GGUF conversions of other makers' models
bool isQuantizer(const QString& author) {
	static const QStringList k{"unsloth",		"bartowski",	 "lmstudio-community", "ggml-org", "mradermacher",
							   "thebloke",		"quantfactory",	 "second-state",	   "noctrex",  "gaianet",
							   "nousresearch",	"ubergarm",		 "devquasar",		   "tensorblock"};
	return k.contains(author.toLower());
}

PdMaker match(const QString& text) {
	const QString t = text.toLower();
	for (const auto& r : kRules)
		for (const auto& n : QString::fromLatin1(r.needles).split('|'))
			if (t.contains(n))
				return {QString::fromLatin1(r.org), QString::fromLatin1(r.name)};
	return {};
}

} // namespace

namespace PdMakers {

PdMaker forModel(const QString& name, const QString& arch, const QString& baseOrg) {
	if (!baseOrg.isEmpty()) {
		// the GGUF names the maker ("Qwen", "Openai"): our spelling and display name when we know it
		for (const auto& r : kRules)
			if (baseOrg.compare(QLatin1String(r.org), Qt::CaseInsensitive) == 0 ||
				baseOrg.compare(QLatin1String(r.name), Qt::CaseInsensitive) == 0)
				return {QString::fromLatin1(r.org), QString::fromLatin1(r.name)};
		if (!isQuantizer(baseOrg))
			return {baseOrg, baseOrg};
	}
	PdMaker m = match(name);
	if (!m.known())
		m = match(arch);
	if (m.name.isEmpty())
		m.name = name.section(QRegularExpression(QStringLiteral("[-_ ]")), 0, 0);
	return m;
}

PdMaker forRepo(const QString& repoId) {
	const QString author = repoId.section('/', 0, 0);
	const QString name = repoId.section('/', 1);
	PdMaker m = match(name);
	if (m.known())
		return m;
	if (!author.isEmpty() && !isQuantizer(author))
		return {author, author};
	return {{}, name.section(QRegularExpression(QStringLiteral("[-_ ]")), 0, 0)};
}

QString sizeFromName(const QString& name) {
	// "35B-A3B", "30b-a3b", "235B-A22B", "8x7B"; the total and the active part
	static const QRegularExpression moe(QStringLiteral(R"((?<![\d.])(\d+(?:\.\d+)?)[bB][-_][aA](\d+(?:\.\d+)?)[bB](?![a-zA-Z]))"));
	static const QRegularExpression dense(QStringLiteral(R"((?<![\d.a-zA-Z])(\d+(?:\.\d+)?)[bBmM](?![a-zA-Z]))"));
	if (const auto x = moe.match(name); x.hasMatch())
		return QStringLiteral("%1B · %2B active").arg(x.captured(1), x.captured(2));
	if (const auto x = dense.match(name); x.hasMatch()) {
		const QString unit = name.at(x.capturedEnd(1)).toLower() == 'm' ? QStringLiteral("M") : QStringLiteral("B");
		return x.captured(1) + unit;
	}
	return {};
}

} // namespace PdMakers
