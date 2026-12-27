#include <chrono>
#include <unistd.h>
#include <QDir>

#include "application.hpp"
#include "security_profiles.hpp"

QString const passwordFileName = QStringLiteral("/data/conf/vncpassword.txt");
QString const guiV2WasmDir = QStringLiteral("/var/www/venus/gui-v2");
QString const guiV2WasmHashFile = guiV2WasmDir + "/venus-gui-v2.wasm.sha256";
static QTimer securityCheckDisableTimer;

SecurityApi::SecurityApi(VeQItem *pltService, VeQItemSettings *settings) :
	VeQItemQuantity("")
{
	mVrmLoggerHttpsEnabled = settings->root()->itemGetOrCreate("Settings/Vrmlogger/HttpsEnabled");
	mVrmLoggerHttpsEnabled->getValue();

	mSecurityProfile = settings->root()->itemGetOrCreate("Settings/System/SecurityProfile");
	mSecurityProfile->getValue();

	mPendingServiceRestart = pltService->itemGetOrCreateAndProduce("Network/ConfigChanged", NETWORK_CONFIG_NO_EVENT);
}


void SecurityApi::changeSecurityProfile(int value)
{
	qCritical() << "[Api] Changing security profile to" << value;

	switch (value)
	{
	case SECURITY_PROFILE_SECURED:
		// A password is required in secured mode. It is up to the UI to make sure that is
		// actually done, since for example checking password strength is easier there.
		// If that should be double checked, it should be part of the API, since this is
		// invoked after the profile has already been changed.

		// https for VRM logger is required in secure mode.
		mVrmLoggerHttpsEnabled->setValue(1);
		break;

	case SECURITY_PROFILE_WEAK:
		// In weak mode it is up to the user.
		break;

	case SECURITY_PROFILE_UNSECURED:
		break;
	}

	mSecurityProfile->setValue(value);
}

int SecurityApi::setValue(const QVariant &value)
{
	bool ok;
	QVariantMap map;
	QVariant password;
	QString passwordVal;
	QJsonDocument doc;
	QVariant securityProfile;
	NetworkConfigEvent configEvent = NETWORK_CONFIG_NO_EVENT;

	bool hadPasswordFile = SecurityProfiles::hasPasswordFile();
	bool passwordFileCreated = false;

	ok = value.isValid();
	if (!ok) {
		qWarning() << "[Api]" << uniqueId() << "invalid value";
		goto out;
	}

	doc = QJsonDocument::fromJson(value.toByteArray());
	if (doc.isNull()) {
		qWarning() << uniqueId() << "[Api] unable to parse the json";
		goto out;
	}

	map = doc.toVariant().toMap();

	// It can't hurt to double check that the user actually has permissions to call this.
	{
		QFileInfo pwd(passwordFileName);
		if (pwd.exists())
			qDebug() << "[Api] begin: password size is" << pwd.size() << pwd.lastModified();
		else
			qDebug() << "[Api] begin: no pwd file";

		qDebug() << "[Api] begin: SecurityProfile:" << mSecurityProfile->getLocalValue().toInt();
	}

	password = map.value("SetRootPassword");
	if (password.isValid()) {
		qCritical() << "[Api] Changing root password";
		ok = Application::setRootPassword(password.toString());
	}

	password = map.value("SetPassword").toString();
	if (password.isValid()) {
		passwordVal = password.toString();

		securityProfile = map.value("SetSecurityProfile");
		if (!securityProfile.isValid()) {
			qCritical() << "[Api] SetSecurityProfile must be combined with SetPassword";
			ok = false;
			goto out;
		}

		uint securityProfileVal = securityProfile.toUInt(&ok);
		if (!ok || securityProfileVal >= SECURITY_PROFILE_INDETERMINATE) {
			qCritical() << "[Api] Invalid security profile" << securityProfile.toString();
			ok = false;
			goto out;
		}

		securityCheckDisableTimer.start();
		if (securityProfile == SECURITY_PROFILE_UNSECURED) {
			if (!passwordVal.isEmpty()) {
				qCritical() << "[Api] Unsecured doesn't have a password";
				ok = false;
				goto out;
			}

			qDebug() << "[Api] Removing password protection since access level is set to insecure!";
			QFile passwd(passwordFileName);
			passwd.open(QIODevice::WriteOnly);
			passwd.resize(0);
			::fsync(passwd.handle());
			if (!hadPasswordFile)
				passwordFileCreated = true;

		} else {
			if (passwordVal.length() < 8) {
				qCritical() << "[Api] The password is too short";
				ok = false;
				goto out;
			}

			qDebug() << "[Api] Changing password";
			// qDebug() << "[Api] Changing password to " << passwordVal;
			QProcess cmd;
			cmd.start("/sbin/ve-set-passwd", {passwordVal});
			if (!cmd.waitForFinished() || cmd.exitCode() != 0) {
				qCritical() << "[Api] Changing the password failed";
				ok = false;
				goto out;
			}

			// Since the password changed, make sure users need to enter credentials again.
			Application::invalidateAuthenticatedSessions();
			configEvent = NETWORK_CONFIG_PASSWORD_CHANGED; // Trigger users to login again

			// Announce on the network as well that wss:// mqtt logins now work.
			if (!hadPasswordFile)
				passwordFileCreated = true;
		}

		changeSecurityProfile(securityProfileVal);

		// Announce on the network as well that wss:// mqtt logins now work.
		if (passwordFileCreated)
			SecurityProfiles::restartUpnp();

		/*
		 * Force reauthentication / or reload nginx, since it changes config depending on
		 * the security level.
		 *
		 * There is a problem here how to (reliably) inform the users about this
		 * change, since the communication itself might happen over a websocket
		 * served by the webserver which is going to be restarted.
		 *
		 * Since there might be multiple, indirect recipients, for example:
		 *
		 * venus-platorm  -> flashmq    -> gui-v2
		 *                              -> venus-html-app
		 *                              -> VRM (gui-v2 wasm)
		 *                              -> VRM (realtime updates)
		 *                              -> NodeRed
		 *                              -> SignalK
		 *
		 * Don't attempt to check if all of them handled a notification succesfully,
		 * just report it and wait a bit before actually adjusting services. Worst
		 * case an user must reload a page for things to work correctly again. It is
		 * not changed ofter anyway...
		 */

		configEvent = NETWORK_CONFIG_SECURITY_PROFILE_CHANGED;
		QTimer *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, &SecurityApi::restartWebserver);
		timer->setSingleShot(true);
		timer->start(2000);
	}

	// Bump the restart number, to make sure it always changes.
	if (configEvent != NETWORK_CONFIG_NO_EVENT) {
		mPendingServiceRestart->produceValue(configEvent);

		QTimer *timer = new QTimer(this);
		timer->setSingleShot(true);
		connect(timer, &QTimer::timeout, this, &SecurityApi::resetConfigEvent);
		connect(timer, &QTimer::timeout, timer, &QObject::deleteLater);
		timer->start(1000);
	}

