#include <QDebug>
#include <QFile>
#include <QProcess>
#include <QLocalSocket>

#include "application.hpp"
#include "updater.hpp"
#include "utils.hpp"
#include <veutil/qt/ve_qitem_utils.hpp>
#include <veutil/qt/firmware_updater_data.hpp>

QString updateFile = QString::fromUtf8("/var/run/swupdate-status");
QString updateFileRelease = QString::fromUtf8("/var/run/swupdate-status-release");
QString updateScript = QString::fromUtf8("/opt/victronenergy/swupdate-scripts/check-updates.sh");
QString versionFile = QString::fromUtf8("/var/run/versions");
QString betaFeedsFile = QString::fromUtf8("/var/run/swupdate-beta-feeds");
QString setVersionScript = QString::fromUtf8("/opt/victronenergy/swupdate-scripts/set-version.sh");

typedef enum {
	IDLE,
	START,
	RUN,
	SUCCESS,
	FAILURE,
	DOWNLOAD,
	DONE,
} RECOVERY_STATUS;

struct progress_msg {
	unsigned int	magic;			/* Magic Number */
	RECOVERY_STATUS	status;			/* Update Status (Running, Failure) */
	unsigned int	dwl_percent;	/* % downloaded data */
	unsigned int	nsteps;			/* No. total of steps */
	unsigned int	cur_step;		/* Current step index */
	unsigned int	cur_percent;	/* % in current step */
	char			cur_image[256];	/* Name of image to be installed */
	char			hnd_name[64];	/* Name of running hanler */
};

SwuUpdateMonitor::SwuUpdateMonitor(const QString &cmd, const QStringList &args, VeQItem *progress, VeQItem *state) :
	mProgress(progress),
	mState(state)
{
	// Note: it takes several seconds before the state is reported by the check-update
	// script, so report the state directly as installing.
	mProgress->produceValue(0);
	mState->produceValue(FirmwareUpdaterData::DownloadingAndInstalling);

	QProcess *proc = Application::spawn(cmd, args);
	setParent(proc);
	mWatcher.addPath("/tmp");

	connect(&mSocket, &QIODevice::readyRead, this, &SwuUpdateMonitor::onReadReady);
	connect(&mWatcher, &QFileSystemWatcher::directoryChanged, this, &SwuUpdateMonitor::onTmpChanged);

	openSocket();
}

void SwuUpdateMonitor::onTmpChanged()
{
	openSocket();
	if (mSocket.isOpen())
		mWatcher.removePath("/tmp");
}

void SwuUpdateMonitor::onReadReady()
{
	struct progress_msg msg;
	qint64 length = mSocket.read((char *) &msg, sizeof(msg));
	if (length < (qint64) sizeof(msg))
		return;
	unsigned perc = msg.status == SUCCESS ? 100 : msg.dwl_percent;
	mProgress->produceValue(perc);
}

void SwuUpdateMonitor::openSocket()
{
	if (mSocket.isOpen())
		return;
	mSocket.connectToServer("/tmp/swupdateprog", QLocalSocket::ReadOnly);
}

int VeQItemCheckUpdate::setValue(const QVariant &value)
{
	qDebug() << "[Updater] checkUpdate";

	// NOTE: make sure the state is changed to checking, especially when checking
	// for offline updates, the state file can change so rapidly that there is no
	// time to read the state from it.
	mState->produceValue(FirmwareUpdaterData::Checking);

	QStringList arguments = QStringList() << "-check";
	switch (mFeed)
	{
	case FirmwareFeed::Offline:
		arguments << "-offline" << "-force";
		break;
	case FirmwareFeed::ForcedRelease:
		arguments << "-force" << "-feed" << "release" << "-status-file" << updateFileRelease;
		break;
	default:
		;
	}

	Application::spawn(updateScript, arguments);

	return VeQItemAction::setValue(value);
}

int VeQItemSwitchVersion::setValue(const QVariant &value)
{
	qDebug() << "Updater::switchVersion";
	Application::spawn(setVersionScript, QStringList() << "2");
	return VeQItemAction::setValue(value);
}

int VeQItemDoUpdate::setValue(const QVariant &value)
{
	QStringList arguments = QStringList() << "-update";

	switch (mFeed)
	{
	case FirmwareFeed::Offline:
		arguments << "-offline" << "-force";
		break;
	case FirmwareFeed::ForcedRelease:
		arguments << "-feed" << "release" << "-force";
		break;
	default:
		;
	}

	qDebug() << "[Updater] Installing firmware" << arguments;
	new SwuUpdateMonitor(updateScript, arguments, mProgress, mState);

	return VeQItemAction::setValue(value);
}

