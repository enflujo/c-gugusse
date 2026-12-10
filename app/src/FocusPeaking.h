#pragma once

#include <QElapsedTimer>
#include <QWidget>

#include <array>
#include <optional>

class QImage;
class QLabel;
class QProgressBar;
class QRect;
class QSize;

QRect focusRegion(QSize imageSize);

// Highlights strong edges and measures luminance gradients inside the region.
std::optional<double> applyFocusPeaking(QImage &image, const QRect &region);

class FocusIndicator : public QWidget {
public:
	explicit FocusIndicator(QWidget *parent = nullptr);

	// Allow queued preview frames and changes in illumination to settle.
	void reset(int settleMs = 0);
	void showPaused();
	void updateScore(std::optional<double> score);

private:
	QProgressBar *level_;
	QLabel *values_;
	QElapsedTimer resetTimer_;
	int settleMs_ = 0;
	std::array<double, 3> samples_{};
	int sampleIndex_ = 0;
	int sampleCount_ = 0;
	double best_ = 0;
};
