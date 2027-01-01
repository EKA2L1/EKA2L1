/*
 * Copyright (c) 2021 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project.
 * 
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 * 
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include <common/path_types.h>
#include <drivers/input/common.h>

#include <qt/cmdhandler.h>
#include <qt/state.h>
#include <qt/thread.h>
#include <qt/utils.h>

#include <common/fileutils.h>
#include <common/path.h>
#include <common/platform.h>
#include <common/log.h>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QLocale>
#include <QSettings>
#include <QStandardPaths>
#include <QTranslator>

#include <memory>

#if EKA2L1_PLATFORM(UNIX)
// The AppImage bundles Qt's GStreamer backend but none of the plugins it needs,
// leaving Qt Multimedia with no camera. Its FFmpeg backend is bundled whole, so
// prefer that inside an AppImage. An explicit choice still wins.
static void prefer_selfcontained_media_backend() {
    if (!qEnvironmentVariableIsEmpty("QT_MEDIA_BACKEND")) {
        return;
    }

    if (qEnvironmentVariableIsEmpty("APPIMAGE") && qEnvironmentVariableIsEmpty("APPDIR")) {
        return;
    }

    qputenv("QT_MEDIA_BACKEND", "ffmpeg");
}
#endif

int main(int argc, char *argv[]) {
    if (handle_command_line_help(argc, const_cast<const char **>(argv))) {
        return 0;
    }

#if EKA2L1_PLATFORM(UNIX)
    prefer_selfcontained_media_backend();
#endif

    // display_widget is a native OpenGL child window. Without these attributes Qt
    // promotes every ancestor and sibling widget to a native window as well; on
    // Wayland that turns the menu/status bar/content into separate subsurfaces,
    // which renders duplicate title bars and misplaces the menu.
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);

    QApplication a(argc, argv);

    QCoreApplication::setOrganizationName("EKA2L1");
    QCoreApplication::setApplicationName("EKA2L1");

    QTranslator translator;
    QSettings settings;

    QVariant language_variant = settings.value(LANGUAGE_SETTING_NAME);
    bool lang_loaded = false;

    if (language_variant.isValid()) {
        const QString base_name = "eka2l1_" + language_variant.toString();
        if (translator.load(":/languages/" + base_name)) {
            a.installTranslator(&translator);
            lang_loaded = true;
        }
    }

    if (!lang_loaded) {
        const QStringList ui_languages = QLocale::system().uiLanguages();
        for (const QString &locale : ui_languages) {
            const QString locale_name = QLocale(locale).name();
            const QString base_name = "eka2l1_" + locale_name;

            if (translator.load(":/languages/" + base_name)) {
                a.installTranslator(&translator);
                settings.setValue(LANGUAGE_SETTING_NAME, locale_name);

                break;
            }
        }
    }
    
    qRegisterMetaType<std::vector<std::string>>("std::vector<std::string>");
    qRegisterMetaType<eka2l1::drivers::input_event>("eka2l1::drivers::input_event");

#if !EKA2L1_PLATFORM(WIN32)
    QString data_path = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/EKA2L1/";
    QDir root_dir = QDir::root();
    root_dir.mkpath(data_path);
    eka2l1::host_path data_path_str(data_path.toUtf8().toStdString());
    
    QString app_path = QDir(QCoreApplication::applicationDirPath()).path();
    eka2l1::host_path app_path_str(app_path.toUtf8().toStdString());
    eka2l1::common::copy_folder(eka2l1::host_path{app_path_str + "/patch"}, eka2l1::host_path{data_path_str + "/patch"}, 0, nullptr);
    eka2l1::common::copy_folder(eka2l1::host_path{app_path_str + "/resources"}, eka2l1::host_path{data_path_str + "/resources"}, 0, nullptr);

    // Keep shipped compatibility scripts current across application upgrades.
    // copy_folder merges into the destination, so separately named user scripts
    // remain untouched while updated bundled scripts replace stale copies.
    eka2l1::common::copy_folder(eka2l1::host_path{app_path_str + "/scripts"}, eka2l1::host_path{data_path_str + "/scripts"}, 0, nullptr);
    
    if (!eka2l1::common::exists(eka2l1::host_path{data_path_str + "/compat/"})) {
        eka2l1::common::copy_folder(eka2l1::host_path{app_path_str + "/compat"}, eka2l1::host_path{data_path_str + "/compat"}, 0, nullptr);
    }

    eka2l1::common::set_current_directory(data_path_str);
#endif

    eka2l1::desktop::emulator emulator_state;
    return eka2l1::desktop::emulator_entry(a, emulator_state, argc, const_cast<const char **>(argv));
}
