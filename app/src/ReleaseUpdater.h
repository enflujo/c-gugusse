#pragma once

#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QNetworkAccessManager>
#include <QObject>
#include <QTemporaryDir>
#include <QUrl>

#include <functional>
#include <memory>

class QAction;
class QMainWindow;
class QNetworkReply;
class QProgressDialog;
class QPushButton;

class ReleaseUpdater : public QObject {
	Q_OBJECT
public:
	ReleaseUpdater(QMainWindow &window, std::function<bool()> canInstall);
	bool busy() const { return progress_ != nullptr; }

signals:
	void restartRequested();

protected:
	bool eventFilter(QObject *object, QEvent *event) override;

private slots:
	void installError(uint code, const QString &details);
	void installFinished(uint exitCode, uint elapsed);
	void transactionDestroyed();

private:
	struct Release {
		QString version;
		QString filename;
		QUrl url;
		QByteArray digest;
		qint64 size = 0;
	};

	void check(bool manual);
	void finishCheck(QNetworkReply *reply);
	void offerUpdate();
	void download();
	void readPackage(QNetworkReply *reply);
	void finishDownload(QNetworkReply *reply);
	void install();
	void finishUpdate(const QString &error = {});
	void offerRestart();
	void showError(const QString &message);

	QMainWindow &window_;
	std::function<bool()> canInstall_;
	QNetworkAccessManager network_;
	QAction *checkAction_;
	QPushButton *updateButton_;
	QNetworkReply *checkReply_ = nullptr;
	QNetworkReply *downloadReply_ = nullptr;
	QProgressDialog *progress_ = nullptr;
	QByteArray releaseJson_;
	Release release_;
	bool manualCheck_ = false;
	bool canceled_ = false;
	bool installing_ = false;
	bool restartPending_ = false;
	QString error_;
	QString transaction_;
	std::unique_ptr<QTemporaryDir> staging_;
	QFile package_;
	QCryptographicHash hash_{QCryptographicHash::Sha256};
	qint64 bytesWritten_ = 0;
};