out:
	produceValue("", State::Synchronized, true);
	return ok ? 0 : -1;
}

void SecurityApi::restartWebserver()
{
	// This is delayed, so hopefully the users are already informed that the
	// services will temporarily be down.
	qCritical() << "[Api] restarting the webserver";
	Application::spawn("svc", QStringList() << "-t" << "/service/nginx/");

	QTimer *timer = qobject_cast<QTimer *>(sender());
	delete timer;
}

void SecurityApi::resetConfigEvent()
{
	mPendingServiceRestart->produceValue(NETWORK_CONFIG_NO_EVENT);
}

VrmTunnelSetup::VrmTunnelSetup(VeQItem *pltService, VeQItemSettings *settings,
							   VenusServices *venusServices, QObject *parent) :
		QObject(parent),
		mPltService(pltService)
{
	// NOTE: The venus-access service actually starts the remote tunnel in case
	// remote support is enabled, hence that doesn't need to be done here.
	mVrmPortal = settings->root()->itemGetOrCreate("Settings/Network/VrmPortal");
	mVncEnabled = settings->root()->itemGetOrCreate("Settings/System/VncLocal");
	mVrmPortal->getValueAndChanges(this, &VrmTunnelSetup::checkVrmTunnel);

	Application *app = qobject_cast<Application *>(qApp);
	connect(app, &Application::runningGuiVersionChanged, this, &VrmTunnelSetup::checkVrmTunnel);
	checkVrmTunnel();

	// Even if gui-v1 is running, it only needs a tunnel when also VNC is anabled and
	// Full VRM portal access.
	mVncEnabled->getValueAndChanges(this, &VrmTunnelSetup::checkVrmTunnel);

	// Look for EV chargers
	connect(venusServices, &VenusServices::found, this, &VrmTunnelSetup::onServiceFound);

	// Large image services
	if (serviceExists("node-red-venus")) {
		mNodeRed = settings->root()->itemGetOrCreate("Settings/Services/NodeRed");
		mNodeRed->getValueAndChanges(this, &VrmTunnelSetup::checkVrmTunnel);
	}

	if (serviceExists("signalk-server")) {
		mSignalK = settings->root()->itemGetOrCreate("Settings/Services/SignalK");
		mSignalK->getValueAndChanges(this, &VrmTunnelSetup::checkVrmTunnel);
	}

	// Check when VRM Portal or the VRM connection changes, and 5 s after the gui-v2
	// wasm changes, to let its copy finish.
	auto checkGuiV2WasmSoon = [this] { mGuiV2WasmTimer.start(std::chrono::seconds(5)); };
	mGuiV2WasmTimer.setSingleShot(true);
	connect(&mGuiV2WasmTimer, &QTimer::timeout, this, &VrmTunnelSetup::checkGuiV2Wasm);
	mGuiV2WasmWatcher.addPath(guiV2WasmDir);
	connect(&mGuiV2WasmWatcher, &QFileSystemWatcher::fileChanged, this, checkGuiV2WasmSoon);
	connect(&mGuiV2WasmWatcher, &QFileSystemWatcher::directoryChanged, this, checkGuiV2WasmSoon);
	mNetworkManager.setTransferTimeout();
	connect(&mNetworkManager, &QNetworkAccessManager::finished, this, &VrmTunnelSetup::onGuiV2WasmChecked);
	mVrmConnectionError = VeQItems::getRoot()->itemGetOrCreate("dbus/com.victronenergy.logger/Vrm/ConnectionError");
	mVrmConnectionError->getValueAndChanges(this, &VrmTunnelSetup::checkGuiV2Wasm);
	mVrmPortal->getValueAndChanges(this, &VrmTunnelSetup::checkGuiV2Wasm);
}

