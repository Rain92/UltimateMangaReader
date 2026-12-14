# The core of the app: everything but the widgets, main.cpp and the device of the platform (device_*.cpp).
# Shared by the app and the test harness (tests/harness). The sources are scripts (sources/), run by
# src/mangasources/luasource.*.

!versionAtLeast(QT_VERSION, 6.12.0): error("Qt 6.12 or newer is required, this is the qmake of Qt $$QT_VERSION")

INCLUDEPATH += $$PWD $$PWD/mangasources $$PWD/scripting $$PWD/..

include($$PWD/../thirdparty/lua/lua.pri)
include($$PWD/../thirdparty/libyaml/libyaml.pri)

HEADERS += \
    $$PWD/aboutinfo.h \
    $$PWD/cachefile.h \
    $$PWD/cpuboost.h \
    $$PWD/device.h \
    $$PWD/downloadbufferjob.h \
    $$PWD/downloadfilejob.h \
    $$PWD/downloadimageandrescalejob.h \
    $$PWD/downloadjobbase.h \
    $$PWD/downloadqueue.h \
    $$PWD/enums.h \
    $$PWD/favorite.h \
    $$PWD/favoritesmanager.h \
    $$PWD/greyscaleimage.h \
    $$PWD/httpheader.h \
    $$PWD/imagelink.h \
    $$PWD/imageprocessingnative.h \
    $$PWD/imageprocessingqt.h \
    $$PWD/imageprocessor.h \
    $$PWD/imagerotate.h \
    $$PWD/mangachapter.h \
    $$PWD/mangachaptercollection.h \
    $$PWD/mangachapterdownloadmanager.h \
    $$PWD/mangacontroller.h \
    $$PWD/mangaindex.h \
    $$PWD/mangaindextraverser.h \
    $$PWD/mangainfo.h \
    $$PWD/mangalist.h \
    $$PWD/mangaliststore.h \
    $$PWD/mangalistupdater.h \
    $$PWD/mangarepository.h \
    $$PWD/mangasources/json.h \
    $$PWD/mangasources/luasource.h \
    $$PWD/mangasources/mangasourcebase.h \
    $$PWD/mangasources/updateprogresstoken.h \
    $$PWD/networkmanager.h \
    $$PWD/perftimer.h \
    $$PWD/readingprogress.h \
    $$PWD/scripting/luaengine.h \
    $$PWD/scripting/lualibs.h \
    $$PWD/result.h \
    $$PWD/settings.h \
    $$PWD/simdkernels.h \
    $$PWD/sizes.h \
    $$PWD/sourceindex.h \
    $$PWD/sourcelistmodel.h \
    $$PWD/sourceregistry.h \
    $$PWD/sourceurls.h \
    $$PWD/sourceupdater.h \
    $$PWD/stacktrace.h \
    $$PWD/standbymanager.h \
    $$PWD/staticsettings.h \
    $$PWD/suspendmanager.h \
    $$PWD/task.h \
    $$PWD/trimrect.h \
    $$PWD/ultimatemangareadercore.h \
    $$PWD/utils.h \
    $$PWD/yamlreader.h \
    $$PWD/../thirdparty/rapidjson.h \
    $$PWD/../thirdparty/simdimageresize.h \

SOURCES += \
    $$PWD/cachefile.cpp \
    $$PWD/cpuboost.cpp \
    $$PWD/downloadbufferjob.cpp \
    $$PWD/downloadfilejob.cpp \
    $$PWD/downloadimageandrescalejob.cpp \
    $$PWD/downloadjobbase.cpp \
    $$PWD/downloadqueue.cpp \
    $$PWD/favorite.cpp \
    $$PWD/favoritesmanager.cpp \
    $$PWD/greyscaleimage.cpp \
    $$PWD/imageprocessingnative.cpp \
    $$PWD/imageprocessingqt.cpp \
    $$PWD/imageprocessor.cpp \
    $$PWD/imagerotate.cpp \
    $$PWD/mangachapter.cpp \
    $$PWD/mangachaptercollection.cpp \
    $$PWD/mangachapterdownloadmanager.cpp \
    $$PWD/mangacontroller.cpp \
    $$PWD/mangaindex.cpp \
    $$PWD/mangaindextraverser.cpp \
    $$PWD/mangainfo.cpp \
    $$PWD/mangalist.cpp \
    $$PWD/mangaliststore.cpp \
    $$PWD/mangalistupdater.cpp \
    $$PWD/mangarepository.cpp \
    $$PWD/mangasources/luasource.cpp \
    $$PWD/mangasources/mangasourcebase.cpp \
    $$PWD/mangasources/updateprogresstoken.cpp \
    $$PWD/networkmanager.cpp \
    $$PWD/readingprogress.cpp \
    $$PWD/scripting/luaengine.cpp \
    $$PWD/scripting/lualibs.cpp \
    $$PWD/settings.cpp \
    $$PWD/sourceindex.cpp \
    $$PWD/sourcelistmodel.cpp \
    $$PWD/sourceregistry.cpp \
    $$PWD/sourceurls.cpp \
    $$PWD/sourceupdater.cpp \
    $$PWD/stacktrace.cpp \
    $$PWD/standbymanager.cpp \
    $$PWD/suspendmanager.cpp \
    $$PWD/trimrect.cpp \
    $$PWD/ultimatemangareadercore.cpp \
    $$PWD/utils.cpp \
    $$PWD/yamlreader.cpp \
    $$PWD/../thirdparty/simdimageresize.cpp \

QT += core gui network concurrent
CONFIG += c++23

# the libraries of the native image pipeline (imageprocessingnative.cpp, the tj3 api of libjpeg-turbo 3.0+)
kobo {
    # in the toolchain's sysroot
    LIBS += -lturbojpeg -lpng -lwebp
    # clock_gettime lives in librt in the Kobo toolchain's glibc 2.15
    LIBS += -lrt
} else {
    CONFIG += link_pkgconfig
    PKGCONFIG += libturbojpeg libpng libwebp
}

# keep the code free of APIs that are deprecated in the Qt version it is built with
DEFINES += QT_DISABLE_DEPRECATED_UP_TO=0x060C00 QT_NO_FOREACH
