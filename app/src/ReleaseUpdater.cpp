#include "ReleaseUpdater.h"

#include <QAction>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QStatusBar>
#include <QTimer>
#include <QVersionNumber>

#include <utility>

namespace {
constexpr auto kRepo = "https://github.com/enflujo/c-gugusse/releases/download/";
constexpr auto kLatest = "https://api.github.com/repos/enflujo/c-gugusse/releases/latest";
constexpr auto kPackageKit = "org.freedesktop.PackageKit";
constexpr auto kPackageKitPath = "/org/freedesktop/PackageKit";
constexpr auto kTransaction = "org.freedesktop.PackageKit.Transaction";
constexpr uint kPackageKitSuccess = 1;
constexpr uint kPackageKitCancelled = 3;
constexpr qint64 kMaxMetadataBytes = 512 * 1024;
constexpr qint64 kMaxPackageBytes = 64 * 1024 * 1024;
constexpr auto kDpkgQuery = "/usr/bin/dpkg-query";
constexpr auto kDpkg = "/usr/bin/dpkg";

QNetworkRequest requestFor(const QUrl &url, QNetworkRequest::RedirectPolicy redirects) {
	QNetworkRequest request(url);
	request.setRawHeader("User-Agent", "Gugusse-EnFlujo/" + QCoreApplication::applicationVersion().toUtf8());
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, redirects);
	request.setTransferTimeout(20000);
	return request;
}

bool successfulResponse(const QNetworkReply *reply) {
	return reply->error() == QNetworkReply::NoError &&
	       reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200;
}

bool allowedDownloadHost(const QUrl &url) {
	return url.scheme() == "https" && url.userInfo().isEmpty() && url.port(443) == 443 &&
	       (url.host() == "github.com" || url.host() == "release-assets.githubusercontent.com" ||
		url.host() == "objects.githubusercontent.com");
}

QByteArray commandOutput(const QString &program, const QStringList &args) {
	QProcess command;
	command.start(program, args, QIODevice::ReadOnly);
	if (!command.waitForFinished(2000)) {
		command.kill();
		command.waitForFinished();
		return {};
	}
	return command.exitStatus() == QProcess::NormalExit && command.exitCode() == 0
		? command.readAllStandardOutput().trimmed() : QByteArray{};
}

QString installedVersion() {
	const QList<QByteArray> fields = commandOutput(kDpkgQuery,
		{"-W", "-f=${db:Status-Status}\t${Version}", "c-gugusse"}).split('\t');
	return fields.size() == 2 && fields[0] == "installed" ? QString::fromLatin1(fields[1]) : QString{};
}

bool isNewerPackage(const QString &candidate, const QString &current) {
	if (current.isEmpty())
		return false;
	QProcess command;
	command.start(kDpkg, {"--compare-versions", candidate, "gt", current}, QIODevice::ReadOnly);
	if (!command.waitForFinished(2000)) {
		command.kill();
		command.waitForFinished();
		return false;
	}
	return command.exitStatus() == QProcess::NormalExit && command.exitCode() == 0;
}
} // namespace

ReleaseUpdater::ReleaseUpdater(QMainWindow &window, std::function<bool()> canInstall)
	: QObject(&window), window_(window), canInstall_(std::move(canInstall)) {
	auto *help = window.menuBar()->addMenu(tr("&Help"));
	checkAction_ = help->addAction(tr("Check for Updates…"), this, [this] { check(true); });
	updateButton_ = new QPushButton(&window);
	updateButton_->hide();
	window.statusBar()->addPermanentWidget(updateButton_);
	connect(updateButton_, &QPushButton::clicked, this, &ReleaseUpdater::offerUpdate);

	QTimer::singleShot(3000, this, [this] { check(false); });
	auto *timer = new QTimer(this);
	connect(timer, &QTimer::timeout, this, [this] { check(false); });
	timer->start(6 * 60 * 60 * 1000);
}

void ReleaseUpdater::check(bool manual) {
	if (busy())
		return;
	if (restartPending_) {
		if (manual)
			offerRestart();
		return;
	}
	manualCheck_ |= manual;
	if (checkReply_)
		return;
	checkAction_->setText(tr("Checking for Updates…"));
	releaseJson_.clear();
	auto request = requestFor(QUrl(kLatest), QNetworkRequest::SameOriginRedirectPolicy);
	request.setRawHeader("Accept", "application/vnd.github+json");
	request.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
	auto *reply = network_.get(request);
	reply->setReadBufferSize(64 * 1024);
	checkReply_ = reply;
	connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
		releaseJson_ += reply->readAll();
		if (releaseJson_.size() > kMaxMetadataBytes)
			reply->abort();
	});
	connect(reply, &QNetworkReply::finished, this, [this, reply] { finishCheck(reply); });
	QTimer::singleShot(30000, reply, [reply] { if (reply->isRunning()) reply->abort(); });
}

