#include <QDebug>
#include <QJsonDocument>
#include <QJsonValue>
#include <QJsonObject>
#include <QJsonArray>
#include <QTimer>
#include <QVersionNumber>

#include "avahi-qt/qt-watch.h"
#include "empirbus_browser.hpp"

const QSet<QString> EMPIRBUS_IDS = {"49c956d6-ed5e-4451-beb9-0f55e3ef22cb", "de4a5f92-56af-4d27-bab8-15c64728fa21"};

// From this version on a page also works over https and wss, which the VRM proxy needs.
const QVersionNumber MIN_HTTPS_VERSION(1, 1, 0);

// Any device on the network can announce a service, so limit what it can make us download.
const qint64 MAX_JSON_SIZE = 64 * 1024;
const std::chrono::seconds RETRY_INTERVAL(60);

static bool supportsHttps(AvahiStringList *txt)
{
	char *value = nullptr;
	AvahiStringList *item = avahi_string_list_find(txt, "version");
	if (item)
		avahi_string_list_get_pair(item, nullptr, &value, nullptr);
	QVersionNumber version = QVersionNumber::fromString(QString::fromUtf8(value));
	avahi_free(value);

	return version.segmentCount() == 3 && version >= MIN_HTTPS_VERSION;
}

FileDownloader::FileDownloader(const QString &name, const QUrl &url, QObject *parent) :
 QObject(parent), mName(name), mUrl(url)
{
	setObjectName(name);
	connect(&mWebCtrl, &QNetworkAccessManager::finished, this, &FileDownloader::fileDownloaded);
	download();
}

void FileDownloader::download()
{
	QNetworkRequest request(mUrl);
	request.setTransferTimeout();
	QNetworkReply *reply = mWebCtrl.get(request);
	// Qt stops reading from the socket when the buffer is full, so a larger reply never fits in memory.
	reply->setReadBufferSize(MAX_JSON_SIZE + 1);
	connect(reply, &QNetworkReply::readyRead, reply, [reply]() {
		if (reply->bytesAvailable() > MAX_JSON_SIZE)
			reply->abort();
	});
}

void FileDownloader::fileDownloaded(QNetworkReply *pReply) {
	pReply->deleteLater();
	if (pReply->error() != QNetworkReply::NoError) {
		// The service is only resolved once, so keep trying for as long as it is announced.
		QTimer::singleShot(RETRY_INTERVAL, this, &FileDownloader::download);
		return;
	}
	emit downloaded(mName, mUrl, pReply->readAll());
}


EmpirBusBrowser::EmpirBusBrowser(VeQItem *rootItem, QObject *parent) :
	QObject(parent)
{
	mEmpirBusSettingsUrlItem = rootItem->itemGetOrCreateAndProduce("EmpirBus/SettingsUrl", "");
	mEmpirBusUrls.clear();
	mUserData.empirBusBrowser = this;
	mServiceBrowser = nullptr;
	mClient = nullptr;
	// Queued: restart() frees the client, which must not happen inside its callbacks.
	connect(this, &EmpirBusBrowser::clientFailure, this, &EmpirBusBrowser::restart, Qt::QueuedConnection);
	connect(this, &EmpirBusBrowser::serviceFound, this, &EmpirBusBrowser::handleNewService);
	connect(this, &EmpirBusBrowser::serviceRemoved, this, &EmpirBusBrowser::onServiceRemoved);
	startClient();
}

void EmpirBusBrowser::restart()
{
	if(mServiceBrowser) {
		avahi_service_browser_free(mServiceBrowser);
		mServiceBrowser = nullptr;
	}

	if(mClient) {
		// Also frees the pending resolvers
		avahi_client_free(mClient);
		mClient = nullptr;
	}
	mResolvers.clear();

	qDeleteAll(findChildren<FileDownloader *>());
	qDeleteAll(findChildren<QTimer *>(Qt::FindDirectChildrenOnly));
	mServiceInterfaces.clear();
	mEmpirBusUrls.clear();
	setEmpirBusUrlsItem();

	startClient();
}

