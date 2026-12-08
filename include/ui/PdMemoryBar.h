#pragma once

#include <QColor>
#include <QList>
#include <QWidget>

// Horizontal stacked bar with a legend: "where do the bytes go".
class PdMemoryBar : public QWidget {
	Q_OBJECT
  public:
	struct Segment {
		QString label;
		double value = 0;
		QColor color;
	};

	explicit PdMemoryBar(QWidget* parent = nullptr);

	void setTitle(const QString& title) { m_title = title; update(); }
	void setCaption(const QString& caption) { m_caption = caption; update(); }
	void setCapacity(double capacity) { m_capacity = capacity; update(); }
	void setSegments(const QList<Segment>& segs) {
		m_segments = segs;
		relayout();
		update();
	}
	void setMarker(double value, const QString& label) { m_marker = value; m_markerLabel = label; update(); }
	void setShowLegend(bool on) { m_legend = on; updateGeometry(); update(); }

	QSize sizeHint() const override;
	QSize minimumSizeHint() const override;

  protected:
	void paintEvent(QPaintEvent*) override;
	void resizeEvent(QResizeEvent*) override { relayout(); }

  private:
	int legendRows(int width) const;
	void relayout();
	int m_height = 74;
	QString m_title;
	QString m_caption;
	double m_capacity = 0;
	double m_marker = -1;
	QString m_markerLabel;
	bool m_legend = true;
	QList<Segment> m_segments;
};