void ReleaseUpdater::finishCheck(QNetworkReply *reply) {
	releaseJson_ += reply->readAll();
	const bool ok = successfulResponse(reply) && releaseJson_.size() <= kMaxMetadataBytes;
	reply->deleteLater();
	checkReply_ = nullptr;
	checkAction_->setText(tr("Check for Updates…"));
	const bool manual = std::exchange(manualCheck_, false);
	const auto metadata = QJsonDocument::fromJson(std::exchange(releaseJson_, {})).object();
	static const QRegularExpression tagPattern(R"(^enflujo-v((?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*))$)");
	const QString tag = metadata.value("tag_name").toString();
	const QString version = tagPattern.match(tag).captured(1);
	qsizetype parsed = 0;
	const auto candidate = QVersionNumber::fromString(version, &parsed);
	if (!ok || version.isEmpty() || parsed != version.size() ||
	    metadata.value("draft").toBool(true) || metadata.value("prerelease").toBool(true)) {
		if (manual)
			showError(tr("Could not check the latest stable EnFlujo release. Check your connection and try again."));
		return;
	}
	if (QVersionNumber::compare(candidate, QVersionNumber::fromString(QCoreApplication::applicationVersion())) <= 0) {
		release_ = {};
		updateButton_->hide();
		if (manual)
			QMessageBox::information(&window_, tr("Gugusse EnFlujo"), tr("You are running the latest version."));
		return;
	}

	const QString filename = QStringLiteral("c-gugusse-enflujo_%1_arm64.deb").arg(version);
	const QUrl url = QUrl(QString::fromLatin1(kRepo) + tag + '/' + filename);
	static const QRegularExpression digestPattern(R"(^sha256:([0-9a-f]{64})$)");
	for (const auto &entry : metadata.value("assets").toArray()) {
		const auto asset = entry.toObject();
		if (asset.value("name").toString() != filename)
			continue;
		const auto digest = digestPattern.match(asset.value("digest").toString()).captured(1).toLatin1();
		const qint64 size = asset.value("size").toInteger();
		if (asset.value("state").toString() == "uploaded" && !digest.isEmpty() &&
		    size > 0 && size <= kMaxPackageBytes && QUrl(asset.value("browser_download_url").toString()) == url) {
			release_ = {version, filename, url, digest, size};
			updateButton_->setText(tr("Update to %1…").arg(release_.version));
			updateButton_->show();
			if (manual)
				offerUpdate();
			return;
		}
	}
	release_ = {};
	updateButton_->hide();
	if (manual)
		showError(tr("The latest release is missing a verifiable Raspberry Pi ARM64 package."));
}

void ReleaseUpdater::offerUpdate() {
	if (restartPending_) {
		offerRestart();
		return;
	}
	if (busy() || checkReply_ || release_.version.isEmpty())
		return;
	if (!canInstall_()) {
		showError(tr("Stop all capture and motor activity before updating."));
		return;
	}
	QMessageBox prompt(QMessageBox::Question, tr("Update Gugusse EnFlujo"),
		tr("Download and install version %1? Your settings will be kept. The system may ask for authorization.")
			.arg(release_.version), QMessageBox::Cancel, &window_);
	auto *confirm = prompt.addButton(tr("Download and Install"), QMessageBox::AcceptRole);
	prompt.setDefaultButton(QMessageBox::Cancel);
	prompt.exec();
	if (prompt.clickedButton() == confirm && canInstall_())
		download();
}