void EmpirBusBrowser::startClient()
{
	int error;

	/* Allocate a new client with AVAHI_CLIENT_NO_FAIL so the client will be created even if the avahi daemon isn't available.
	 * The client callback will be called when the state changes so the servicebrowser is created from there when the daemon becomes available.
	 * The client callback will also initiate a restart of the client on failure.
	 * The avahi daemon will be restarted on certain network changes (e.g. connecting to a network restarts the daemon).
	 */
	mClient = avahi_client_new(avahi_qt_poll_get(), AVAHI_CLIENT_NO_FAIL, EmpirBusBrowser::clientCallback, &mUserData, &error);

	if (!mClient) {
		std::chrono::milliseconds retry(60000);
		qCritical() << "[EmpirBus browser] Failed to create client: " << avahi_strerror(error) << ", retrying after " << retry.count() << " milliseconds";
		QTimer::singleShot(retry, this, &EmpirBusBrowser::restart);
		return;
	}

	mUserData.client = mClient;
}

void EmpirBusBrowser::startBrowser(AvahiClient *c)
{
	if (mServiceBrowser)
		return;
	// Check for "_garmin-empirbus._tcp" services specifically
	// Checking for advertisements on IPv4 only is sufficient
	if (!(mServiceBrowser = avahi_service_browser_new(c, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET, "_garmin-empirbus._tcp", NULL, (AvahiLookupFlags) 0, browseCallback, &mUserData))) {
		std::chrono::milliseconds retry(60000);
		qCritical() << "[EmpirBus browser] Failed to create service browser: " << avahi_strerror(avahi_client_errno(c)) << ", retrying after " << retry.count() << " milliseconds";
		QTimer::singleShot(retry, this, &EmpirBusBrowser::restart);
		return;
	}
	qDebug() << "[EmpirBus browser] service browser started";
}

void EmpirBusBrowser::clientCallback(AvahiClient *c, AvahiClientState state, AVAHI_GCC_UNUSED void *userdata) {
	if (!c || !userdata)
		return;

	EmpirBusBrowser *empirBusBrowser = ((user_data *)userdata)->empirBusBrowser;

	// Called whenever the client or server state changes
	switch (state) {
		case AVAHI_CLIENT_FAILURE:
			qWarning() << "[EmpirBus browser] Server connection failure: " << avahi_strerror(avahi_client_errno(c)) << ", retrying";
			emit empirBusBrowser->clientFailure();
			break;

		case AVAHI_CLIENT_S_REGISTERING:
		case AVAHI_CLIENT_S_RUNNING:
		case AVAHI_CLIENT_S_COLLISION:
			empirBusBrowser->startBrowser(c);
			break;

		// Do nothing while the client connects to the daemon
		case AVAHI_CLIENT_CONNECTING:
			break;
	}
}

