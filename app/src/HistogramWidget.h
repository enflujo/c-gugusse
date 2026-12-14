#pragma once

#include "../core/Histogram.h"

#include <QWidget>

class QLabel;
class QPushButton;

class HistogramWidget : public QWidget {
	Q_OBJECT
public:
	explicit HistogramWidget(QWidget *parent = nullptr);

	void setArea(std::optional<hqcore::RawArea> area);
	void setData(hqcore::Histogram histogram);
	void setSelecting(bool selecting);

signals:
	void selectionToggled(bool selecting);
	void fullFrameRequested();

protected:
	void paintEvent(QPaintEvent *event) override;

private:
	void updateSummary();

	QWidget *toolbar_;
	QPushButton *selectButton_;
	QPushButton *fullFrameButton_;
	QLabel *scopeLabel_;
	QLabel *fullFrameStatus_;
	std::optional<hqcore::RawArea> area_;
	std::optional<hqcore::Histogram> histogram_;
};