Updater::Updater(VeQItem *parentItem, QObject *parent) :
	QObject(parent)
{
	const bool hasSwupdate = !isContainer();

	touchFile(updateFile);
	touchFile(versionFile);
	touchFile(betaFeedsFile);
	mUpdateWatcher.addPath(updateFile);
	mUpdateWatcher.addPath(versionFile);
	mUpdateWatcher.addPath(betaFeedsFile);

	if (hasSwupdate) {
		touchFile(updateFileRelease);
		mUpdateWatcher.addPath(updateFileRelease);
	}

	mItem = parentItem->itemGetOrCreate("Firmware");

	VeQItem *state = mItem->itemAddChild("State", new VeQItemUpdateState());
	VeQItem *progress = mItem->itemAddChild("Progress", new VeQItemQuantity(0, "%"));
	mItem->itemGetOrCreateAndProduce("LargeImageSupport", getFeature("large_image_support") == "1" ? 1 : 0);

	VeQItem *installed = mItem->itemGetOrCreate("Installed");
	installed->itemAddChild("Version", new VeQItemQuantity());
	installed->itemAddChild("Build", new VeQItemQuantity());
	installed->itemGetOrCreateAndProduce("ImageType", getFeature("image-type"));

	VeQItem *backup = mItem->itemGetOrCreate("Backup");
	backup->itemAddChild("AvailableVersion", new VeQItemQuantity());
	backup->itemAddChild("AvailableBuild", new VeQItemQuantity());

	getRootfsInfoFromFile(versionFile);

	connect(&mUpdateWatcher, &QFileSystemWatcher::fileChanged, this, &Updater::checkFile);

	mItem->itemGetOrCreate("BetaFeeds")->itemAddChild("List", new VeQItemQuantity());
	if (QFile(betaFeedsFile).size() > 0)
		getBetaFeedsFromFile(betaFeedsFile);

	VeQItem *online = mItem->itemGetOrCreate("Online");
	online->itemAddChild("AvailableVersion", new VeQItemQuantity());
	online->itemAddChild("AvailableBuild", new VeQItemQuantity());
	online->itemAddChild("Check", new VeQItemCheckUpdate(FirmwareFeed::Online, state));

	// A container is updated by pulling a new image, it can only check for updates.
	if (!hasSwupdate)
		return;

	backup->itemAddChild("Activate", new VeQItemSwitchVersion());
	online->itemAddChild("Install", new VeQItemDoUpdate(FirmwareFeed::Online, progress, state));

	VeQItem *offline = mItem->itemGetOrCreate("Offline");
	offline->itemAddChild("AvailableVersion", new VeQItemQuantity());
	offline->itemAddChild("AvailableBuild", new VeQItemQuantity());
	offline->itemAddChild("Check", new VeQItemCheckUpdate(FirmwareFeed::Offline, state));
	offline->itemAddChild("Install", new VeQItemDoUpdate(FirmwareFeed::Offline, progress, state));

	VeQItem *release = mItem->itemGetOrCreate("Release");
	release->itemAddChild("AvailableVersion", new VeQItemQuantity());
	release->itemAddChild("AvailableBuild", new VeQItemQuantity());
	release->itemAddChild("Check", new VeQItemCheckUpdate(FirmwareFeed::ForcedRelease, state));
	release->itemAddChild("Install", new VeQItemDoUpdate(FirmwareFeed::ForcedRelease, progress, state));
}

void Updater::getUpdateInfoFromFile(QString const &fileName, QString const &feed)
{
	QFile file(fileName);

	if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		return;

	QString contents = QString::fromUtf8(file.readAll());
	QStringList lines = contents.split("\n");
	if (lines.length() < 4)
		return;

	// Line 0 = status, line 1 = "timestamp<space>version"
	int status = lines[0].trimmed().toInt() + FirmwareUpdaterData::Idle;

	QVariant build, version;
	if (feed == "release") {
		getVersionInfoFromLine(lines[1], build, version);
		mItem->itemGetOrCreateAndProduce("Release/AvailableVersion", version);
		mItem->itemGetOrCreateAndProduce("Release/AvailableBuild", build);
	} else {
		getVersionInfoFromLine(lines[1], build, version);
		mItem->itemGetOrCreateAndProduce("Online/AvailableVersion", version);
		mItem->itemGetOrCreateAndProduce("Online/AvailableBuild", build);

		if (!isContainer()) {
			getVersionInfoFromLine(lines[2], build, version);
			mItem->itemGetOrCreateAndProduce("Offline/AvailableVersion", version);
			mItem->itemGetOrCreateAndProduce("Offline/AvailableBuild", build);
		}
	}

	// Installing starts with checking for an update first, ignore that state.
	VeQItem *state = mItem->itemGet("State");
	if (!(state->getLocalValue().toInt() == FirmwareUpdaterData::DownloadingAndInstalling &&
			status == FirmwareUpdaterData::Checking))
		state->produceValue(status);
}

void Updater::getRootfsInfoFromFile(const QString &fileName)
{
	QFile file(fileName);

	if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
		// Line 0 is always the running version
		// both lines in "timestamp<space>version" format
		QVariant build, version;
		getVersionInfoFromLine(file.readLine(), build, version);
		mItem->itemGetOrCreateAndProduce("Installed/Version", version);
		mItem->itemGetOrCreateAndProduce("Installed/Build", build);

		getVersionInfoFromLine(file.readLine(), build, version);
		mItem->itemGetOrCreateAndProduce("Backup/AvailableVersion", version);
		mItem->itemGetOrCreateAndProduce("Backup/AvailableBuild", build);
	}
}

void Updater::getBetaFeedsFromFile(QString const &fileName)
{
	QFile file(fileName);

	if (file.open(QIODevice::ReadOnly | QIODevice::Text))
		mItem->itemGetOrCreateAndProduce("BetaFeeds/List", QString::fromUtf8(file.readAll()).trimmed());
}

void Updater::checkFile(const QString &fileName)
{
	if (fileName == updateFile)
		getUpdateInfoFromFile(fileName, "auto");
	if (fileName == updateFileRelease)
		getUpdateInfoFromFile(fileName, "release");
	if (fileName == versionFile)
		getRootfsInfoFromFile(fileName);
	if (fileName == betaFeedsFile)
		getBetaFeedsFromFile(fileName);
}

void Updater::touchFile(QString const &fileName)
{
	QFile file(fileName);
	if (!file.exists()) {
		file.open(QIODevice::ReadWrite);
		file.resize(0);
	}
}

void Updater::getVersionInfoFromLine(QString const &line, QVariant &build, QVariant &version)
{
	QStringList parts = line.trimmed().split(" ", Qt::SkipEmptyParts);

	build = parts.length() >= 1 ? parts[0] : QVariant();
	version = parts.length() >= 2 ? parts[1] : QVariant();
}