void EmpirBusBrowser::browseCallback(
		AvahiServiceBrowser *b,
		AvahiIfIndex interface,
		AvahiProtocol protocol,
		AvahiBrowserEvent event,
		const char *name,
		const char *type,
		const char *domain,
		AVAHI_GCC_UNUSED AvahiLookupResultFlags flags,
		void *userdata)
{
	if (!b || !userdata)
		return;

	EmpirBusBrowser *empirBusBrowser = ((user_data *)userdata)->empirBusBrowser;
	AvahiClient *c = avahi_service_browser_get_client(b);

	// Called whenever new services becomes available on the LAN or is removed from the LAN
	switch (event) {
		case AVAHI_BROWSER_FAILURE:
			qWarning() << "[EmpirBus browser] failure: " << avahi_strerror(avahi_client_errno(c));
			emit empirBusBrowser->clientFailure();
			break;

		case AVAHI_BROWSER_NEW:
			qDebug() << "[EmpirBus browser] Service added: " << name;
			// Resolve a service only on the first interface it is announced on
			{
				QSet<AvahiIfIndex> &interfaces = empirBusBrowser->mServiceInterfaces[name];
				interfaces.insert(interface);
				if (interfaces.size() > 1)
					break;
			}

			empirBusBrowser->resolve(c, interface, protocol, name, type, domain);
			break;
		case AVAHI_BROWSER_REMOVE:
			qDebug() << "[EmpirBus browser] Service removed: " << name;
			// Gone only when it is no longer announced on any interface
			empirBusBrowser->mServiceInterfaces[name].remove(interface);
			if (empirBusBrowser->mServiceInterfaces[name].isEmpty()) {
				empirBusBrowser->mServiceInterfaces.remove(name);
				emit empirBusBrowser->serviceRemoved(name);
			}
			break;

		case AVAHI_BROWSER_ALL_FOR_NOW:
		case AVAHI_BROWSER_CACHE_EXHAUSTED:
			break;
	}
}

void EmpirBusBrowser::resolveCallback(
	AvahiServiceResolver *r,
	AVAHI_GCC_UNUSED AvahiIfIndex interface,
	AvahiProtocol protocol,
	AvahiResolverEvent event,
	const char *name,
	const char *type,
	const char *domain,
	AVAHI_GCC_UNUSED const char *host_name,
	const AvahiAddress *address,
	uint16_t port,
	AvahiStringList *txt,
	AVAHI_GCC_UNUSED AvahiLookupResultFlags flags,
	void *userdata) {

	if (!r || !userdata)
		return;

	EmpirBusBrowser *empirBusBrowser = ((user_data *)userdata)->empirBusBrowser;

	// Called whenever a service has been resolved successfully or timed out
	switch (event) {
		case AVAHI_RESOLVER_FAILURE:
			qCritical() << "[EmpirBus browser] Failed to resolve service " << name << " : " << avahi_strerror(avahi_client_errno(avahi_service_resolver_get_client(r)));
			// The service is not resolved again by itself while it stays announced
			empirBusBrowser->retryResolve(protocol, name, type, domain);
			break;

		case AVAHI_RESOLVER_FOUND:
			emit empirBusBrowser->serviceFound(name, address, port, txt);
			break;
	}

	empirBusBrowser->mResolvers.remove(name);
	avahi_service_resolver_free(r);
}

void EmpirBusBrowser::resolve(AvahiClient *c, AvahiIfIndex interface, AvahiProtocol protocol, const QString &name, const QByteArray &type, const QByteArray &domain)
{
	// The callback frees the resolver, or the removal of the service if that comes first.
	AvahiServiceResolver *r = avahi_service_resolver_new(c, interface, protocol, name.toUtf8(), type, domain, AVAHI_PROTO_INET, (AvahiLookupFlags) 0, EmpirBusBrowser::resolveCallback, &mUserData);
	if (r) {
		mResolvers.insert(name, r);
		return;
	}

	qCritical() << "[EmpirBus browser] Failed to resolve service " << name << " : " << avahi_strerror(avahi_client_errno(c));
	retryResolve(protocol, name, type, domain);
}

void EmpirBusBrowser::retryResolve(AvahiProtocol protocol, const QString &name, const QByteArray &type, const QByteArray &domain)
{
	// A child named after the service, so that its removal or a restart cancels it
	QTimer *timer = new QTimer(this);
	timer->setObjectName(name);
	timer->setSingleShot(true);
	connect(timer, &QTimer::timeout, this, [=]() {
		timer->deleteLater();
		// On an interface that still announces it
		resolve(mClient, *mServiceInterfaces[name].constBegin(), protocol, name, type, domain);
	});
	timer->start(RETRY_INTERVAL);
}