void VrmTunnelSetup::checkGuiV2Wasm()
{
	// (Re)watch: a file replaced by rename loses its watch.
	mGuiV2WasmWatcher.addPath(guiV2WasmHashFile);

	// Only while the last contact with VRM succeeded: a GX without internet doesn't ask.
	if (mVrmPortal->getLocalValue().toInt() != VRM_PORTAL_FULL || mVrmConnectionError->getLocalValue() != QVariant(0))
		return;

	QFile file(guiV2WasmHashFile);
	if (!file.open(QIODevice::ReadOnly))
		return;

	QString sha256 = QString::fromLatin1(file.read(64));
	QNetworkRequest request(QUrl("https://updates.victronenergy.com/venus-gui/" + sha256 + "/venus-gui-v2.wasm"));
	request.setHeader(QNetworkRequest::UserAgentHeader, "venus-platform");
	// An older reply must not overrule this one.
	qDeleteAll(mNetworkManager.findChildren<QNetworkReply *>());
	mNetworkManager.head(request);
}

void VrmTunnelSetup::onGuiV2WasmChecked(QNetworkReply *reply)
{
	reply->deleteLater();

	const int httpCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	if (httpCode == 200 || httpCode == 404) {
		mVrmLacksGuiV2Wasm = httpCode == 404;
		checkVrmTunnel();
	}

	// While VRM lacks the wasm, or after an error, ask again hourly: the wasm can
	// be uploaded later. A pending check of a changed wasm goes first.
	if (httpCode != 200 && !mGuiV2WasmTimer.isActive())
		mGuiV2WasmTimer.start(std::chrono::hours(1));
}

void VrmTunnelSetup::checkVrmTunnel()
{
	bool doTunnel = false;
	bool ok;

	// When VRM portal mode is not 'full', the tunnel is kept disabled (except that venus-access
	// still enables it when remote support is activated). When it IS 'full', the tunnel is only
	// activated when needed.
	if (mVrmPortal->getLocalValue().toInt(&ok) != VRM_PORTAL_FULL || !ok) {
		if (ok)
			qDebug() << "[tunnel] VRM portal is not set to full";
		goto setTunnel;
	}

	// Gui-v1 with console on VRM enabled.
	if (Application::runningGuiVersion() == 1 && mVncEnabled->getLocalValue().toInt(&ok) == 1 && ok) {
		qDebug() << "[tunnel] tunnel for gui-v1 + remote VNC";
		doTunnel = true;

	// Optional / large image services.
	} else if ( (mNodeRed && mNodeRed->getLocalValue().toInt(&ok) == 1) ||
					(mSignalK && mSignalK->getLocalValue().toInt(&ok) == 1)
				) {
		qDebug() << "[tunnel] tunnel for large image service";
		doTunnel = true;

	// EV Charging Station its admin page depends on the tunnel
	} else if (mEvChargerFound) {
		qDebug() << "[tunnel] tunnel for EV charger";
		doTunnel = true;

	// VRM lacks the gui-v2 wasm: its Remote Console gets it from the GX
	} else if (mVrmLacksGuiV2Wasm) {
		qDebug() << "[tunnel] tunnel for gui-v2 wasm VRM lacks";
		doTunnel = true;
	}

setTunnel:
	qDebug() << "[tunnel] do tunnel:" << doTunnel;
	mPltService->itemGetOrCreateAndProduce("ConnectVrmTunnel", doTunnel);
}

