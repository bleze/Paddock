#pragma once

#include <QFutureWatcher>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>
#include <memory>

// Tells when another program (a game, a renderer, an image generator) is using the GPU, so Paddock can stay
// off it. Reads what Task Manager shows: Windows' "GPU Engine" counters, per process. Playing a video doesn't
// count (it runs on the video decoder), and neither do the desktop, Paddock and its llama-server.
class PdGpuWatch : public QObject {
	Q_OBJECT
  public:
	struct Use {
		qint64 pid = 0;
		QString name; // "game" for game.exe; empty when Windows won't say
		double pct = 0;
	};
	struct Sample {
		QList<Use> uses;
		qint64 fullScreenPid = 0; // a game with the screen to itself; 0 = none
		bool holderGone = false;  // the program that made the GPU busy has ended
	};
	static constexpr double kBusyPct = 25;		   // from this load on, for kBusySamples in a row
	static constexpr int kBusySamples = 3;
	static constexpr double kQuietPct = 10;		   // below this the GPU counts as free again...
	static constexpr qint64 kQuietMs = 120 * 1000; // ...after this long: loading screens and menus are quiet too
	static constexpr qint64 kGoneMs = 10 * 1000;   // ...or this long once the program has ended

	explicit PdGpuWatch(QObject* parent = nullptr);
	~PdGpuWatch() override;

	void start();
	// processes that are Paddock's own
	void setOwnPids(std::function<QList<qint64>()> pids) { m_ownPids = std::move(pids); }
	// programs that never count, by name with or without .exe
	void setIgnored(const QStringList& names);
	[[nodiscard]] bool busy() const { return m_busy; }
	[[nodiscard]] QString program() const { return m_program; } // who uses the GPU; may be empty
	// one measurement; `now` in ms (from any clock that only moves forward)
	void feed(const Sample& s, qint64 now);

  signals:
	void changed();
	void sampled();

  private:
	struct Counters;
	void poll();

	std::shared_ptr<Counters> m_counters; // shared with the thread that reads them
	QFutureWatcher<Sample> m_watcher;
	QTimer m_timer;
	std::function<QList<qint64>()> m_ownPids;
	QStringList m_ignored;
	bool m_busy = false;
	QString m_program;
	qint64 m_holder = 0;
	int m_strikes = 0;
	qint64 m_lastUse = 0;
};