void ReleaseUpdater::download() {
	staging_ = std::make_unique<QTemporaryDir>(QStringLiteral("/tmp/gugusse-update-XXXXXX"));
	const auto shared = QFileDevice::ReadGroup | QFileDevice::ReadOther;
	if (!staging_->isValid() || !QFile::setPermissions(staging_->path(), QFileDevice::ReadOwner |
	    QFileDevice::WriteOwner | QFileDevice::ExeOwner | shared | QFileDevice::ExeGroup | QFileDevice::ExeOther)) {
		finishUpdate(tr("Could not create a temporary directory for the installer."));
		return;
	}
	package_.setFileName(staging_->filePath(release_.filename));
	if (!package_.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
		finishUpdate(tr("Could not create the downloaded package."));
		return;
	}
	error_.clear();
	canceled_ = false;
	bytesWritten_ = 0;
	hash_.reset();
	progress_ = new QProgressDialog(tr("Downloading Gugusse EnFlujo %1…").arg(release_.version),
		tr("Cancel"), 0, 100, &window_);
	progress_->setWindowTitle(tr("Update Gugusse EnFlujo"));
	progress_->setWindowModality(Qt::WindowModal);
	progress_->setAutoClose(false);
	progress_->setAutoReset(false);
	progress_->installEventFilter(this);
	progress_->setValue(0);
	progress_->show();
	updateButton_->setEnabled(false);
	checkAction_->setEnabled(false);

	auto *reply = network_.get(requestFor(release_.url, QNetworkRequest::UserVerifiedRedirectPolicy));
	reply->setReadBufferSize(128 * 1024);
	downloadReply_ = reply;
	connect(reply, &QNetworkReply::redirected, this, [reply](const QUrl &url) {
		if (allowedDownloadHost(url))
			emit reply->redirectAllowed();
		else
			reply->abort();
	});
	connect(reply, &QNetworkReply::readyRead, this, [this, reply] { readPackage(reply); });
	connect(reply, &QNetworkReply::finished, this, [this, reply] { finishDownload(reply); });
	connect(progress_, &QProgressDialog::canceled, this, [this] {
		if (downloadReply_) {
			canceled_ = true;
			downloadReply_->abort();
		}
	});
	QTimer::singleShot(5 * 60 * 1000, reply, [reply] { if (reply->isRunning()) reply->abort(); });
}

void ReleaseUpdater::readPackage(QNetworkReply *reply) {
	if (canceled_ || !error_.isEmpty() || reply->error() != QNetworkReply::NoError)
		return;
	const QByteArray data = reply->readAll();
	if (bytesWritten_ + data.size() > release_.size || package_.write(data) != data.size()) {
		error_ = tr("Could not save the package or the download exceeded its expected size.");
		if (reply->isRunning())
			reply->abort();
		return;
	}
	bytesWritten_ += data.size();
	hash_.addData(data);
	// setValue() processes input for a modal QProgressDialog; use the progress bar
	// only after the download callback returns to avoid re-entering it on Cancel.
	const int percent = static_cast<int>(100 * bytesWritten_ / release_.size);
	QMetaObject::invokeMethod(progress_, [this, percent] {
		if (downloadReply_ && progress_)
			progress_->setValue(percent);
	}, Qt::QueuedConnection);
}

void ReleaseUpdater::finishDownload(QNetworkReply *reply) {
	readPackage(reply);
	const bool downloaded = successfulResponse(reply) && allowedDownloadHost(reply->url());
	downloadReply_ = nullptr;
	reply->deleteLater();
	const bool flushed = package_.flush();
	package_.close();
	if (canceled_) {
		finishUpdate();
		return;
	}
	if (!downloaded || !flushed || !error_.isEmpty()) {
		finishUpdate(error_.isEmpty() ? tr("The update download failed. Try again later.") : error_);
		return;
	}
	if (bytesWritten_ != release_.size || hash_.result().toHex() != release_.digest) {
		finishUpdate(tr("The downloaded package did not match GitHub's SHA-256 checksum."));
		return;
	}
	const QString version = "1:" + release_.version;
	const auto fields = commandOutput("/usr/bin/dpkg-deb",
		{"--field", package_.fileName(), "Package", "Version", "Architecture"}).split('\n');
	if (!fields.contains("Package: c-gugusse") || !fields.contains("Architecture: arm64") ||
	    !fields.contains("Version: " + version.toLatin1()) ||
	    !package_.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
		QFileDevice::ReadGroup | QFileDevice::ReadOther)) {
		finishUpdate(tr("The downloaded file is not the expected Gugusse EnFlujo ARM64 package."));
		return;
	}
	if (!isNewerPackage(version, installedVersion())) {
		finishUpdate(tr("This package is no longer newer than the installed version. If you already updated, reopen Gugusse."));
		return;
	}
	if (!canInstall_()) {
		finishUpdate(tr("Stop all capture and motor activity before updating."));
		return;
	}
	install();
}

