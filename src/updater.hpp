#pragma once

#include <QFileSystemWatcher>
#include <QFile>
#include <QLocalSocket>

#include <veutil/qt/ve_qitem.hpp>
#include <veutil/qt/ve_qitem_utils.hpp>

class Updater;

enum class FirmwareFeed {
	Online,
	Offline,
	ForcedRelease,
};

class VeQItemCheckUpdate : public VeQItemAction {
	Q_OBJECT

public:
	VeQItemCheckUpdate(enum FirmwareFeed feed, VeQItem *state) :
		VeQItemAction(),
		mFeed(feed),
		mState(state)
	{}

	int setValue(const QVariant &value) override;

private:
	enum FirmwareFeed mFeed;
	VeQItem *mState;
};

class VeQItemSwitchVersion: public VeQItemAction {
	Q_OBJECT

public:
	VeQItemSwitchVersion() : VeQItemAction() {}

	int setValue(const QVariant &value) override;
};

class VeQItemDoUpdate : public VeQItemAction
{
	Q_OBJECT

public:
	VeQItemDoUpdate(enum FirmwareFeed feed, VeQItem *progress, VeQItem *state) :
		VeQItemAction(),
		mFeed(feed),
		mProgress(progress),
		mState(state)
	{}

	int setValue(const QVariant &value) override;

private:
	enum FirmwareFeed mFeed;
	VeQItem *mProgress;
	VeQItem *mState;
};

class SwuUpdateMonitor : public QObject
{
	Q_OBJECT

public:
	SwuUpdateMonitor(QString const &cmd, QStringList const&args, VeQItem *progress, VeQItem *state);

private Q_SLOTS:
	void onTmpChanged();
	void onReadReady();

private:
	void openSocket();
	QLocalSocket mSocket;
	QFileSystemWatcher mWatcher;
	VeQItem *mProgress;
	VeQItem *mState;
};

class Updater : public QObject
{
	Q_OBJECT

public:
	Updater(VeQItem *parentItem, QObject *parent = 0);

private slots:
	void checkFile(const QString &fileName);

private:
	void getUpdateInfoFromFile(QString const &fileName, QString const &feed);
	void getRootfsInfoFromFile(QString const &fileName);
	void getBetaFeedsFromFile(QString const &fileName);
	void touchFile(QString const &fileName);
	void getVersionInfoFromLine(QString const &line, QVariant &build, QVariant &version);

	QFileSystemWatcher mUpdateWatcher;
	VeQItem *mItem;
};