void VrmTunnelSetup::onServiceFound(VenusService *service)
{
	// qDebug() << service->getName() << int(service->getType());
	if (service->getType() == VenusServiceType::EV_CHARGER) {
		mEvChargerFound = true;
		checkVrmTunnel();
	}
}

SecurityProfiles::SecurityProfiles(VeQItem *pltService, VeQItemSettings *settings,
								 VenusServices *venusServices, QObject *parent) :
	QObject(parent)
{
	mSecurityState = pltService->itemGetOrCreateAndProduce("Security/Status", SECURITY_STATE_OK);
	mPasswordFileSize = pltService->itemGetOrCreate("Security/PasswordFileSize");
	mPasswordAge = pltService->itemGetOrCreate("Security/PasswordFileAge");
	passwordWatcher.addPath(passwordFileName);
	passwordWatcher.addPath(QFileInfo(passwordFileName).absolutePath());
	connect(&passwordWatcher, &QFileSystemWatcher::fileChanged, this, &SecurityProfiles::checkPassword);
	connect(&passwordWatcher, &QFileSystemWatcher::directoryChanged, this, &SecurityProfiles::checkPassword);

	securityCheckDisableTimer.setInterval(std::chrono::seconds(60));
	securityCheckDisableTimer.setSingleShot(true);
	connect(&securityCheckDisableTimer, &QTimer::timeout, this, &SecurityProfiles::checkPassword);

	mMqttBridgeRegistrator = new VeQItemMqttBridgeRegistrator(pltService);
	pltService->itemGetOrCreate("Mqtt")->itemAddChild("RegisterOnVrm", mMqttBridgeRegistrator);
	connect(mMqttBridgeRegistrator, &VeQItemMqttBridgeRegistrator::bridgeConfigChanged, this, &SecurityProfiles::onBridgeConfigChanged);

	pltService->itemGetOrCreate("Security")->itemAddChild("Api", new SecurityApi(pltService, settings));

	mTunnelSetup = new VrmTunnelSetup(pltService, settings, venusServices, this);

	// NOTE: the setting is added system-wide in /etc/venus/settings, since several
	// programs / scripts depend on it.
	VeQItem *item = settings->root()->itemGetOrCreate("Settings/System/SecurityProfile");
	item->getValueAndChanges(this, &SecurityProfiles::onSecurityProfileChanged);

	mMqttOnLanItem = settings->root()->itemGetOrCreate("Settings/Services/MqttLocal");
	mMqttOnLanItem->getValueAndChanges(this, &SecurityProfiles::onMqttAccessChanged);

	item = settings->root()->itemGetOrCreate("Settings/Network/VrmPortal");
	item->getValueAndChanges(this, &SecurityProfiles::onVrmPortalChange);

	item = pltService->itemGetOrCreate("Tokens/Users");
	item->getValueAndChanges(this, &SecurityProfiles::onTokenChange);

	enableMqttOnLan(false); // Disable LAN socket access by default, unless explicitly enabled.
	mFlashMq = new DaemonToolsService("/service/flashmq", this);
	mFlashMq->setSveCtlArgs(QStringList() << "-s" << "flashmq");

	// Since gui-v2 ws requires it, always make the wss mqtt socket available.
	// The webserver will block access / instruct the user to set a Security Profile if not yet done.
	mFlashMq->install();

	// RPC commands are only needed by full access. Mqtt on LAN perhaps as well, but not gui-v2.
	mMqttRpc = new DaemonToolsService("/service/mqtt-rpc", this);
	mMqttRpc->setSveCtlArgs(QStringList() << "-s" << "mqtt-rpc");
	mMqttRpc->install();
}