void ReleaseUpdater::install() {
	installing_ = true;
	progress_->setCancelButton(nullptr);
	progress_->setRange(0, 0);
	progress_->setLabelText(tr("Installing the update. Follow the system authorization prompt…"));
	const auto bus = QDBusConnection::systemBus();
	const auto create = QDBusMessage::createMethodCall(kPackageKit, kPackageKitPath, kPackageKit, "CreateTransaction");
	auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(create), this);
	connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, bus, watcher] {
		const QDBusPendingReply<QDBusObjectPath> created = *watcher;
		watcher->deleteLater();
		if (created.isError()) {
			finishUpdate(tr("Could not open the system installer: %1").arg(created.error().message()));
			return;
		}
		transaction_ = created.value().path();
		if (!QDBusConnection::systemBus().connect(kPackageKit, transaction_, kTransaction,
		    "Finished", this, SLOT(installFinished(uint,uint)))) {
			finishUpdate(tr("Could not monitor the system installer."));
			return;
		}
		QDBusConnection::systemBus().connect(kPackageKit, transaction_, kTransaction,
			"ErrorCode", this, SLOT(installError(uint,QString)));
		QDBusConnection::systemBus().connect(kPackageKit, transaction_, kTransaction,
			"Destroy", this, SLOT(transactionDestroyed()));
		auto hints = QDBusMessage::createMethodCall(kPackageKit, transaction_, kTransaction, "SetHints");
		hints << QStringList{"interactive=true", "background=false"};
		bus.send(hints);
		auto install = QDBusMessage::createMethodCall(kPackageKit, transaction_, kTransaction, "InstallFiles");
		install.setInteractiveAuthorizationAllowed(true);
		install << qulonglong{0} << QStringList{package_.fileName()};
		auto *started = new QDBusPendingCallWatcher(bus.asyncCall(install, 180000), this);
		connect(started, &QDBusPendingCallWatcher::finished, this, [this, started, transaction = transaction_] {
			const QDBusPendingReply<> result = *started;
			started->deleteLater();
			if (result.isError() && transaction_ == transaction)
				finishUpdate(tr("The system installer could not start: %1").arg(result.error().message()));
		});
	});
}

void ReleaseUpdater::installError(uint, const QString &details) {
	error_ = details;
}

void ReleaseUpdater::installFinished(uint exitCode, uint) {
	if (exitCode == kPackageKitSuccess && installedVersion() == "1:" + release_.version) {
		finishUpdate();
		restartPending_ = true;
		updateButton_->setText(tr("Restart to Finish Update…"));
		offerRestart();
	} else if (exitCode == kPackageKitCancelled) {
		finishUpdate();
	} else {
		finishUpdate(error_.isEmpty() ? tr("The system did not complete the update.") : error_);
	}
}

void ReleaseUpdater::transactionDestroyed() {
	if (!transaction_.isEmpty())
		finishUpdate(tr("The system installer disconnected before completing the update."));
}

void ReleaseUpdater::finishUpdate(const QString &error) {
	const QString message = error; // The argument can refer to error_.
	if (!transaction_.isEmpty()) {
		auto bus = QDBusConnection::systemBus();
		bus.disconnect(kPackageKit, transaction_, kTransaction, "Finished", this, SLOT(installFinished(uint,uint)));
		bus.disconnect(kPackageKit, transaction_, kTransaction, "ErrorCode", this, SLOT(installError(uint,QString)));
		bus.disconnect(kPackageKit, transaction_, kTransaction, "Destroy", this, SLOT(transactionDestroyed()));
		transaction_.clear();
	}
	installing_ = false;
	if (progress_) {
		progress_->hide();
		progress_->deleteLater();
		progress_ = nullptr;
	}
	package_.close();
	staging_.reset();
	updateButton_->setEnabled(true);
	checkAction_->setEnabled(true);
	if (!message.isEmpty())
		showError(message);
}

bool ReleaseUpdater::eventFilter(QObject *object, QEvent *event) {
	if (object == progress_ && installing_ &&
	    (event->type() == QEvent::Close ||
	     (event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape)))
		return true;
	return QObject::eventFilter(object, event);
}

void ReleaseUpdater::offerRestart() {
	QMessageBox prompt(QMessageBox::Information, tr("Update installed"),
		tr("Gugusse EnFlujo %1 is installed. Restart to start using it.").arg(release_.version),
		QMessageBox::NoButton, &window_);
	auto *restart = prompt.addButton(tr("Restart Now"), QMessageBox::AcceptRole);
	prompt.addButton(tr("Later"), QMessageBox::RejectRole);
	prompt.exec();
	if (prompt.clickedButton() == restart)
		emit restartRequested();
}

void ReleaseUpdater::showError(const QString &message) {
	QMessageBox box(QMessageBox::Warning, tr("Gugusse EnFlujo"), message, QMessageBox::Ok, &window_);
	box.setTextFormat(Qt::PlainText);
	box.exec();
}
