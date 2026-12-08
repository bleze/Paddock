#pragma once

#include <QColor>
#include <QVector>
#include <QWidget>

// Small area chart of a recent series with a title and current value.
class PdSparkline : public QWidget {
	Q_OBJECT
  public:
	explicit PdSparkline(const QString& title, const QColor& color, QWidget* parent = nullptr);

	void setSeries(const QVector<double>& v) { m_series = v; update(); }
	void setMaximum(double max) { m_max = max; update(); }
	void setValueText(const QString& t) { m_value = t; update(); }
	void setLimit(double v) { m_limit = v; update(); } // dashed line, e.g. commit limit

	QSize sizeHint() const override { return {260, 92}; }

  protected:
	void paintEvent(QPaintEvent*) override;

  private:
	QString m_title;
	QString m_value;
	QColor m_color;
	QVector<double> m_series;
	double m_max = 0;
	double m_limit = -1;
};
