#include "core/PdDiagnostics.h"

#include "core/PdFormat.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>

using PdFormat::bytes;
using PdFormat::GiB;

namespace PdDiagnostics {

QList<PdWindowsEvent> recentEvents(const QDateTime& from, const QDateTime& to) {
	QList<PdWindowsEvent> out;
	const QString start = from.addSecs(-30).toString(Qt::ISODate);
	const QString end = to.addSecs(60).toString(Qt::ISODate);
	const QString script =
		QStringLiteral("$ErrorActionPreference='SilentlyContinue';"
					   "$s=[datetime]'%1';$e=[datetime]'%2';"
					   "$a=@(Get-WinEvent -FilterHashtable @{LogName='System';StartTime=$s;EndTime=$e} | "
					   "Where-Object { ($_.Id -eq 2004) -or ($_.ProviderName -match 'nvlddmkm|Display') } );"
					   "$b=@(Get-WinEvent -FilterHashtable @{LogName='Application';StartTime=$s;EndTime=$e;"
					   "Id=1000,1001,1026} | Where-Object { $_.Message -match 'llama' });"
					   "@($a+$b) | Select-Object -First 40 @{n='t';e={$_.TimeCreated.ToString('o')}},"
					   "@{n='src';e={$_.ProviderName}},Id,@{n='msg';e={($_.Message -split \"`n\")[0..6] -join ' '}} "
					   "| ConvertTo-Json -Compress")
			.arg(start, end);
	QProcess ps;
	ps.start(QStringLiteral("powershell.exe"),
			 {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"), QStringLiteral("-Command"), script});
	if (!ps.waitForFinished(30000)) {
		ps.kill();
		return out;
	}
	const auto doc = QJsonDocument::fromJson(ps.readAllStandardOutput());
	QJsonArray arr = doc.isArray() ? doc.array() : QJsonArray();
	if (doc.isObject())
		arr.append(doc.object());
	for (const auto& v : arr) {
		const auto o = v.toObject();
		PdWindowsEvent e;
		e.time = QDateTime::fromString(o.value("t").toString(), Qt::ISODateWithMs);
		e.source = o.value("src").toString();
		e.id = o.value("Id").toInt();
		e.message = o.value("msg").toString().simplified().left(400);
		out << e;
	}
	return out;
}

QString describeExitCode(int code) {
	const quint32 u = quint32(code);
	switch (u) {
	case 0:
		return QStringLiteral("normal exit");
	case 1:
		return QStringLiteral("error exit (1)");
	case 0xC0000005:
		return QStringLiteral("access violation (0xC0000005)");
	case 0xC0000017:
		return QStringLiteral("out of memory (0xC0000017)");
	case 0xC00000FD:
		return QStringLiteral("stack overflow (0xC00000FD)");
	case 0xC0000409:
		return QStringLiteral("fail-fast / abort (0xC0000409)");
	case 0xC0000135:
		return QStringLiteral("a required DLL was not found (0xC0000135)");
	case 0xC0000139:
		return QStringLiteral("DLL entry point not found (0xC0000139)");
	case 0xC000001D:
		return QStringLiteral("illegal instruction (0xC000001D)");
	case 0xC0000142:
		return QStringLiteral("DLL initialization failed (0xC0000142)");
	case 0x40010004:
	case 0xC000013A:
		return QStringLiteral("terminated");
	case 3:
		return QStringLiteral("abort() (3)");
	default:
		return QStringLiteral("exit code %1 (0x%2)").arg(code).arg(u, 8, 16, QChar('0'));
	}
}

namespace {

struct Pattern {
	const char* regex;
	const char* title;
	const char* explanation;
	QStringList fixes;
};

const QList<Pattern>& patterns() {
	static const QList<Pattern> p = {
		{"CUDA error: out of memory|cudaMalloc failed|failed to allocate CUDA[0-9]* buffer|"
		 "ggml_backend_cuda_buffer_type_alloc_buffer: allocating .* failed|"
		 "ErrorOutOfDeviceMemory|Device memory allocation of size",
		 "The GPU ran out of VRAM",
		 "llama.cpp asked the GPU for more memory than was free. Other programs (browser, games, the desktop) "
		 "use VRAM too, and the amount they use changes over time.",
		 {"Raise the fit margin (-fitt) to 2048–3072 MiB", "Lower the context size or use q8_0/q4_0 KV cache",
		  "Close GPU-heavy programs before starting", "NVIDIA: set 'CUDA - Sysmem Fallback Policy' to 'Prefer No "
													   "Sysmem Fallback' so this fails cleanly"}},
		{"failed to allocate .*buffer of size|std::bad_alloc|unable to allocate|ggml_aligned_malloc: insufficient "
		 "memory|VirtualAlloc|failed to mmap",
		 "System memory ran out",
		 "A CPU-side allocation failed. On Windows this means the commit limit (RAM + page file) was reached.",
		 {"Turn on a page file (system managed) and reboot", "Turn off weight repacking (--no-repack)",
		  "Lower the prompt cache (-cram 2048 or 0)", "Use a smaller lookup table or quant"}},
		{"GGUF split .* not found|split .* not found|invalid split file|tensor .* not found|missing tensor",
		 "Model files are incomplete",
		 "A shard of the model is missing or does not match the first file.",
		 {"Download the missing shard(s)", "Use --ple with a matching table file (Unsloth engram)",
		  "Re-download if a file is truncated"}},
		{"unknown model architecture|unknown architecture|unsupported model",
		 "This llama.cpp build does not know the model",
		 "The model uses an architecture newer than this llama.cpp build.",
		 {"Update llama.cpp (Settings → Updates)"}},
		{"couldn't bind|address already in use|bind failed|Only one usage of each socket address",
		 "The port is already in use",
		 "Another program (often an earlier llama-server) is listening on the same port.",
		 {"Stop the other server or pick another port"}},
		{"GGML_ASSERT|GGML_ABORT|assertion failed",
		 "llama.cpp hit an internal assertion",
		 "An internal check failed. This is usually a bug or an unsupported combination of options.",
		 {"Try without speculative decoding", "Try -fa auto, or a different KV cache type",
		  "Update llama.cpp; report the assert line upstream if it persists"}},
		{"error: invalid argument|unknown argument|error while handling argument",
		 "llama-server rejected an argument",
		 "An option is misspelled or not supported by this build.",
		 {"Check 'Extra arguments' on the Configure page", "Update llama.cpp if the flag is new"}},
		{"failed to load model|error loading model|llama_model_load: error",
		 "The model failed to load",
		 "llama.cpp could not read the model. Look at the lines just before this one for the reason.",
		 {"Verify the files are complete", "Update llama.cpp if the model is new"}},
		{"CUDA error|cudaError|CUBLAS_STATUS|unspecified launch failure|an illegal memory access",
		 "A CUDA error occurred",
		 "The GPU reported an error during computation. Together with a driver reset event this points at the "
		 "driver or an overloaded/unstable GPU.",
		 {"Update the NVIDIA driver", "Lower the GPU load (smaller context or batch)",
		  "Check GPU temperature and any overclock"}},
		{"ErrorDeviceLost|vk::DeviceLostError|vk::SystemError|vk::Queue::submit",
		 "The graphics driver stopped the model",
		 "The GPU reported an error through Vulkan. Usually the driver was reset, or the card is overloaded.",
		 {"Update the graphics driver", "Lower the GPU load (smaller context or batch)",
		  "Check GPU temperature and any overclock"}},
	};
	return p;
}

} // namespace

PdDiagnosis analyze(int exitCode, const QStringList& log, const PdRunStats& stats,
					const QList<PdWindowsEvent>& events) {
	PdDiagnosis d;
	const QString codeText = describeExitCode(exitCode);
	const qint64 runSecs = stats.started.isValid() ? stats.started.secsTo(stats.ended) : 0;

	if (stats.watchdogStopped) {
		d.title = QStringLiteral("Stopped by Paddock's watchdog");
		d.explanation = stats.watchdogReason;
		d.fixes = {QStringLiteral("Enable a page file"), QStringLiteral("Turn off weight repacking"),
				   QStringLiteral("Lower the prompt cache (-cram)"), QStringLiteral("Use a smaller context or quant")};
		d.confident = true;
	}

	// newest matching log line wins: scan backwards
	if (d.title.isEmpty()) {
		for (int i = int(log.size()) - 1; i >= 0 && d.title.isEmpty(); --i) {
			for (const auto& p : patterns()) {
				if (QRegularExpression(QString::fromLatin1(p.regex), QRegularExpression::CaseInsensitiveOption)
						.match(log[i])
						.hasMatch()) {
					d.title = QString::fromLatin1(p.title);
					d.explanation = QString::fromLatin1(p.explanation);
					d.fixes = p.fixes;
					for (int j = std::max(0, i - 3); j <= i; ++j)
						d.evidence << log[j].trimmed();
					d.confident = true;
					break;
				}
			}
		}
	}

	// Windows events
	bool lowMemEvent = false, tdr = false;
	for (const auto& e : events) {
		if (e.id == 2004) {
			lowMemEvent = true;
			d.evidence << QStringLiteral("Windows %1: low virtual memory — %2")
							  .arg(e.time.toString("HH:mm:ss"), e.message.left(220));
		} else if (e.source.contains("nvlddmkm", Qt::CaseInsensitive) || e.source.contains("Display")) {
			tdr = true;
			d.evidence << QStringLiteral("Windows %1: GPU driver event %2 (%3)")
							  .arg(e.time.toString("HH:mm:ss"))
							  .arg(e.id)
							  .arg(e.source);
		} else if (e.id == 1000 || e.id == 1026) {
			d.evidence << QStringLiteral("Windows %1: application crash record — %2")
							  .arg(e.time.toString("HH:mm:ss"), e.message.left(220));
		}
	}

	const bool commitTight = stats.minCommitAvail >= 0 && stats.minCommitAvail < qint64(1.5 * GiB);
	const bool vramTight = stats.vramTotal > 0 && stats.peakVramUsed > stats.vramTotal - 300LL * 1024 * 1024;

	if (d.title.isEmpty() && (lowMemEvent || commitTight)) {
		d.title = QStringLiteral("Windows ran out of commit memory");
		d.explanation = QStringLiteral("Free commit (RAM + page file) dropped to %1 while the server ran. When it "
									   "reaches zero, allocations fail and llama-server dies without a clear "
									   "message.")
							.arg(stats.minCommitAvail >= 0 ? bytes(double(stats.minCommitAvail)) : QStringLiteral("?"));
		d.fixes = {QStringLiteral("Turn on a page file and reboot"), QStringLiteral("Turn off weight repacking"),
				   QStringLiteral("Lower the prompt cache (-cram)"), QStringLiteral("Close memory-hungry programs")};
		d.confident = lowMemEvent;
	}
	if (d.title.isEmpty() && tdr) {
		d.title = QStringLiteral("The GPU driver reset");
		d.explanation = QStringLiteral("Windows restarted the NVIDIA driver (TDR). This takes every CUDA program "
									   "down with it and can freeze the screen for a moment.");
		d.fixes = {QStringLiteral("Leave more VRAM free (raise -fitt)"),
				   QStringLiteral("Set 'Prefer No Sysmem Fallback' in the NVIDIA Control Panel"),
				   QStringLiteral("Update the NVIDIA driver; remove GPU overclocks")};
		d.confident = true;
	}
	if (d.title.isEmpty() && vramTight) {
		d.title = QStringLiteral("VRAM was completely full");
		d.explanation = QStringLiteral("VRAM use peaked at %1 of %2 just before the exit.")
							.arg(bytes(double(stats.peakVramUsed)), bytes(double(stats.vramTotal)));
		d.fixes = {QStringLiteral("Raise the fit margin (-fitt)"), QStringLiteral("Lower the context size")};
	}
	if (d.title.isEmpty()) {
		const quint32 u = quint32(exitCode);
		if (u == 0xC0000135 || u == 0xC0000139 || u == 0xC0000142) {
			d.title = QStringLiteral("A DLL is missing or mismatched");
			d.explanation = QStringLiteral("llama-server could not load one of its DLLs. CUDA builds need the "
										   "cudart/cublas DLLs from the matching cudart zip.");
			d.fixes = {QStringLiteral("Settings → Updates: reinstall with the CUDA runtime"),
					   QStringLiteral("Check that every ggml-*.dll comes from the same build")};
			d.confident = true;
		} else if (u == 0xC000001D) {
			d.title = QStringLiteral("CPU instruction not supported");
			d.explanation = QStringLiteral("The build uses CPU instructions this processor lacks.");
			d.fixes = {QStringLiteral("Use the official multi-CPU Windows build")};
			d.confident = true;
		} else {
			d.title = QStringLiteral("llama-server stopped unexpectedly");
			d.explanation = QStringLiteral("No known error message was found in the log. The last lines and the "
										   "numbers below may help.");
		}
	}

	d.evidence << QStringLiteral("Exit: %1 after %2").arg(codeText, PdFormat::duration(runSecs));
	if (stats.minCommitAvail >= 0)
		d.evidence << QStringLiteral("Lowest free commit: %1 · lowest free RAM: %2")
						  .arg(bytes(double(stats.minCommitAvail)), bytes(double(stats.minRamAvail)));
	if (stats.vramTotal > 0)
		d.evidence << QStringLiteral("Peak VRAM: %1 of %2 · peak llama-server commit: %3 · peak GPU temp %4 °C")
						  .arg(bytes(double(stats.peakVramUsed)), bytes(double(stats.vramTotal)),
							   bytes(double(stats.peakPrivateBytes)))
						  .arg(stats.peakGpuTempC);
	if (d.evidence.size() < 6) {
		// add the tail of the log for context
		for (int i = std::max(0, int(log.size()) - 4); i < log.size(); ++i)
			if (!log[i].startsWith("[Paddock]"))
				d.evidence << log[i].trimmed();
	}
	return d;
}

} // namespace PdDiagnostics
