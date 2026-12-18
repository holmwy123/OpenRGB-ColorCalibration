QT          += core gui widgets
TEMPLATE    = lib
TARGET      = ColorCalibrationPlugin
CONFIG      += plugin c++17 silent
CONFIG      -= debug_and_release debug_and_release_target

INCLUDEPATH += src sdk

HEADERS     += src/Calibration.h src/CalibrationEngine.h src/CalibrationPage.h src/ColorCalibrationPlugin.h
SOURCES     += src/CalibrationEngine.cpp src/CalibrationPage.cpp src/ColorCalibrationPlugin.cpp
DISTFILES   += src/ColorCalibrationPlugin.json

win32:QMAKE_CXXFLAGS    += /utf-8
win32:DEFINES           += NOMINMAX _CRT_SECURE_NO_WARNINGS
