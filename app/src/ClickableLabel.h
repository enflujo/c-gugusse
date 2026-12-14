#pragma once

#include <QLabel>
#include <QPoint>
#include <QRect>

#include <optional>

class QRubberBand;

// A QLabel that emits clicked(pos) on left-click, pos in widget-local
// coordinates - used for the preview pane's click-to-zoom-1:1 feature.
class ClickableLabel : public QLabel {
	Q_OBJECT
public:
	explicit ClickableLabel(QWidget *parent = nullptr);
	void setAreaSelectionEnabled(bool enabled);

signals:
	void clicked(QPoint pos);
	void areaSelected(QRect area);

protected:
	void mousePressEvent(QMouseEvent *event) override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void mouseReleaseEvent(QMouseEvent *event) override;

private:
	bool selecting_ = false;
	std::optional<QPoint> dragStart_;
	QRubberBand *rubberBand_;
};
