QT = core dbus network

unix {
	bindir = $$(bindir)
	isEmpty(bindir) {
		bindir = /opt/victronenergy/venus-platform
	}
	target.path = $${bindir}
}
!isEmpty(target.path): INSTALLS += target

translations.path = $${target.path}/translations
translations.files = ../translations/*.qm
INSTALLS += translations

QMAKE_CXXFLAGS += -std=c++17

INCLUDEPATH += ..

HEADERS = \
	../avahi-qt/qt-watch.h \
	../src/alarm_item.hpp \
	../src/alarm_monitor.hpp \
	../src/application.hpp \
	../src/button_handler.hpp \
	../src/buzzer.hpp \
	../src/display_controller.hpp \
	../src/empirbus_browser.hpp \
	../src/led_controller.hpp \
	../src/modifications_check.hpp \
	../src/mqtt_bridge_registrator.hpp \
	../src/netlink_monitor.hpp \
	../src/network_controller.hpp \
	../src/notification.hpp \
	../src/notifications.hpp \
	../src/relay.hpp \
	../src/security_profiles.hpp \
	../src/token_users.hpp \
	../src/time.hpp \
	../src/updater.hpp \
	../src/utils.hpp \
	../src/venus_service.hpp \
	../src/venus_services.hpp \
	../src/vebus_backup.hpp \

SOURCES = \
	../avahi-qt/qt-watch.cpp \
	../src/alarm_item.cpp \
	../src/alarm_monitor.cpp \
	../src/application.cpp \
	../src/buzzer.cpp \
	../src/button_handler.cpp \
	../src/display_controller.cpp \
	../src/empirbus_browser.cpp \
	../src/led_controller.cpp \
	../src/main.cpp \
	../src/modifications_check.cpp \
	../src/mqtt_bridge_registrator.cpp \
	../src/netlink_monitor.cpp \
	../src/network_controller.cpp \
	../src/notification.cpp \
	../src/notifications.cpp \
	../src/relay.cpp \
	../src/security_profiles.cpp \
	../src/time.cpp \
	../src/token_users.cpp \
	../src/updater.cpp \
	../src/utils.cpp \
	../src/venus_service.cpp \
	../src/venus_services.cpp \
	../src/vebus_backup.cpp \

TRANSLATIONS = \
	../translations/venus_ar.ts \
	../translations/venus_af.ts \
	../translations/venus_cs.ts \
	../translations/venus_da.ts \
	../translations/venus_de.ts \
	../translations/venus_es.ts \
	../translations/venus_fi.ts \
	../translations/venus_fr.ts \
	../translations/venus_it.ts \
	../translations/venus_ja.ts \
	../translations/venus_nl.ts \
	../translations/venus_pl.ts \
	../translations/venus_pt.ts \
	../translations/venus_ru.ts \
	../translations/venus_ro.ts \
	../translations/venus_sv.ts \
	../translations/venus_th.ts \
	../translations/venus_tr.ts \
	../translations/venus_uk.ts \
	../translations/venus_zh-CN.ts \

unix {
	CONFIG += link_pkgconfig
	PKGCONFIG += libevdev
}

VE_CONFIG += udev
include("../ext/veutil/veutil.pri")
include("../connman/connman.pri")

QMAKE_CXXFLAGS *= -ffunction-sections
QMAKE_LFLAGS *= -Wl,--gc-sections

QMAKE_CXXFLAGS += "-Wsuggest-override"
CONFIG(debug, debug|release) {
	QMAKE_CXXFLAGS += "-Werror=suggest-override"
}

gcc {
	QMAKE_CXXFLAGS += -Wno-psabi
}

LIBS += -lavahi-common -lavahi-client