void EmpirBusBrowser::onServiceRemoved(const QString &name)
{
	qDeleteAll(findChildren<FileDownloader *>(name));
	qDeleteAll(findChildren<QTimer *>(name, Qt::FindDirectChildrenOnly));
	// So its result can't come in after the service is announced again
	if (AvahiServiceResolver *r = mResolvers.take(name))
		avahi_service_resolver_free(r);
	// Repopulate the dbus path when a known service was removed
	if (mEmpirBusUrls.remove(name))
		setEmpirBusUrlsItem();
}

void EmpirBusBrowser::handleNewService(const QString &name, const AvahiAddress *address, const uint16_t port, AvahiStringList *txt)
{
	/* Empirbus service discovery
	 * Check the mDNS txt record for "protovers" == 1, the presence of "path" and a "version" that supports https.
	 * Download the json file pointed to by "path".
	 * That JSON file should contain an "id" and a "path" (and will contain other things we are not interested in).
	 * Check whether the ID matches one of the predefined empirbus ID's which indicate <path> is a settings page.
	 * If so, set the /EmpirBus/SettingsUrl dbus path equal to "<ip>:<port>/<path>".
	 * Next, VRM will use it to create a proxy to the settings page.
	 */
	AvahiStringList *proto_vers_item = avahi_string_list_find(txt, "protovers");
	AvahiStringList *path_item = avahi_string_list_find(txt, "path");
	if (proto_vers_item && avahi_string_list_get_size(proto_vers_item) > 1 && path_item && supportsHttps(txt)) {
		char *value = nullptr;
		char *pathValue = nullptr;

		avahi_string_list_get_pair(proto_vers_item, nullptr, &value, nullptr);
		bool ok = false;
		int protoVers = QByteArray(value).toInt(&ok);
		avahi_string_list_get_pair(path_item, nullptr, &pathValue, nullptr);
		QString path = QString::fromUtf8(pathValue);
		if (ok && protoVers == 1 && path.endsWith(".json", Qt::CaseInsensitive)) {

			// Download json file
			char a[AVAHI_ADDRESS_STR_MAX];
			avahi_address_snprint(a, sizeof(a), address);

			QUrl url;
			url.setScheme("http");
			url.setHost(QString::fromUtf8(a));
			url.setPort(port);
			url.setPath(path);

			auto *fileDownloader = new FileDownloader(name, url, this);

			connect(fileDownloader, &FileDownloader::downloaded, this, &EmpirBusBrowser::parseEmpirBusJson);
			connect(fileDownloader, &FileDownloader::downloaded, fileDownloader, &QObject::deleteLater);
		}
		avahi_free(value);
		avahi_free(pathValue);
	}
}

void EmpirBusBrowser::parseEmpirBusJson(const QString &name, const QUrl &url, const QByteArray &data)
{
	QJsonDocument doc(QJsonDocument::fromJson(data));
	if (!doc.isEmpty() && doc.isObject()) {
		QJsonValue id = doc["id"];
		// Check if id is equal to either one of the Empirbus IDs.
		if (id != QJsonValue::Undefined && id.isString() && EMPIRBUS_IDS.contains(id.toString())) {
			QJsonValue path = doc["path"];
			if (path != QJsonValue::Undefined && path.isString()) {
				QJsonObject obj = QJsonObject({{"host", url.host()}, {"port", url.port()}, {"path", path.toString()}});
				mEmpirBusUrls.insert(name, obj);
				setEmpirBusUrlsItem();
			}
		}
	}
}

void EmpirBusBrowser::setEmpirBusUrlsItem()
{
	QString value = "";
	if (!mEmpirBusUrls.empty()) {
		QJsonArray array;
		for (const QJsonObject &obj : mEmpirBusUrls.values())
			array.append(obj);
		QJsonDocument doc = QJsonDocument(array);
		value = doc.toJson(QJsonDocument::Compact);
	}
	mEmpirBusSettingsUrlItem->setValue(value);
}
