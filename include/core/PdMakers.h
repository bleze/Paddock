#pragma once

#include <QString>

// Who made a model (not who quantized it): the Hugging Face organisation whose avatar is its icon.
struct PdMaker {
	QString org;  // Hugging Face organisation, e.g. "Qwen"; empty = unknown
	QString name; // shown to people, e.g. "Qwen", "OpenAI"; never empty when the model has a name

	[[nodiscard]] bool known() const { return !org.isEmpty(); }
};

namespace PdMakers {

// From a model name ("Qwen4-35B-A3B", "gpt-oss-20b"), its architecture, and the base model's
// organisation when the GGUF records one (general.base_model.0.*).
[[nodiscard]] PdMaker forModel(const QString& name, const QString& arch = {}, const QString& baseOrg = {});
// From a Hugging Face repository id ("unsloth/Qwen3-8B-GGUF"): the name decides; when it says nothing
// and the author is not a known quantizer, the author made it.
[[nodiscard]] PdMaker forRepo(const QString& repoId);
// "35B-A3B" in a name → "35B · 3B active"; "20b" → "20B"; empty when the name has no size
[[nodiscard]] QString sizeFromName(const QString& name);

} // namespace PdMakers