void SecurityProfiles::onSecurityProfileChanged(QVariant const &var)
{
	// Note: changing the Security Profile should be done though the SecurityApi
	mSecurityProfile = var;
	checkMqttOnLan();
	securityCheckDisableTimer.stop();
	checkPassword();
}

void SecurityProfiles::onVrmPortalChange(QVariant const &var)
{
	if (var != mVrmPortal) {
		mVrmPortal = var;

		// VRM logger also depends on this, since in Off Mode it shouldn't log to VRM,
		// but since if can log to offline storage, the process shouldn't be disabled
		// from here, but vrmlogger should handle that itself.

		// The Remote tunnel also depends on this setting, but also many more.. So it
		// is handled separately in the VrmTunnelSetup class above.

		mMqttBridgeRegistrator->setVrmPortalMode(var);

		// Flashmq depends on the settings as well, since off, read-only and full change
		// the bridge configuration. Trigger the MQTT registration for changes to
		// read-only and full, so the config gets updated.
		mMqttBridgeRegistrator->resolve();

		enableMqttBridge(false);
	}
}

void SecurityProfiles::onTokenChange(const QVariant &var)
{
	QString s = var.toString();

	if (s.isEmpty())
		return;

	auto j = QJsonDocument::fromJson(s.toUtf8());

	if (!j.isArray())
		return;

	if (mTokenCount < 0) {
		mTokenCount = j.array().size();
		return;
	}

	mTokenCount = j.array().size();

	if (!mMqttOnLanItem)
		return;

	if (mTokenCount > 0 && mMqttAccess.toInt() == MQTT_ACCESS_OFF) {
		qInfo() << "[Tokens] Added token. Setting MQTT LAN access to TOKENS_ONLY because it was OFF";
		mMqttOnLanItem->setValue(MQTT_ACCESS_TOKENS_ONLY);
	} else if (mTokenCount == 0 && mMqttAccess.toInt() == MQTT_ACCESS_TOKENS_ONLY) {
		qInfo() << "[Tokens] Removed last token. Setting MQTT LAN access to OFF because it was TOKENS_ONLY";
		mMqttOnLanItem->setValue(MQTT_ACCESS_OFF);
	} else {
		checkMqttOnLan();
	}
}

// Sanity check of the security profile api. See above, you can't switch
// security level without providing a password or it actually being removed
// if you go for insecure. This reports any inconsistency.
void SecurityProfiles::checkPassword()
{
	// make sure to add it the file didn't exist. it is void if already being monitored.
	passwordWatcher.addPath(passwordFileName);

	if (!mSecurityProfile.isValid())
		return;

	if (securityCheckDisableTimer.isActive())
		return;

	SecurityState state = SECURITY_STATE_OK;
	if (mSecurityProfile.toInt() == SECURITY_PROFILE_INDETERMINATE) {
		if (hasPasswordFile())
			state = SECURITY_STATE_UNEXPECTED_PASSWORD_FILE;
	} else if (mSecurityProfile.toInt() == SECURITY_PROFILE_UNSECURED) {
		if (!hasPasswordFile())
			state = SECURITY_STATE_NO_PASSWORD_FILE;
		else if (!emptyPasswordFile())
			state = SECURITY_STATE_UNEXPECTED_PASSWORD;
	} else {
		if (!hasPasswordFile())
			state = SECURITY_STATE_NO_PASSWORD_FILE;
		else if (emptyPasswordFile())
			state = SECURITY_STATE_EMPTY_PASSWORD;
	}

	mSecurityState->produceValue(state);

	QFileInfo pwd(passwordFileName);
	if (!pwd.exists()) {
		mPasswordFileSize->produceValue(QVariant());
		mPasswordAge->produceValue(QVariant());
	} else {
		mPasswordFileSize->produceValue(pwd.size());
		mPasswordAge->produceValue(pwd.lastModified().toSecsSinceEpoch() / (60 * 60 * 24));
	}

	Application *app = static_cast<Application *>(qApp);
	Notifications *notifications = app->getNotifications();

	if (state == SECURITY_STATE_OK) {
		if (mSecurityNotification) {
			notifications->removeNotification(mSecurityNotification);
			mSecurityNotification = nullptr;
		}
	} else {
		if (mSecurityNotification == nullptr) {
			mSecurityNotification = notifications->addNotification(
				Notification::WARNING, "Venus OS", "", "Inconsistent Network Security Profile"
			);
		}
	}
}

