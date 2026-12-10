#include "ClickableLabel.h"

#include <QMouseEvent>
#include <QRubberBand>

#include <algorithm>

namespace {
QRect dragArea(QPoint start, QPoint end) {
	return {QPoint(std::min(start.x(), end.x()), std::min(start.y(), end.y())),
		QPoint(std::max(start.x(), end.x()), std::max(start.y(), end.y()))};
}
}

ClickableLabel::ClickableLabel(QWidget *parent)
	: QLabel(parent), rubberBand_(new QRubberBand(QRubberBand::Rectangle, this)) {}

void ClickableLabel::setAreaSelectionEnabled(bool enabled) {
	selecting_ = enabled;
	dragStart_.reset();
	rubberBand_->hide();
	if (enabled)
		setCursor(Qt::CrossCursor);
	else
		unsetCursor();
}

void ClickableLabel::mousePressEvent(QMouseEvent *event) {
	if (selecting_ && event->button() == Qt::LeftButton) {
		dragStart_ = event->pos();
		rubberBand_->setGeometry(QRect(*dragStart_, QSize(1, 1)));
		rubberBand_->show();
		event->accept();
		return;
	}
	if (event->button() == Qt::LeftButton)
		emit clicked(event->pos());
	QLabel::mousePressEvent(event);
}

void ClickableLabel::mouseMoveEvent(QMouseEvent *event) {
	if (dragStart_) {
		rubberBand_->setGeometry(dragArea(*dragStart_, event->pos()));
		event->accept();
		return;
	}
	QLabel::mouseMoveEvent(event);
}

void ClickableLabel::mouseReleaseEvent(QMouseEvent *event) {
	if (dragStart_ && event->button() == Qt::LeftButton) {
		const QRect area = dragArea(*dragStart_, event->pos());
		dragStart_.reset();
		rubberBand_->hide();
		event->accept();
		emit areaSelected(area);
		return;
	}
	QLabel::mouseReleaseEvent(event);
}