void SecurityProfiles::enableMqttBridge(bool configChanged)
{
	if (!mVrmPortal.isValid())
		return;

	QFile link("/run/flashmq/vrm_bridge.conf");
	QFile config("/data/conf/flashmq.d/vrm_bridge.conf");

	if (mVrmPortal == VRM_PORTAL_OFF) {
		if (link.exists()) {
			link.remove();
			configChanged = true;
		}
	} else {
		if (config.exists()) {
			if (!link.exists()) {
				QFile::link(config.fileName(), link.fileName());
				configChanged = true;
			}
		} else {
			if (link.exists()) {
				link.remove();
				configChanged = true;
			}
		}
	}

	if (configChanged && mFlashMq) {
		qDebug() << "flashmq config changed";
		system("killall -HUP flashmq");
	}
}

void SecurityProfiles::onBridgeConfigChanged()
{
	enableMqttBridge(true);
}

void SecurityProfiles::restartUpnp()
{
	DaemonToolsService upnp("/service/simple-upnpd");
	upnp.restart();
}

void SecurityProfiles::onMqttAccessChanged(QVariant const &var)
{
	if (mMqttAccess != var) {
		bool wasValid = mMqttAccess.isValid();

		mMqttAccess = var;
		checkMqttOnLan();

		// If MqttLocal changed, restart upnpd as well, since it announces this
		// setting. Don't do that during initial startup though.
		if (wasValid)
			restartUpnp();
	}
}

void SecurityProfiles::checkMqttOnLan()
{
	// Wait till all required settings are valid...
	if (!mMqttAccess.isValid() || !mSecurityProfile.isValid() || mTokenCount < 0 ) {
		enableMqttOnLan(false);
		return;
	}

	bool allowInsecure = false;
	bool allowSecure = false;

	// Aside from Venus Platform setting it, the 'token only' setting can also be set externally,
	// so make sure this is checked.
	if (mMqttAccess.toInt() == MQTT_ACCESS_TOKENS_ONLY) {
		allowSecure = mTokenCount > 0;
	}

	// LAN support for MQTT (manage firewall rules)
	if (mMqttAccess.toInt() == MQTT_ACCESS_ON) {
		allowSecure = true;

		// If the security level permits it, also enable the unsecure version.
		int securityLevel = mSecurityProfile.toInt();
		allowInsecure = (securityLevel == SECURITY_PROFILE_WEAK || securityLevel == SECURITY_PROFILE_UNSECURED);
	}

	enableMqttOnLanInsecure(allowInsecure);
	enableMqttOnLan(allowSecure);
}

void SecurityProfiles::enableMqttOnLan(bool enabled)
{
	if (mMqttOnLan == enabled)
		return;
	mMqttOnLan = enabled;

	// If secure MQTT on LAN isn't even enabled, make sure the insecure version for sure isn't.
	if (!enabled)
		enableMqttOnLanInsecure(false);

	// 1883: encrypted normal socket
	if (enabled) {
		qWarning() << "[Firewall] Allow local MQTT over SSL, port 8883";
		Application::run("firewall", QStringList() << "allow" << "tcp" << "8883");
	} else {
		qWarning() << "[Firewall] Disallow local MQTT over SSL, port 8883";
		Application::run("firewall", QStringList() << "deny" << "tcp" << "8883");
	}
}

void SecurityProfiles::enableMqttOnLanInsecure(bool enabled)
{
	if (mMqttOnLanInsecure == enabled)
		return;
	mMqttOnLanInsecure = enabled;

	// 1883: plain socket
	// 9001: plain websocket
	if (enabled) {
		qWarning() << "[Firewall] Allow insecure access to MQTT, port 1883 / 9001";
		Application::run("firewall", QStringList() << "allow" << "tcp" << "1883");
		Application::run("firewall", QStringList() << "allow" << "tcp" << "9001");
	} else {
		qWarning() << "[Firewall] Disallow insecure access to MQTT, port 1883 / 9001";
		Application::run("firewall", QStringList() << "deny" << "tcp" << "1883");
		Application::run("firewall", QStringList() << "deny" << "tcp" << "9001");
	}
}

bool SecurityProfiles::hasPasswordFile()
{
	return QFile(passwordFileName).exists();
}

bool SecurityProfiles::emptyPasswordFile()
{
	QFile passwdFile(passwordFileName);
	if (!passwdFile.exists())
		return false;

	if (!passwdFile.open(QFile::ReadOnly)) {
		qCritical() << "can't open" << passwordFileName;
		return false;
	}

	QString contents = QString(passwdFile.readAll());
	return contents.trimmed().isEmpty();
}
